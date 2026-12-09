// Map Exploration Sync -- read-only Cabbird plugin.
//
// This plugin asks the game's own ServerMap for the completion state of the
// world-map objects that APbetterMap already knows about, then writes a normal
// APbetterMap progress JSON.  It does not teleport, interact, open chests, or
// modify game state.
#include "plugin_metadata.hpp"
#include "apmap_index.hpp"
#include "apmap_discovery.hpp"
#include "world_probe.hpp"
#include "chest_probe.hpp"
#include "playable_probe.hpp"
#include "lan_sync.hpp"

#include "cabbird/sdk/cpp.hpp"
#include "cabbird/sdk/localization.hpp"
#include "cabbird/sdk/services/core.h"
#include "cabbird/sdk/services/il2cpp.h"
#include "cabbird/sdk/services/platform.h"
#include "cabbird/sdk/services/plugin_state.h"
#include "cabbird/sdk/services/ui.h"
#include "cabbird/sdk/services/ui_resources.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cctype>
#include <ctime>
#include <deque>
#include <mutex>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace cabbird::sdk;

constexpr std::string_view kPluginVersion = plugin_metadata::version;

constexpr std::string_view kSettingsSchema = R"({
  "type": "object",
  "additionalProperties": false,
  "properties": {
    "apbettermap_path": {"type": "string", "maxLength": 1024},
    "port": {"type": "integer", "minimum": 0, "maximum": 65535}
  }
})";
constexpr std::string_view kSettingsSchemaId = "apmap.settings";
using namespace apbridge;
namespace fs = std::filesystem;


// APbetterMap category identifiers are game data.  Keep them byte-identical
// while keeping the source file free of CJK literals (i18n-data).
constexpr std::string_view kCatChest = "\u5B9D\u7BB1";
constexpr std::string_view kCatPuzzle = "\u5947\u6CE2\u89E3\u8C1C";
constexpr std::string_view kCatThunder = "\u89E3\u8C1C(\u96F7)";
constexpr std::string_view kCatWind = "\u89E3\u8C1C(\u98CE)";
constexpr std::string_view kCatWater = "\u89E3\u8C1C(\u6C34)";
constexpr std::string_view kCatStar = "\u661F\u5F8B";
constexpr std::string_view kCatUmii = "\u4E4C\u54AA";
constexpr std::string_view kCatReading = "\u9605\u8BFB\u7269";
constexpr std::string_view kCatBook = "\u7CBE\u88C5\u5178\u7C4D";
constexpr std::string_view kCatChallenge = "\u6311\u6218";
constexpr std::string_view kCatExplore = "\u63A2\u7D22\u6311\u6218";
constexpr std::string_view kCatScene = "\u573A\u666F\u73A9\u6CD5";
constexpr std::string_view kCatView = "\u89C2\u666F\u70B9";
constexpr std::string_view kCatPhoto = "\u62CD\u7167\u70B9";
std::string_view FilterGroupKey(std::string_view category) {
    if (category == kCatChest) return "chest";
    if (category == kCatPuzzle || category == kCatThunder || category == kCatWind ||
        category == kCatWater) return "puzzle";
    if (category == kCatStar) return "star";
    if (category == kCatUmii) return "umii";
    if (category == kCatReading || category == kCatBook) return "reading";
    if (category == kCatChallenge || category == kCatExplore) return "challenge";
    if (category == kCatScene || category == kCatPhoto) return "scene";
    if (category == kCatView) return "viewpoint";
    return {};
}

constexpr std::uint32_t kBatch = 24;
constexpr std::uint32_t kMaximumConsecutiveFailures = 64;
constexpr std::uint32_t kPublishEvery = 8;

CabbirdStatusV1 Status(std::uint32_t code) noexcept { return {code, 0, {}}; }

template <class T>
const T* Query(const CabbirdHostApiV1* host, std::string_view id) {
    const auto result = Host(host).Query<T>(id);
    return result && result->struct_size >= sizeof(T) ? result.get() : nullptr;
}

std::string WideToUtf8(std::wstring_view value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string result(static_cast<std::size_t>(size), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
            static_cast<int>(value.size()), result.data(), size, nullptr, nullptr) != size) return {};
    return result;
}

std::wstring Utf8ToWide(std::string_view value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
            static_cast<int>(value.size()), result.data(), size) != size) return {};
    return result;
}

std::filesystem::path PathFromUtf8(std::string_view value) {
    const auto wide = Utf8ToWide(value);
    return wide.empty() ? std::filesystem::path(std::string(value)) : std::filesystem::path(wide);
}

std::string PathToUtf8(const std::filesystem::path& value) {
#ifdef _WIN32
    return WideToUtf8(value.native());
#else
    return value.string();
#endif
}

std::filesystem::path ModuleDirectory() {
    HMODULE module{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&ModuleDirectory), &module)) return {};
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return {};
    path.resize(length);
    return std::filesystem::path(path).parent_path();
}

template <class Function>
std::string QueryDirectory(Function&& function) {
    std::size_t size{};
    auto status = function(nullptr, &size);
    if ((!Succeeded(status) && status.code != CABBIRD_STATUS_V1_BUFFER_TOO_SMALL) ||
        size == 0 || size > 32768) return {};
    std::string buffer(size, '\0');
    status = function(buffer.data(), &size);
    if (!Succeeded(status) || size == 0 || size > buffer.size()) return {};
    if (!buffer.empty() && buffer.back() == '\0') buffer.pop_back();
    return buffer;
}

std::string Timestamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t time = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &time);
#else
    localtime_r(&time, &local);
#endif
    char buffer[32]{};
    std::strftime(buffer, sizeof(buffer), "%Y%m%d-%H%M%S", &local);
    return buffer;
}

std::string CsvCell(std::string_view value) {
    if (value.find_first_of(",\"\r\n") == std::string_view::npos) return std::string(value);
    std::string result{"\""};
    for (const char ch : value) {
        if (ch == '"') result.push_back('"');
        result.push_back(ch);
    }
    result.push_back('"');
    return result;
}

enum class Command { None, Scan, Export, Diagnostics };
enum class Phase { Idle, Scanning, Ready, Failed };

enum class DetailStatusFilter : int {
    All = 0,
    Complete,
    Incomplete,
    Unknown,
    Failed,
};

struct DetailFilter {
    DetailStatusFilter status{DetailStatusFilter::All};
    std::string category;
    std::string search;
    std::uint32_t page{};
};

struct DetailRow {
    std::string category;
    std::string name;
    std::string map_id;
    std::string ap_id;
    std::string status;
    std::string sync;
    std::string source;
};

struct CategoryCount {
    std::string category;
    std::uint32_t total{};
    std::uint32_t complete{};
    std::uint32_t incomplete{};
    std::uint32_t unknown{};
    std::uint32_t unknown_no_record{};
    std::uint32_t unknown_not_active{};
    std::uint32_t unknown_no_map_row{};
    std::uint32_t unknown_not_in_collection{};
    std::uint32_t unknown_unclassified{};
    std::uint32_t unavailable{};
};

struct Model {
    Phase phase{Phase::Idle};
    std::string region;
    std::string message;
    std::uint32_t objects_total{};
    std::uint32_t objects_scanned{};
    std::uint32_t points_total{};
    std::uint32_t complete{};
    std::uint32_t incomplete{};
    std::uint32_t unknown{};
    std::uint32_t unknown_no_record{};
    std::uint32_t unknown_not_active{};
    std::uint32_t unknown_no_map_row{};
    std::uint32_t unknown_not_in_collection{};
    std::uint32_t unknown_unclassified{};
    std::uint32_t server_points_total{};
    std::uint32_t server_points_unknown{};
    bool server_partial{};
    std::string scene_warning;
    std::string diagnostics_path;
    std::string ap_root;
    std::string ap_error;
    std::string ap_version;
    std::string ap_source;
    std::string ap_health;
    std::string ap_filters_disabled;
    bool ap_token_present{};
    bool ap_health_ok{};
    int ap_port{};
    std::uint32_t unavailable{};
    std::uint32_t exportable{};
    std::uint32_t unsupported_total{};
    std::uint32_t child_chests_total{};
    std::uint32_t child_chests_matched{};
    std::uint32_t child_chests_complete{};
    std::uint32_t child_chests_inferred{};
    std::uint32_t child_chests_incomplete{};
    std::uint32_t child_chests_unknown{};
    std::uint32_t child_chests_unavailable{};
    std::string child_chest_error;
    std::string apbettermap_path;
    std::string apbettermap_error;
    std::vector<CategoryCount> categories;
    std::vector<std::pair<std::string, std::uint32_t>> unsupported_categories;
    std::string export_path;
    std::string report_path;
    std::string plugin_version;
    std::string cabbird_version;
    std::string index_source;
    std::vector<DetailRow> details;
    std::uint32_t detail_total{};
    std::uint32_t detail_page{};
    std::uint32_t detail_pages{};
    std::uint32_t detail_synced{};
    std::uint32_t detail_pending{};
    std::uint32_t detail_rejected{};
    std::uint32_t detail_failed{};
    std::uint32_t detail_no_token{};
};

struct PendingExport {
    std::string json;
    std::string report;
    std::string json_relative;
    std::string report_relative;
    std::size_t done_count{};
};

struct PendingApConfig {
    std::string path;
    int port{};
};

struct Context {
    explicit Context(const CabbirdHostApiV1* host) : text(host) {}

    Localizer text;
    const CabbirdCoreServiceV1* core{};
    const CabbirdUiServiceV1* ui{};
    const CabbirdWindowServiceV1* windows{};
    const CabbirdIl2CppServiceV1* il2cpp{};
    const CabbirdSchedulerServiceV1* scheduler{};
    const CabbirdConfigServiceV1* config{};
    CabbirdGenerationHandleV1 config_schema{};
    const CabbirdPluginStateServiceV1* plugin_state{};
    const CabbirdRuntimeInfoServiceV1* runtime_info{};
    const CabbirdUnityPlayerServiceV1* player{};

    fs::path plugin_directory;
    std::string plugin_root;
    std::string state_directory;
    std::string load_error;
    std::string cabbird_version;
    bool index_ready{};

    Index index;
    WorldProbe probe;
    ChestProbe chest_probe;
    PlayableProbe playable_probe;
    std::map<std::int32_t, bool> playable_reward_cache;

    CabbirdGenerationHandleV1 window{};
    CabbirdGenerationHandleV1 export_task{};
    std::atomic_bool active{};
    std::atomic<Command> command{Command::None};
    std::atomic_bool reset_requested{};
    std::atomic_bool policy_dirty{};
    std::atomic<int> region_choice{0};  // 0 auto, 1 xysg, 2 fls, 3 xll
    std::atomic_bool include_safe{true};
    std::atomic_bool include_chests{};
    std::atomic_bool infer_parent_chests{true};
    std::atomic_bool include_repeat{};
    std::atomic_bool include_other{};
    std::atomic_bool export_pending{};

    // Game-thread scan state.
    bool scanning{};
    std::string scan_region_id;
    std::int32_t scan_world_id{};
    std::int32_t scan_local_map_id{};
    std::string scan_scene_warning;
    std::vector<const Candidate*> scan_candidates;
    std::uint8_t scan_policy_mask{};
    std::vector<Completion> scan_results;
    std::vector<UnknownReason> scan_unknown_reasons;
    std::map<std::int32_t, std::string> scan_local_types;
    bool scan_local_types_ready{};
    std::string scan_local_types_error;
    bool scan_refresh_done{};
    bool scan_refresh_pending{};
    std::chrono::steady_clock::time_point scan_refresh_at{};
    std::size_t scan_refresh_cursor{};
    std::uint32_t scan_refresh_requested{};
    std::uint32_t scan_refresh_before_unknown{};
    std::vector<Completion> child_chest_results;
    std::vector<bool> child_chest_matched;
    std::vector<bool> child_chest_inferred;
    std::vector<bool> child_chest_inferred_game;
    std::string child_chest_error;
    std::string apbettermap_path;
    std::string apbettermap_text;
    std::string apbettermap_error;
    std::uint64_t apbettermap_generation{};
    std::string ap_done_region;
    std::uint64_t ap_done_generation{};
    std::set<std::string> ap_done_ids;
    ApbetterMapLocation ap_location;
    std::vector<std::pair<std::string, bool>> ap_filters;
    std::string configured_ap_path;
    int configured_ap_port{};
    std::array<char, 1024> ap_path_buffer{};
    std::uint32_t ap_port_input{};
    std::mutex ap_ui_mutex;
    std::atomic<std::shared_ptr<const PendingApConfig>> pending_ap_config;
    std::atomic_bool ap_reload_requested{};
    std::atomic_bool ap_reload_worker{};
    std::atomic_bool ap_reload_done{};
    std::atomic_bool ap_health_requested{};
    std::atomic_bool ap_health_worker{};
    std::mutex ap_health_mutex;
    std::string ap_health_text;
    int ap_health_code{};
    std::chrono::steady_clock::time_point next_health_check{};
    bool ap_health_ok{};
    std::string ap_lan_token;
    int ap_lan_port{};
    std::atomic_bool sync_failed{};
    std::atomic_bool sync_worker{};
    std::atomic_bool sync_retry{};
    std::atomic_bool diagnostics_worker{};
    std::atomic_bool diagnostics_done{};
    std::string diagnostics_path;
    std::string diagnostics_error;
    std::atomic<std::uint32_t> sync_rejected{};
    std::set<std::string> sent_done;
    std::set<std::string> synced_done;
    std::set<std::string> rejected_done;
    std::set<std::string> failed_done;
    std::deque<std::pair<std::string, std::string>> done_queue;
    std::mutex done_mutex;
    std::atomic<std::shared_ptr<const DetailFilter>> detail_filter;
    std::array<char, 128> detail_search_buffer{};
    std::atomic_bool detail_filter_dirty{};
    std::atomic_bool detail_reset_requested{};
    std::atomic_bool sync_ui_dirty{};
    std::chrono::steady_clock::time_point next_child_scan{};
    std::size_t scan_cursor{};
    std::uint32_t consecutive_failures{};
    std::uint32_t publish_counter{};

    std::atomic<std::shared_ptr<const Model>> model;
    std::shared_ptr<const PendingExport> pending_export;
};

bool PolicyEnabled(const Context& c, Policy policy) {
    switch (policy) {
        case Policy::Safe: return c.include_safe.load(std::memory_order_relaxed);
        case Policy::Chest: return c.include_chests.load(std::memory_order_relaxed);
        case Policy::Repeat: return c.include_repeat.load(std::memory_order_relaxed);
        case Policy::Other: return c.include_other.load(std::memory_order_relaxed);
        case Policy::Playable: return c.include_safe.load(std::memory_order_relaxed);
        case Policy::Unsupported: return false;
    }
    return false;
}

std::uint8_t PolicyMask(const Context& c) {
    std::uint8_t mask = 0;
    if (c.include_safe.load(std::memory_order_relaxed)) mask |= 1u | (1u << 4);
    if (c.include_chests.load(std::memory_order_relaxed)) mask |= 1u << 1;
    if (c.include_repeat.load(std::memory_order_relaxed)) mask |= 1u << 2;
    if (c.include_other.load(std::memory_order_relaxed)) mask |= 1u << 3;
    return mask;
}

std::string Localized(Context& c, std::string_view key, std::string_view fallback) {
    return c.text.Text(key, fallback);
}

std::string LocalizedFormat(Context& c, std::string_view key, std::string_view fallback,
                            std::initializer_list<std::string_view> arguments) {
    std::array<std::string_view, 8> values{};
    std::size_t count{};
    for (const auto value : arguments) {
        if (count == values.size()) break;
        values[count++] = value;
    }
    return c.text.Format(key, fallback,
        std::span<const std::string_view>(values.data(), count));
}

std::string FilterGroupLabel(Context& c, std::string_view key) {
    if (key == "chest") return c.text.Text("group.chest", "Chests");
    if (key == "puzzle") return c.text.Text("group.puzzle", "Kibo puzzles");
    if (key == "star") return c.text.Text("group.star", "Astraxiom");
    if (key == "umii") return c.text.Text("group.umii", "Umii");
    if (key == "reading") return c.text.Text("group.reading", "Reading");
    if (key == "challenge") return c.text.Text("group.challenge", "Challenges");
    if (key == "scene") return c.text.Text("group.scene", "Scene gameplay");
    if (key == "viewpoint") return c.text.Text("group.viewpoint", "Viewpoints");
    return std::string(key);
}

std::string PolicyText(Context& c, Policy policy) {
    switch (policy) {
        case Policy::Safe: return c.text.Text("policy.safe", "Safe");
        case Policy::Chest: return c.text.Text("policy.chest", "Chest");
        case Policy::Repeat: return c.text.Text("policy.repeat", "Repeat");
        case Policy::Other: return c.text.Text("policy.other", "Other");
        case Policy::Playable: return c.text.Text("policy.playable", "Playable");
        case Policy::Unsupported: return c.text.Text("policy.unsupported", "Unsupported");
    }
    return c.text.Text("policy.other", "Other");
}

const char* UnknownReasonKey(UnknownReason reason) {
    switch (reason) {
        case UnknownReason::NoServerRecord: return "NoServerRecord";
        case UnknownReason::NotActive: return "NotActive";
        case UnknownReason::NoMapRow: return "NoMapRow";
        case UnknownReason::NotInCollection: return "NotInCollection";
        case UnknownReason::Unavailable: return "Unavailable";
        case UnknownReason::None: return "None";
    }
    return "None";
}

std::string CompletionText(Context& c, Completion completion) {
    switch (completion) {
        case Completion::Complete: return c.text.Text("status.complete", "Complete");
        case Completion::Incomplete: return c.text.Text("status.incomplete", "Incomplete");
        case Completion::Unknown: return c.text.Text("status.no_record", "No record");
        case Completion::Unavailable: return c.text.Text("status.failed", "Query failed");
    }
    return c.text.Text("status.no_record", "No record");
}

std::string UnknownReasonText(Context& c, UnknownReason reason) {
    switch (reason) {
        case UnknownReason::NoServerRecord:
            return c.text.Text("reason.no_record", "No server record");
        case UnknownReason::NotActive:
            return c.text.Text("reason.not_active", "Not active or not spawned");
        case UnknownReason::NoMapRow:
            return c.text.Text("reason.no_map_row", "Not in the current map object table");
        case UnknownReason::NotInCollection:
            return c.text.Text("reason.not_in_collection", "Not in the current collection list");
        case UnknownReason::Unavailable:
            return c.text.Text("reason.unavailable", "Cannot determine");
        case UnknownReason::None:
            break;
    }
    return c.text.Text("reason.unclassified", "Unclassified");
}

std::set<std::string> ParseDoneIds(std::string_view text, std::string_view region) {
    std::set<std::string> ids;
    if (text.empty() || region.empty()) return ids;
    const auto done_at = text.find("\"done\"");
    if (done_at == std::string_view::npos) return ids;
    const auto region_at = text.find("\"" + std::string(region) + "\"", done_at);
    if (region_at == std::string_view::npos) return ids;
    const auto open = text.find('[', region_at);
    if (open == std::string_view::npos) return ids;
    const auto close = text.find(']', open);
    if (close == std::string_view::npos) return ids;
    const auto body = text.substr(open + 1, close - open - 1);
    std::size_t pos{};
    while ((pos = body.find('"', pos)) != std::string_view::npos) {
        const auto end = body.find('"', pos + 1);
        if (end == std::string_view::npos) break;
        ids.emplace(body.substr(pos + 1, end - pos - 1));
        pos = end + 1;
    }
    return ids;
}

constexpr std::uint32_t kDetailPageSize = 40;

bool ContainsInsensitive(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    const auto it = std::search(haystack.begin(), haystack.end(),
        needle.begin(), needle.end(), [](char left, char right) {
            return std::tolower(static_cast<unsigned char>(left)) ==
                std::tolower(static_cast<unsigned char>(right));
        });
    return it != haystack.end();
}

bool DetailStatusMatches(DetailStatusFilter filter, Completion completion) {
    switch (filter) {
        case DetailStatusFilter::All: return true;
        case DetailStatusFilter::Complete: return completion == Completion::Complete;
        case DetailStatusFilter::Incomplete: return completion == Completion::Incomplete;
        case DetailStatusFilter::Unknown: return completion == Completion::Unknown;
        case DetailStatusFilter::Failed: return completion == Completion::Unavailable;
    }
    return true;
}

enum class SyncState { NotComplete, Synced, Rejected, NoToken, Failed, Pending };

SyncState ClassifySync(bool complete, std::string_view ap_id,
                       const std::set<std::string>& ap_done,
                       const std::set<std::string>& synced,
                       const std::set<std::string>& rejected,
                       const std::set<std::string>& failed,
                       bool has_token, bool sync_failed) {
    if (!complete) return SyncState::NotComplete;
    if (ap_done.count(std::string(ap_id)) || synced.count(std::string(ap_id)))
        return SyncState::Synced;
    if (rejected.count(std::string(ap_id))) return SyncState::Rejected;
    if (failed.count(std::string(ap_id))) return SyncState::Failed;
    if (!has_token) return SyncState::NoToken;
    if (sync_failed) return SyncState::Failed;
    return SyncState::Pending;
}

std::string SyncStateText(Context& c, SyncState state) {
    switch (state) {
        case SyncState::NotComplete:
            return c.text.Text("details.sync.not_complete", "-");
        case SyncState::Synced:
            return c.text.Text("details.sync.synced", "Synced");
        case SyncState::Rejected:
            return c.text.Text("details.sync.rejected", "Rejected");
        case SyncState::NoToken:
            return c.text.Text("details.sync.no_token", "No token");
        case SyncState::Failed:
            return c.text.Text("details.sync.failed", "Sync failed");
        case SyncState::Pending:
            return c.text.Text("details.sync.pending", "Pending");
    }
    return c.text.Text("details.sync.pending", "Pending");
}

std::string DetailStatusText(Context& c, Completion completion, UnknownReason reason,
                             bool child_not_loaded) {
    if (child_not_loaded) {
        return c.text.Text("status.no_record", "No record") + " \u00B7 " +
            c.text.Text("details.not_loaded", "not loaded");
    }
    auto text = CompletionText(c, completion);
    if (completion == Completion::Unknown)
        text += " \u00B7 " + UnknownReasonText(c, reason);
    return text;
}

struct DetailRef {
    const apbridge::Point* point{};
    Completion completion{Completion::Unknown};
    UnknownReason reason{UnknownReason::None};
    bool child{};
    bool inferred{};
    bool child_not_loaded{};
    bool playable{};
};

void BuildDetails(Context& c, Model& model, const DetailFilter& filter,
                  const std::set<std::string>& ap_done,
                  const std::set<std::string>& synced,
                  const std::set<std::string>& rejected,
                  const std::set<std::string>& failed,
                  bool has_token, bool sync_failed) {
    const Region* region = c.index.Get(c.scan_region_id);
    if (!region) return;
    const std::string child_category = c.text.Text("category.child_chest", "Chest (child)");
    std::vector<DetailRef> matched;
    const auto scanned = std::min({c.scan_cursor, c.scan_results.size(),
                                   c.scan_candidates.size()});
    for (std::size_t i = 0; i < scanned; ++i) {
        const auto& candidate = *c.scan_candidates[i];
        const auto completion = c.scan_results[i];
        const auto reason = i < c.scan_unknown_reasons.size()
            ? c.scan_unknown_reasons[i] : UnknownReason::None;
        bool playable = false;
        for (const auto& point : candidate.points) {
            if (point.policy == apbridge::Policy::Playable && point.playable_id > 0) {
                playable = true;
                break;
            }
        }
        for (const auto& point : candidate.points) {
            if (!PolicyEnabled(c, point.policy)) continue;
            const bool search_match = filter.search.empty() ||
                ContainsInsensitive(point.name, filter.search) ||
                ContainsInsensitive(point.ap_id, filter.search) ||
                ContainsInsensitive(point.category, filter.search);
            if (!filter.category.empty() && point.category != filter.category) continue;
            if (!DetailStatusMatches(filter.status, completion) || !search_match) continue;
            matched.push_back({&point, completion, reason, false, false, false, playable});
        }
    }
    if (c.include_chests.load(std::memory_order_relaxed) &&
        c.child_chest_results.size() == region->child_chests.size()) {
        for (std::size_t i = 0; i < region->child_chests.size(); ++i) {
            const bool inferred = i < c.child_chest_inferred.size() &&
                c.child_chest_inferred[i];
            const bool is_matched = i < c.child_chest_matched.size() &&
                c.child_chest_matched[i];
            const auto completion = inferred ? Completion::Complete
                : (is_matched ? c.child_chest_results[i] : Completion::Unknown);
            const bool child_not_loaded = !inferred && !is_matched;
            const auto& point = region->child_chests[i];
            const bool search_match = filter.search.empty() ||
                ContainsInsensitive(point.name, filter.search) ||
                ContainsInsensitive(point.ap_id, filter.search) ||
                ContainsInsensitive(child_category, filter.search);
            if (!filter.category.empty() && child_category != filter.category) continue;
            if (!DetailStatusMatches(filter.status, completion) || !search_match) continue;
            matched.push_back({&point, completion, UnknownReason::None, true,
                               inferred, child_not_loaded, false});
        }
    }

    model.detail_total = static_cast<std::uint32_t>(matched.size());
    model.detail_pages = matched.empty() ? 1u :
        (model.detail_total + kDetailPageSize - 1) / kDetailPageSize;
    const auto page = std::min(filter.page, model.detail_pages - 1);
    model.detail_page = page;
    const auto begin = static_cast<std::size_t>(page) * kDetailPageSize;
    const auto end = std::min(begin + kDetailPageSize, matched.size());
    for (std::size_t i = 0; i < matched.size(); ++i) {
        const auto& ref = matched[i];
        const auto state = ClassifySync(ref.completion == Completion::Complete,
            ref.point->ap_id, ap_done, synced, rejected, failed, has_token, sync_failed);
        switch (state) {
            case SyncState::Synced: ++model.detail_synced; break;
            case SyncState::Rejected: ++model.detail_rejected; break;
            case SyncState::NoToken: ++model.detail_no_token; break;
            case SyncState::Failed: ++model.detail_failed; break;
            case SyncState::Pending: ++model.detail_pending; break;
            case SyncState::NotComplete: break;
        }
        if (i < begin || i >= end) continue;
        DetailRow row;
        row.category = ref.child ? child_category : ref.point->category;
        row.name = ref.point->name;
        row.map_id = ref.point->map_id ? std::to_string(ref.point->map_id) : "-";
        row.ap_id = ref.point->ap_id;
        row.status = DetailStatusText(c, ref.completion, ref.reason, ref.child_not_loaded);
        row.sync = SyncStateText(c, state);
        if (ref.child) {
            row.source = ref.inferred
                ? c.text.Text("details.source.inferred", "Inferred (rewards claimed)")
                : (ref.child_not_loaded
                    ? c.text.Text("details.source.child_unloaded", "Chest child (not loaded)")
                    : c.text.Text("details.source.chest", "Chest object"));
        } else if (ref.playable) {
            row.source = c.text.Text("details.source.playable", "Playable");
        } else {
            row.source = c.text.Text("details.source.server", "ServerMap");
        }
        model.details.push_back(std::move(row));
    }
}

std::string ChoiceRegion(int choice) {
    switch (choice) {
        case 1: return "xysg";
        case 2: return "fls";
        case 3: return "xll";
        default: return {};
    }
}

std::string RegionLabel(Context& c, std::string_view id) {
    if (id == "xysg") return c.text.Text("region.xysg", "New Sprout Valley");
    if (id == "fls") return c.text.Text("region.fls", "Frisia");
    if (id == "xll") return c.text.Text("region.xll", "Xialulu Village");
    return std::string(id);
}

std::shared_ptr<Model> BuildModel(Context& c, Phase phase, std::string message) {
    auto model = std::make_shared<Model>();
    model->phase = phase;
    model->message = std::move(message);
    model->plugin_version = std::string(kPluginVersion);
    model->cabbird_version = c.cabbird_version;
    model->index_source = c.index.SourceVersion();
    if (!c.scan_region_id.empty()) model->region = RegionLabel(c, c.scan_region_id);
    const Region* region = c.index.Get(c.scan_region_id);
    if (!region) return model;

    model->objects_total = static_cast<std::uint32_t>(c.scan_candidates.size());
    model->objects_scanned = static_cast<std::uint32_t>(
        std::min(c.scan_cursor, c.scan_candidates.size()));
    std::map<std::string, CategoryCount> rows;
    const std::size_t scanned = std::min({
        c.scan_cursor, c.scan_results.size(), c.scan_candidates.size()});
    for (std::size_t i = 0; i < scanned; ++i) {
        const auto completion = c.scan_results[i];
        for (const auto& point : c.scan_candidates[i]->points) {
            if (!PolicyEnabled(c, point.policy)) continue;
            auto& row = rows[point.category];
            row.category = point.category;
            ++row.total;
            ++model->points_total;
            const bool server_point = point.policy == Policy::Safe || point.policy == Policy::Chest;
            if (server_point) {
                ++model->server_points_total;
                if (completion == Completion::Unknown) ++model->server_points_unknown;
            }
            switch (completion) {
                case Completion::Complete:
                    ++row.complete;
                    ++model->complete;
                    ++model->exportable;
                    break;
                case Completion::Incomplete:
                    ++row.incomplete;
                    ++model->incomplete;
                    break;
                case Completion::Unknown: {
                    ++row.unknown;
                    ++model->unknown;
                    const auto reason = i < c.scan_unknown_reasons.size()
                        ? c.scan_unknown_reasons[i] : UnknownReason::None;
                    switch (reason) {
                        case UnknownReason::NoServerRecord: ++model->unknown_no_record; break;
                        case UnknownReason::NotActive: ++model->unknown_not_active; break;
                        case UnknownReason::NoMapRow: ++model->unknown_no_map_row; break;
                        case UnknownReason::NotInCollection: ++model->unknown_not_in_collection; break;
                        default: ++model->unknown_unclassified; break;
                    }
                    break;
                }
                case Completion::Unavailable:
                    ++row.unavailable;
                    ++model->unavailable;
                    break;
            }
        }
    }
    for (auto& [_, row] : rows) model->categories.push_back(std::move(row));
    model->server_partial = model->server_points_total >= 50 &&
        model->server_points_unknown * 2 > model->server_points_total;
    model->scene_warning = c.scan_scene_warning;

    model->child_chest_error = c.child_chest_error;
    model->apbettermap_path = c.apbettermap_path;
    model->apbettermap_error = c.apbettermap_error;
    model->child_chests_total = static_cast<std::uint32_t>(region->child_chests.size());
    for (std::size_t i = 0; i < region->child_chests.size(); ++i) {
        const bool matched = i < c.child_chest_matched.size() && c.child_chest_matched[i];
        const bool inferred = i < c.child_chest_inferred.size() && c.child_chest_inferred[i];
        if (inferred) {
            ++model->child_chests_inferred;
            if (c.include_chests.load(std::memory_order_relaxed)) ++model->exportable;
            continue;
        }
        if (!matched) continue;
        ++model->child_chests_matched;
        const auto completion = i < c.child_chest_results.size()
            ? c.child_chest_results[i] : Completion::Unknown;
        switch (completion) {
            case Completion::Complete:
                ++model->child_chests_complete;
                if (c.include_chests.load(std::memory_order_relaxed)) ++model->exportable;
                break;
            case Completion::Incomplete: ++model->child_chests_incomplete; break;
            case Completion::Unknown: ++model->child_chests_unknown; break;
            case Completion::Unavailable: ++model->child_chests_unavailable; break;
        }
    }

    if (c.include_chests.load(std::memory_order_relaxed) && model->child_chests_total) {
        CategoryCount row;
        row.category = c.text.Text("category.child_chest", "Chest (child)");
        row.total = model->child_chests_total;
        row.complete = model->child_chests_complete + model->child_chests_inferred;
        row.incomplete = model->child_chests_incomplete;
        row.unknown = model->child_chests_unknown +
            (model->child_chests_total > model->child_chests_matched + model->child_chests_inferred
                 ? model->child_chests_total - model->child_chests_matched - model->child_chests_inferred
                 : 0);
        row.unavailable = model->child_chests_unavailable;
        model->points_total += row.total;
        model->complete += row.complete;
        model->incomplete += row.incomplete;
        model->unknown += row.unknown;
        model->unavailable += row.unavailable;
        model->categories.push_back(std::move(row));
    }

    // Categories that never expose a ServerMap completion state. They are not
    // scanned, but the user still deserves to see why they are absent.
    std::map<std::string, std::uint32_t> unsupported;
    for (const auto& candidate : region->candidates) {
        for (const auto& point : candidate.points) {
            if (point.policy == Policy::Unsupported) {
                ++unsupported[point.category];
                ++model->unsupported_total;
            }
        }
    }
    for (auto& [category, count] : unsupported)
        model->unsupported_categories.emplace_back(std::move(category), count);
    {
        std::lock_guard lock(c.ap_ui_mutex);
        model->ap_root = c.ap_location.root;
        model->ap_error = c.apbettermap_error;
        model->ap_version = c.ap_location.version;
        model->ap_source = c.ap_location.source;
        model->ap_token_present = !c.ap_lan_token.empty();
        model->ap_port = c.ap_lan_port;
        std::map<std::string, bool> groups;
        for (const auto& [category, enabled] : c.ap_filters) {
            const auto group = FilterGroupKey(category);
            if (group.empty()) continue;
            auto found = groups.find(std::string(group));
            if (found == groups.end()) groups.emplace(std::string(group), enabled);
            else found->second = found->second || enabled;
        }
        bool first_group = true;
        for (const auto& [group, enabled] : groups) {
            if (enabled) continue;
            if (!first_group) model->ap_filters_disabled += "\u3001";
            first_group = false;
            model->ap_filters_disabled += FilterGroupLabel(c, group);
        }
    }
    if (phase == Phase::Ready && !c.scan_candidates.empty() &&
        c.scan_cursor >= c.scan_candidates.size()) {
        std::set<std::string> ap_done_ids;
        {
            std::lock_guard lock(c.ap_ui_mutex);
            if (!c.scan_region_id.empty()) {
                if (c.ap_done_region != c.scan_region_id ||
                    c.ap_done_generation != c.apbettermap_generation) {
                    c.ap_done_region = c.scan_region_id;
                    c.ap_done_generation = c.apbettermap_generation;
                    c.ap_done_ids = ParseDoneIds(c.apbettermap_text, c.scan_region_id);
                }
                ap_done_ids = c.ap_done_ids;
            }
        }
        std::set<std::string> synced_done;
        std::set<std::string> rejected_done;
        std::set<std::string> failed_done;
        {
            std::lock_guard lock(c.done_mutex);
            synced_done = c.synced_done;
            rejected_done = c.rejected_done;
            failed_done = c.failed_done;
        }
        const bool sync_failed = c.sync_failed.load(std::memory_order_relaxed);
        auto filter = c.detail_filter.load(std::memory_order_acquire);
        if (!filter) filter = std::make_shared<const DetailFilter>();
        BuildDetails(c, *model, *filter, ap_done_ids, synced_done, rejected_done,
                     failed_done, model->ap_token_present, sync_failed);
    }
    {
        std::lock_guard lock(c.ap_health_mutex);
        model->ap_health_ok = c.ap_health_ok;
        model->ap_health = c.ap_health_text;
        if (!c.ap_health_ok && model->ap_health.empty() && c.ap_health_code)
            model->ap_health = "HTTP " + std::to_string(c.ap_health_code);
    }
    return model;
}

void LogUnknownBreakdown(Context& c) {
    if (!c.core || !c.core->log) return;
    std::uint32_t no_record{}, not_active{}, no_row{}, not_in_collection{},
        unclassified{}, total{};
    std::string samples;
    struct CategoryReasons {
        std::uint32_t no_record{};
        std::uint32_t not_active{};
        std::uint32_t no_row{};
        std::uint32_t not_in_collection{};
        std::uint32_t unclassified{};
    };
    std::map<std::string, CategoryReasons> by_category;
    const auto size = std::min({c.scan_candidates.size(), c.scan_results.size(),
                                c.scan_unknown_reasons.size()});
    for (std::size_t i = 0; i < size; ++i) {
        if (c.scan_results[i] != Completion::Unknown) continue;
        ++total;
        const auto reason = c.scan_unknown_reasons[i];
        std::string category = "Uncategorized";
        if (c.scan_candidates[i] && !c.scan_candidates[i]->points.empty())
            category = c.scan_candidates[i]->points.front().category;
        auto& reason_row = by_category[category];
        switch (reason) {
            case UnknownReason::NoServerRecord: ++no_record; ++reason_row.no_record; break;
            case UnknownReason::NotActive: ++not_active; ++reason_row.not_active; break;
            case UnknownReason::NoMapRow: ++no_row; ++reason_row.no_row; break;
            case UnknownReason::NotInCollection:
                ++not_in_collection; ++reason_row.not_in_collection; break;
            default: ++unclassified; ++reason_row.unclassified; break;
        }
        if (samples.size() < 6000 && c.scan_candidates[i] && !c.scan_candidates[i]->points.empty()) {
            const auto& point = c.scan_candidates[i]->points.front();
            if (!samples.empty()) samples += "; ";
            samples += point.category + " " + point.ap_id + " = " +
                UnknownReasonKey(reason);
        }
    }
    if (!total) return;
    std::string categories;
    for (const auto& [category, reason] : by_category) {
        if (!categories.empty()) categories += "; ";
        categories += category + " noRecord=" + std::to_string(reason.no_record) +
            " notActive=" + std::to_string(reason.not_active) +
            " noMapRow=" + std::to_string(reason.no_row) +
            " notInCollection=" + std::to_string(reason.not_in_collection) +
            " unclassified=" + std::to_string(reason.unclassified);
    }
    const std::string detail = "APbetterMap bridge unknown breakdown: total=" +
        std::to_string(total) + " noRecord=" + std::to_string(no_record) +
        " notActive=" + std::to_string(not_active) + " noMapRow=" +
        std::to_string(no_row) + " notInCollection=" + std::to_string(not_in_collection) +
        " unclassified=" + std::to_string(unclassified) +
        " byCategory=[" + categories + "] samples=[" + samples + "]";
    c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
}

void Publish(Context& c, std::shared_ptr<const Model> model) {
    c.model.store(std::move(model), std::memory_order_release);
}

void Republish(Context& c) {
    const auto previous = c.model.load(std::memory_order_acquire);
    const auto phase = previous ? previous->phase : Phase::Idle;
    const auto message = previous ? previous->message : std::string{};
    Publish(c, BuildModel(c, phase, message));
}

void Fail(Context& c, std::string message) {
    c.scanning = false;
    c.command.store(Command::None, std::memory_order_release);
    c.probe = WorldProbe{};
    Publish(c, BuildModel(c, Phase::Failed, std::move(message)));
}

void BeginScan(Context& c) {
    c.scanning = true;
    c.scan_region_id.clear();
    c.scan_world_id = 0;
    c.scan_local_map_id = 0;
    c.scan_scene_warning.clear();
    c.scan_candidates.clear();
    c.scan_policy_mask = 0;
    c.scan_results.clear();
    c.scan_unknown_reasons.clear();
    c.scan_local_types.clear();
    c.scan_local_types_ready = false;
    c.scan_local_types_error.clear();
    c.scan_refresh_done = false;
    c.scan_refresh_pending = false;
    c.scan_refresh_cursor = 0;
    c.scan_refresh_requested = 0;
    c.scan_refresh_before_unknown = 0;
    c.child_chest_results.clear();
    c.child_chest_matched.clear();
    c.child_chest_inferred.clear();
    c.child_chest_inferred_game.clear();
    c.child_chest_error.clear();
    c.chest_probe = ChestProbe{};
    c.playable_probe = PlayableProbe{};
    c.playable_reward_cache.clear();
    c.scan_cursor = 0;
    c.consecutive_failures = 0;
    c.publish_counter = 0;
    c.probe = WorldProbe{};
    c.detail_filter.store(std::make_shared<const DetailFilter>(), std::memory_order_release);
    c.detail_reset_requested.store(true, std::memory_order_release);
    c.detail_filter_dirty.store(false, std::memory_order_release);
    c.command.store(Command::None, std::memory_order_release);
    Publish(c, BuildModel(c, Phase::Scanning, Localized(c, "scan.reading_world", "Reading current world...")));
}

void ApplyParentChestInference(Context& c, const Region& region);
std::string JsonStringField(std::string_view text, std::string_view key);
void SetApPathBuffer(Context& c, std::string_view value);
bool ApbetterMapSaysDone(const Context& c, std::string_view id);
void LoadApbetterMapProgress(Context& c);
bool SaveSettingsDocument(Context& c, std::string_view path, int port);
bool ReadTextIfStable(const std::filesystem::path& path, std::string& text);
void QueueAllDone(Context& c);

void ApplyGamePlayableInference(Context& c, const Runtime& runtime, const Region& region) {
    if (c.child_chest_results.size() != region.child_chests.size()) return;
    std::string error;
    if (!c.playable_probe.Resolve(runtime, error)) {
        if (c.child_chest_error.empty())
            c.child_chest_error = "Playable completion API unavailable: " + error;
        return;
    }
    const auto before_inferred = std::count(c.child_chest_inferred.begin(),
                                            c.child_chest_inferred.end(), true);
    for (std::size_t i = 0; i < region.child_chests.size(); ++i) {
        if (c.child_chest_matched[i] || c.child_chest_inferred[i]) continue;
        std::int32_t playable_id{};
        if (!PlayableProbe::ParsePlayableId(region.child_chests[i].ap_id, playable_id)) continue;
        auto found = c.playable_reward_cache.find(playable_id);
        if (found == c.playable_reward_cache.end()) {
            bool claimed{};
            if (!c.playable_probe.AllRewardsClaimed(runtime, playable_id, claimed, error)) {
                if (c.child_chest_error.empty())
                    c.child_chest_error = "Cannot read playable reward state: " + error;
                continue;
            }
            found = c.playable_reward_cache.emplace(playable_id, claimed).first;
        }
        if (!found->second) continue;
        c.child_chest_results[i] = Completion::Complete;
        c.child_chest_inferred[i] = true;
        if (i < c.child_chest_inferred_game.size()) c.child_chest_inferred_game[i] = true;
    }
    const auto after_inferred = std::count(c.child_chest_inferred.begin(),
                                           c.child_chest_inferred.end(), true);
    if (after_inferred > before_inferred && c.core && c.core->log) {
        const std::string detail = "APbetterMap bridge playable inference: playableIds=" +
            std::to_string(c.playable_reward_cache.size()) + " inferred=" +
            std::to_string(after_inferred);
        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
    }
}

Completion QueryPlayable(Context& c, const Runtime& runtime, std::int32_t playable_id,
                         std::string& error) {
    if (!c.playable_probe.Resolve(runtime, error)) return Completion::Unavailable;
    bool finished{}, has_finished{}, claimed{};
    bool any = false;
    if (c.playable_probe.Finished(runtime, playable_id, finished, error)) {
        any = true;
        if (finished) return Completion::Complete;
    }
    if (c.playable_probe.HasFinished(runtime, playable_id, has_finished, error)) {
        any = true;
        if (has_finished) return Completion::Complete;
    }
    if (c.playable_probe.AllRewardsClaimed(runtime, playable_id, claimed, error)) {
        any = true;
        if (claimed) return Completion::Complete;
    }
    return any ? Completion::Incomplete : Completion::Unavailable;
}

void ScanChildChests(Context& c, const Runtime& runtime, Object* server, const Region& region) {
    c.child_chest_error.clear();
    if (region.child_chests.empty()) return;
    std::string error;
    if (!c.chest_probe.Resolve(runtime, error)) {
        c.child_chest_error = "Chest child scan API unavailable: " + error;
        return;
    }
    std::vector<ChestObject> loaded;
    std::size_t raw_interactions{};
    if (!c.chest_probe.Enumerate(runtime, loaded, error, &raw_interactions)) {
        c.child_chest_error = "Cannot read loaded chest objects: " + error;
        return;
    }
    struct Match {
        double distance;
        std::size_t point;
        std::size_t chest;
    };
    std::vector<Match> matches;
    for (std::size_t point_index = 0; point_index < region.child_chests.size(); ++point_index) {
        const auto& point = region.child_chests[point_index];
        for (std::size_t chest_index = 0; chest_index < loaded.size(); ++chest_index) {
            const auto& chest = loaded[chest_index];
            const double dx = point.x - chest.position[0];
            const double dy = point.y - chest.position[1];
            const double dz = point.z - chest.position[2];
            const double distance = dx * dx + dy * dy + dz * dz;
            if (distance <= 25.0) matches.push_back({distance, point_index, chest_index});
        }
    }
    std::sort(matches.begin(), matches.end(), [](const Match& a, const Match& b) {
        return a.distance < b.distance;
    });
    std::vector<bool> used_chest(loaded.size(), false);
    for (const auto& match : matches) {
        if (c.child_chest_matched[match.point] || used_chest[match.chest]) continue;
        used_chest[match.chest] = true;
        c.child_chest_matched[match.point] = true;
        c.child_chest_inferred[match.point] = false;
        c.child_chest_inferred_game[match.point] = false;
        c.child_chest_results[match.point] = c.probe.Query(
            runtime, server, loaded[match.chest].map_id, error);
    }
    std::uint32_t complete{}, incomplete{}, unknown{}, unavailable{};
    for (std::size_t i = 0; i < region.child_chests.size(); ++i) {
        if (!c.child_chest_matched[i]) continue;
        switch (c.child_chest_results[i]) {
            case Completion::Complete: ++complete; break;
            case Completion::Incomplete: ++incomplete; break;
            case Completion::Unknown: ++unknown; break;
            case Completion::Unavailable: ++unavailable; break;
        }
    }
    if (c.core && c.core->log) {
        const std::string detail = "APbetterMap bridge chest scan: rawInteractions=" +
            std::to_string(raw_interactions) + " loaded=" +
            std::to_string(loaded.size()) + " childPoints=" +
            std::to_string(region.child_chests.size()) + " matched=" +
            std::to_string(std::count(c.child_chest_matched.begin(), c.child_chest_matched.end(), true)) +
            " complete=" + std::to_string(complete) + " incomplete=" +
            std::to_string(incomplete) + " unknown=" + std::to_string(unknown) +
            " unavailable=" + std::to_string(unavailable);
        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
    }
}

void GameTick(Context& c, const Runtime& runtime) {
    std::string error;
    if (!c.probe.Resolve(runtime, error)) {
        Fail(c, LocalizedFormat(c, "error.api", "Cannot resolve game API: {0}", {error}));
        return;
    }
    if (c.scan_region_id.empty()) {
        std::int32_t world_id{};
        if (!c.probe.CurrentWorld(runtime, world_id, error)) {
            if (++c.publish_counter % kPublishEvery == 0)
                Publish(c, BuildModel(c, Phase::Scanning,
                    LocalizedFormat(c, "scan.waiting_world_reason", "Waiting for the world map: {0}", {error})));
            return;
        }
        if (!world_id) {
            if (++c.publish_counter % kPublishEvery == 0)
                Publish(c, BuildModel(c, Phase::Scanning, Localized(c, "scan.waiting_world", "Waiting for the world map...")));
            return;
        }
        const auto choice = c.region_choice.load(std::memory_order_relaxed);
        const Region* region = choice == 0 ? c.index.MatchWorld(world_id)
                                           : c.index.Get(ChoiceRegion(choice));
        if (!region) {
            Fail(c, LocalizedFormat(c, "scan.world_unmatched",
                    "World ID {0} cannot be matched; select a region above and retry", {std::to_string(world_id)}));
            return;
        }
        c.scan_region_id = region->id;
        c.scan_world_id = world_id;
        c.scan_candidates.clear();
        for (const auto& candidate : region->candidates) {
            for (const auto& point : candidate.points) {
                if (PolicyEnabled(c, point.policy)) {
                    c.scan_candidates.push_back(&candidate);
                    break;
                }
            }
        }
        c.scan_policy_mask = PolicyMask(c);
        c.scan_results.assign(c.scan_candidates.size(), Completion::Unavailable);
        c.scan_unknown_reasons.assign(c.scan_candidates.size(), UnknownReason::None);
        if (c.include_chests.load(std::memory_order_relaxed)) {
            c.child_chest_results.assign(region->child_chests.size(), Completion::Unknown);
            c.child_chest_matched.assign(region->child_chests.size(), false);
            c.child_chest_inferred.assign(region->child_chests.size(), false);
            c.child_chest_inferred_game.assign(region->child_chests.size(), false);
            c.child_chest_error.clear();
            c.chest_probe = ChestProbe{};
            c.playable_probe = PlayableProbe{};
            c.playable_reward_cache.clear();
            ApplyParentChestInference(c, *region);
        } else {
            c.child_chest_results.clear();
            c.child_chest_matched.clear();
            c.child_chest_inferred.clear();
            c.child_chest_error.clear();
        }
        c.scan_cursor = 0;
        if (c.scan_candidates.empty()) {
            c.scanning = false;
            c.command.store(Command::None, std::memory_order_release);
            Publish(c, BuildModel(c, Phase::Ready,
                Localized(c, "scan.no_candidates",
                    "No scannable points for these options; enable permanent states or chests")));
            return;
        }
        Publish(c, BuildModel(c, Phase::Scanning,
            LocalizedFormat(c, "scan.scanning_region", "Scanning {0} ({1} objects)...",
                {RegionLabel(c, c.scan_region_id), std::to_string(c.scan_candidates.size())})));
    }

    const Region* region = c.index.Get(c.scan_region_id);
    if (!region) {
        Fail(c, Localized(c, "scan.region_missing", "Region not found in the point index"));
        return;
    }
    std::int32_t current_world{};
    if (c.probe.CurrentWorld(runtime, current_world, error) && c.scan_world_id &&
        current_world != c.scan_world_id) {
        Fail(c, Localized(c, "scan.world_changed", "World changed during scan; scan again"));
        return;
    }

    Scene scene;
    const auto scene_status = c.probe.SceneState(runtime, scene, error);
    if (scene_status == SceneStatus::Waiting) {
        if (++c.publish_counter % kPublishEvery == 0)
            Publish(c, BuildModel(c, Phase::Scanning, LocalizedFormat(c, "scan.waiting_scene", "Waiting for the world map: {0}", {error})));
        return;
    }
    if (scene_status == SceneStatus::Failed) {
        Fail(c, LocalizedFormat(c, "scan.scene_failed", "Cannot read the scene: {0}", {error}));
        return;
    }
    std::int32_t local_map_id{};
    if (c.probe.LocalMapId(runtime, scene, local_map_id)) {
        c.scan_local_map_id = local_map_id;
        if (local_map_id > 0 && c.scan_world_id > 0 && local_map_id != c.scan_world_id) {
            c.scan_scene_warning = "LocalMap ID " + std::to_string(local_map_id) +
                " differs from world ID " + std::to_string(c.scan_world_id);
        }
    }
    if (c.scan_cursor == 0 && c.core && c.core->log) {
        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO,
            StringView("APbetterMap bridge scan start: worldId=" +
                std::to_string(c.scan_world_id) + " localMapId=" +
                std::to_string(c.scan_local_map_id) +
                (c.scan_scene_warning.empty() ? "" : " warning=" + c.scan_scene_warning)));
    }
    if (!c.scan_local_types_ready) {
        c.scan_local_types_ready = true;
        if (!c.probe.BuildLocalObjectIndex(runtime, scene, c.scan_local_types,
                                           c.scan_local_types_error) &&
            c.core && c.core->log) {
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                StringView("APbetterMap bridge LocalMap index unavailable: " +
                    c.scan_local_types_error));
        }
    }

    std::uint32_t budget = kBatch;
    while (c.scan_cursor < c.scan_candidates.size() && budget-- > 0) {
        const auto& candidate = *c.scan_candidates[c.scan_cursor];
        std::int32_t playable_id{};
        for (const auto& point : candidate.points) {
            if (point.policy == Policy::Playable && point.playable_id > 0) {
                playable_id = point.playable_id;
                break;
            }
        }
        const auto completion = playable_id > 0
            ? QueryPlayable(c, runtime, playable_id, error)
            : c.probe.Query(runtime, scene.server, candidate.map_id, error);
        c.scan_results[c.scan_cursor] = completion;
        if (completion == Completion::Unknown && c.scan_cursor < c.scan_unknown_reasons.size()) {
            std::int32_t spawner{};
            c.scan_unknown_reasons[c.scan_cursor] = c.probe.ClassifyUnknown(
                runtime, scene, candidate.map_id, c.scan_world_id,
                &c.scan_local_types, &spawner);
        }
        ++c.scan_cursor;
        if (completion == Completion::Unavailable) {
            if (++c.consecutive_failures >= kMaximumConsecutiveFailures) {
                Fail(c, LocalizedFormat(c, "scan.query_failed", "Consecutive query failures: {0}", {error}));
                return;
            }
        } else {
            c.consecutive_failures = 0;
        }
    }

    if (c.scan_cursor >= c.scan_candidates.size()) {
        if (!c.scan_refresh_done && !c.scan_refresh_pending) {
            std::uint32_t unknown{};
            for (const auto completion : c.scan_results)
                if (completion == Completion::Unknown) ++unknown;
            c.scan_refresh_before_unknown = unknown;
            c.scan_refresh_done = true;
            if (unknown) {
                c.scan_refresh_pending = true;
                c.scan_refresh_at = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(2000);
                c.scan_refresh_cursor = 0;
                std::uint32_t requested{};
                for (std::size_t i = 0; i < c.scan_candidates.size(); ++i) {
                    if (c.scan_results[i] != Completion::Unknown) continue;
                    if (requested >= 256) break;
                    if (c.probe.RequestServerData(runtime, scene.server,
                            c.scan_candidates[i]->map_id)) ++requested;
                }
                c.scan_refresh_requested = requested;
                if (c.core && c.core->log) {
                    c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO,
                        StringView("APbetterMap bridge server query refresh: requested=" +
                            std::to_string(requested) + " unknown=" + std::to_string(unknown)));
                }
                if (!requested) {
                    c.scan_refresh_pending = false;
                } else {
                    Publish(c, BuildModel(c, Phase::Scanning,
                        LocalizedFormat(c, "scan.requesting", "Requesting completion states for {0} records...",
                            {std::to_string(requested)})));
                    return;
                }
            }
        }
        if (c.scan_refresh_pending) {
            if (std::chrono::steady_clock::now() < c.scan_refresh_at) {
                if (++c.publish_counter % kPublishEvery == 0)
                    Publish(c, BuildModel(c, Phase::Scanning, Localized(c, "scan.waiting_server", "Waiting for server record states...")));
                return;
            }
            std::uint32_t refresh_budget = kBatch * 2;
            while (c.scan_refresh_cursor < c.scan_candidates.size() && refresh_budget-- > 0) {
                const auto index = c.scan_refresh_cursor++;
                if (c.scan_results[index] != Completion::Unknown) continue;
                const auto& candidate = *c.scan_candidates[index];
                const auto completion = c.probe.Query(runtime, scene.server,
                                                      candidate.map_id, error);
                if (completion == Completion::Unavailable) continue;
                c.scan_results[index] = completion;
                if (completion == Completion::Unknown) {
                    std::int32_t spawner{};
                    c.scan_unknown_reasons[index] = c.probe.ClassifyUnknown(
                        runtime, scene, candidate.map_id, c.scan_world_id,
                        &c.scan_local_types, &spawner);
                } else {
                    c.scan_unknown_reasons[index] = UnknownReason::None;
                }
            }
            if (c.scan_refresh_cursor < c.scan_candidates.size()) {
                if (++c.publish_counter % kPublishEvery == 0)
                    Publish(c, BuildModel(c, Phase::Scanning, Localized(c, "scan.rechecking", "Rechecking records...")));
                return;
            }
            c.scan_refresh_pending = false;
            std::uint32_t remaining{};
            for (const auto completion : c.scan_results)
                if (completion == Completion::Unknown) ++remaining;
            if (c.core && c.core->log) {
                const auto recovered = c.scan_refresh_before_unknown > remaining
                    ? c.scan_refresh_before_unknown - remaining : 0;
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO,
                    StringView("APbetterMap bridge server query result: beforeUnknown=" +
                        std::to_string(c.scan_refresh_before_unknown) +
                        " afterUnknown=" + std::to_string(remaining) +
                        " recovered=" + std::to_string(recovered)));
            }
        }
        if (c.include_chests.load(std::memory_order_relaxed) && !region->child_chests.empty()) {
            ScanChildChests(c, runtime, scene.server, *region);
            ApplyGamePlayableInference(c, runtime, *region);
            ApplyParentChestInference(c, *region);
        }
        LogUnknownBreakdown(c);
        QueueAllDone(c);
        c.scanning = false;
        c.command.store(Command::None, std::memory_order_release);
        auto model = BuildModel(c, Phase::Ready,
            Localized(c, "scan.complete", "Scan complete; confirmed points were written to APbetterMap"));
        Publish(c, std::move(model));
        return;
    }
    if (++c.publish_counter % kPublishEvery == 0)
        Publish(c, BuildModel(c, Phase::Scanning, Localized(c, "scan.scanning", "Scanning...")));
}

void PromoteNearbyChildChests(Context& c, const Runtime& runtime, const Region& region) {
    if (region.child_chests.empty() || !c.player || !c.player->snapshot) return;
    if (c.child_chest_results.size() != region.child_chests.size()) return;
    std::string error;
    if (!c.playable_probe.Resolve(runtime, error)) return;

    CabbirdUnityPlayerSnapshotV1 snapshot{sizeof(CabbirdUnityPlayerSnapshotV1)};
    if (!Succeeded(c.player->snapshot(c.player->user, &snapshot))) return;
    if (!(snapshot.flags & CABBIRD_UNITY_PLAYER_V1_VALID)) return;

    constexpr double kNearbyRadiusSq = 40.0 * 40.0;
    std::set<std::int32_t> playable_ids;
    for (std::size_t i = 0; i < region.child_chests.size(); ++i) {
        if (c.child_chest_results[i] == Completion::Complete) continue;
        const auto& point = region.child_chests[i];
        const double dx = point.x - snapshot.position[0];
        const double dy = point.y - snapshot.position[1];
        const double dz = point.z - snapshot.position[2];
        if (dx * dx + dy * dy + dz * dz > kNearbyRadiusSq) continue;
        std::int32_t playable_id{};
        if (PlayableProbe::ParsePlayableId(point.ap_id, playable_id))
            playable_ids.insert(playable_id);
    }
    for (const auto playable_id : playable_ids) {
        bool claimed{};
        if (!c.playable_probe.AllRewardsClaimed(runtime, playable_id, claimed, error) || !claimed)
            continue;
        for (std::size_t i = 0; i < region.child_chests.size(); ++i) {
            if (c.child_chest_results[i] == Completion::Complete) continue;
            std::int32_t child_playable{};
            if (!PlayableProbe::ParsePlayableId(region.child_chests[i].ap_id, child_playable) ||
                child_playable != playable_id) continue;
            c.child_chest_results[i] = Completion::Complete;
            c.child_chest_inferred[i] = true;
            if (i < c.child_chest_inferred_game.size()) c.child_chest_inferred_game[i] = true;
        }
    }
}

void NearbyChestTick(Context& c, const Runtime& runtime) {
    if (!c.include_chests.load(std::memory_order_relaxed) ||
        c.scan_region_id.empty() || c.child_chest_results.empty()) return;
    const Region* region = c.index.Get(c.scan_region_id);
    if (!region) return;
    std::string error;
    std::int32_t world_id{};
    if (c.probe.CurrentWorld(runtime, world_id, error) && c.scan_world_id &&
        world_id != c.scan_world_id) return;
    if (!c.probe.Resolve(runtime, error)) return;
    Scene scene;
    if (c.probe.SceneState(runtime, scene, error) != SceneStatus::Ready) return;

    const auto before_matched = std::count(c.child_chest_matched.begin(),
                                           c.child_chest_matched.end(), true);
    const auto before_inferred = std::count(c.child_chest_inferred.begin(),
                                            c.child_chest_inferred.end(), true);
    PromoteNearbyChildChests(c, runtime, *region);
    ScanChildChests(c, runtime, scene.server, *region);
    ApplyGamePlayableInference(c, runtime, *region);
    ApplyParentChestInference(c, *region);
    const auto after_matched = std::count(c.child_chest_matched.begin(),
                                          c.child_chest_matched.end(), true);
    const auto after_inferred = std::count(c.child_chest_inferred.begin(),
                                           c.child_chest_inferred.end(), true);
    if (after_matched == before_matched && after_inferred == before_inferred) return;
    QueueAllDone(c);
    const auto previous = c.model.load(std::memory_order_acquire);
    auto model = BuildModel(c, Phase::Ready,
        previous && !previous->message.empty() ? previous->message
            : Localized(c, "scan.nearby_updated", "A nearby point was updated"));
    model->child_chest_error = c.child_chest_error;
    Publish(c, std::move(model));
}

void NearbyPointTick(Context& c, const Runtime& runtime) {
    if (!c.player || !c.player->snapshot) return;
    if (c.scan_region_id.empty() || c.scan_candidates.empty() ||
        c.scan_results.size() != c.scan_candidates.size()) return;
    std::string error;
    std::int32_t world_id{};
    if (c.probe.CurrentWorld(runtime, world_id, error) && c.scan_world_id &&
        world_id != c.scan_world_id) return;
    if (!c.probe.Resolve(runtime, error)) return;
    Scene scene;
    if (c.probe.SceneState(runtime, scene, error) != SceneStatus::Ready) return;

    CabbirdUnityPlayerSnapshotV1 snapshot{sizeof(CabbirdUnityPlayerSnapshotV1)};
    if (!Succeeded(c.player->snapshot(c.player->user, &snapshot))) return;
    if (!(snapshot.flags & CABBIRD_UNITY_PLAYER_V1_VALID)) return;

    constexpr double kNearbyRadiusSq = 40.0 * 40.0;
    std::vector<std::size_t> nearby;
    for (std::size_t i = 0; i < c.scan_candidates.size(); ++i) {
        if (c.scan_results[i] == Completion::Complete) continue;
        bool close = false;
        for (const auto& point : c.scan_candidates[i]->points) {
            const double dx = point.x - snapshot.position[0];
            const double dy = point.y - snapshot.position[1];
            const double dz = point.z - snapshot.position[2];
            if (dx * dx + dy * dy + dz * dz <= kNearbyRadiusSq) {
                close = true;
                break;
            }
        }
        if (!close) continue;
        nearby.push_back(i);
        if (nearby.size() >= 64) break;
    }
    if (nearby.empty()) return;

    bool changed = false;
    for (const auto index : nearby) {
        const auto& candidate = *c.scan_candidates[index];
        std::int32_t playable_id{};
        for (const auto& point : candidate.points) {
            if (point.policy == Policy::Playable && point.playable_id > 0) {
                playable_id = point.playable_id;
                break;
            }
        }
        const auto completion = playable_id > 0
            ? QueryPlayable(c, runtime, playable_id, error)
            : c.probe.Query(runtime, scene.server, candidate.map_id, error);
        if (completion == Completion::Complete) {
            c.scan_results[index] = Completion::Complete;
            changed = true;
        }
    }
    if (!changed) return;
    QueueAllDone(c);
    if (c.core && c.core->log)
        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO,
            StringView("APbetterMap bridge nearby update: a nearby point just became complete"));
    auto model = BuildModel(c, Phase::Ready,
        Localized(c, "scan.nearby_complete", "A nearby point completed and was written to APbetterMap"));
    Publish(c, std::move(model));
}

CabbirdStatusV1 CABBIRD_CALL NearbyChestCallback(void* raw, const CabbirdIl2CppApiV1* api) noexcept {
    try {
        if (!api || api->struct_size < sizeof(*api) || api->api_version != 1)
            return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        auto& c = *static_cast<Context*>(raw);
        const Runtime runtime(*api);
        NearbyChestTick(c, runtime);
        NearbyPointTick(c, runtime);
        return Ok();
    } catch (...) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
}

CabbirdStatusV1 CABBIRD_CALL GameCallback(void* raw, const CabbirdIl2CppApiV1* api) noexcept {
    try {
        if (!api || api->struct_size < sizeof(*api) || api->api_version != 1)
            return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        auto& c = *static_cast<Context*>(raw);
        const Runtime runtime(*api);
        if (c.scanning) GameTick(c, runtime);
        return Ok();
    } catch (const std::exception&) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    } catch (...) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
}

const Region* CurrentRegion(Context& c) {
    return c.index.Get(c.scan_region_id);
}

void CABBIRD_CALL ExportTask(void* raw, CabbirdGenerationHandleV1) noexcept {
    auto& context = *static_cast<Context*>(raw);
    try {
        context.export_task = {};
        const auto pending_export = std::move(context.pending_export);
        if (!pending_export) {
            context.export_pending.store(false, std::memory_order_release);
            return;
        }
        const auto base = context.state_directory.empty()
            ? context.plugin_directory : PathFromUtf8(context.state_directory);
        const auto json_path = base / PathFromUtf8(pending_export->json_relative);
        const auto report_path = base / PathFromUtf8(pending_export->report_relative);
        std::error_code error;
        std::filesystem::create_directories(json_path.parent_path(), error);
        bool json_ok = false;
        {
            std::ofstream out(json_path, std::ios::binary | std::ios::trunc);
            if (out) {
                out.write(pending_export->json.data(),
                          static_cast<std::streamsize>(pending_export->json.size()));
                out.flush();
                json_ok = out.good();
            }
        }
        bool report_ok = false;
        {
            std::ofstream out(report_path, std::ios::binary | std::ios::trunc);
            if (out) {
                out.write(pending_export->report.data(),
                          static_cast<std::streamsize>(pending_export->report.size()));
                out.flush();
                report_ok = out.good();
            }
        }
        auto model = std::make_shared<Model>();
        if (const auto previous = context.model.load(std::memory_order_acquire))
            *model = *previous;
        model->export_path = json_ok ? PathToUtf8(json_path) : std::string{};
        model->report_path = report_ok ? PathToUtf8(report_path) : std::string{};
        if (!json_ok) model->message = Localized(context, "export.write_failed", "Export failed: cannot write plugin state directory");
        else if (!report_ok) model->message = Localized(context, "export.csv_failed", "Progress JSON written, but status CSV failed");
        else if (pending_export->done_count == 0)
            model->message = Localized(context, "export.empty", "Report written; no confirmed points for the current options");
        else model->message = Localized(context, "export.done", "Export complete; import the JSON into APbetterMap");
        context.model.store(model, std::memory_order_release);
    } catch (...) {
        auto model = std::make_shared<Model>();
        if (const auto previous = context.model.load(std::memory_order_acquire))
            *model = *previous;
        model->message = Localized(context, "export.exception", "Export failed: unexpected write error");
        context.model.store(model, std::memory_order_release);
    }
    context.export_pending.store(false, std::memory_order_release);
}

void BuildExport(Context& c) {
    if (c.scanning) {
        Publish(c, BuildModel(c, Phase::Scanning, Localized(c, "export.scanning", "Scan has not completed")));
        return;
    }
    const Region* region = CurrentRegion(c);
    if (!region || c.scan_candidates.empty() ||
        c.scan_results.size() != c.scan_candidates.size() ||
        c.scan_cursor < c.scan_candidates.size()) {
        Publish(c, BuildModel(c, Phase::Idle, Localized(c, "export.scan_first", "Scan the current map first")));
        return;
    }

    std::set<std::string> done_ids;
    for (std::size_t i = 0; i < c.scan_candidates.size(); ++i) {
        if (c.scan_results[i] != Completion::Complete) continue;
        for (const auto& point : c.scan_candidates[i]->points) {
            if (PolicyEnabled(c, point.policy)) done_ids.insert(point.ap_id);
        }
    }
    if (c.include_chests.load(std::memory_order_relaxed)) {
        for (std::size_t i = 0; i < region->child_chests.size(); ++i) {
            const bool confirmed = i < c.child_chest_matched.size() && c.child_chest_matched[i] &&
                i < c.child_chest_results.size() &&
                c.child_chest_results[i] == Completion::Complete;
            const bool inferred = i < c.child_chest_inferred.size() && c.child_chest_inferred[i];
            if (confirmed || inferred) done_ids.insert(region->child_chests[i].ap_id);
        }
    }
    if (c.export_pending.load(std::memory_order_acquire)) {
        Publish(c, BuildModel(c, Phase::Ready, Localized(c, "export.pending", "The previous export is still being written")));
        return;
    }

    const std::string stamp = Timestamp();
    const std::string suffix = c.scan_region_id + "-" + stamp;
    std::string json;
    json.reserve(128 + done_ids.size() * 40);
    json += "{\"kind\":\"APbetterMap-progress\",\"version\":1,\"done\":{\"";
    json += c.scan_region_id;
    json += "\":[";
    bool first = true;
    for (const auto& id : done_ids) {
        if (!first) json.push_back(',');
        first = false;
        json.push_back('"');
        json += id;
        json.push_back('"');
    }
    json += "]}}\n";

    std::string report{"\xEF\xBB\xBF"};
    report += CsvCell(Localized(c, "csv.status", "Status")) + "," +
        CsvCell(Localized(c, "csv.category", "Category")) + "," +
        CsvCell(Localized(c, "csv.name", "Name")) + "," +
        CsvCell(Localized(c, "csv.map_id", "Map ID")) + "," +
        CsvCell(Localized(c, "csv.ap_id", "APbetterMap ID")) + "," +
        CsvCell(Localized(c, "csv.policy", "Policy")) + "," +
        CsvCell(Localized(c, "csv.exported", "Exported")) + "\n";
    for (std::size_t i = 0; i < c.scan_candidates.size(); ++i) {
        const auto completion = c.scan_results[i];
        for (const auto& point : c.scan_candidates[i]->points) {
            if (!PolicyEnabled(c, point.policy)) continue;
            const bool exported = completion == Completion::Complete;
            report += CsvCell(CompletionText(c, completion));
            report.push_back(',');
            report += CsvCell(point.category);
            report.push_back(',');
            report += CsvCell(point.name);
            report.push_back(',');
            report += std::to_string(c.scan_candidates[i]->map_id);
            report.push_back(',');
            report += CsvCell(point.ap_id);
            report.push_back(',');
            report += CsvCell(PolicyText(c, point.policy));
            report.push_back(',');
            report += exported ? Localized(c, "csv.yes", "Yes") : Localized(c, "csv.no", "No");
            report.push_back('\n');
        }
    }
    if (c.include_chests.load(std::memory_order_relaxed)) {
        for (std::size_t i = 0; i < region->child_chests.size(); ++i) {
            if (i >= c.child_chest_matched.size()) continue;
            const auto& point = region->child_chests[i];
            const bool matched = c.child_chest_matched[i];
            const bool inferred = i < c.child_chest_inferred.size() && c.child_chest_inferred[i];
            const auto completion = matched && i < c.child_chest_results.size()
                ? c.child_chest_results[i] : Completion::Unknown;
            report += CsvCell(inferred ? Localized(c, "status.inferred", "Inferred complete (rewards claimed)")
                : (matched ? CompletionText(c, completion)
                    : c.text.Text("status.child_unloaded", "Unconfirmed (child not loaded)")));
            report.push_back(',');
            report += CsvCell(point.category);
            report.push_back(',');
            report += CsvCell(point.name);
            report.push_back(',');
            report += std::to_string(point.map_id);
            report.push_back(',');
            report += CsvCell(point.ap_id);
            report.push_back(',');
            report += Localized(c, "csv.child_chest", "Chest child");
            report.push_back(',');
            report += (matched && completion == Completion::Complete) || inferred
            ? Localized(c, "csv.yes", "Yes") : Localized(c, "csv.no", "No");
            report.push_back('\n');
        }
    }

    auto pending = std::make_shared<PendingExport>();
    pending->json = std::move(json);
    pending->report = std::move(report);
    pending->json_relative = "exports/APbetterMap-progress-" + suffix + ".json";
    pending->report_relative = "exports/APbetterMap-report-" + suffix + ".csv";
    pending->done_count = done_ids.size();
    c.pending_export = pending;
    c.export_pending.store(true, std::memory_order_release);
    c.command.store(Command::None, std::memory_order_release);

    auto model = BuildModel(c, Phase::Ready, Localized(c, "export.writing", "Writing export...") );
    Publish(c, std::move(model));

    CabbirdGenerationHandleV1 task{};
    const auto scheduled = c.scheduler->schedule(c.scheduler->user, 0, ExportTask, &c, &task);
    if (Succeeded(scheduled)) c.export_task = task;
    else {
        c.pending_export.reset();
        c.export_pending.store(false, std::memory_order_release);
        Publish(c, BuildModel(c, Phase::Ready, Localized(c, "export.schedule_failed", "Cannot start export task")));
    }
}


void CABBIRD_CALL DiagnosticsTask(void* raw, CabbirdGenerationHandleV1) noexcept {
    auto& c = *static_cast<Context*>(raw);
    std::lock_guard ui_lock(c.ap_ui_mutex);
    try {
        const auto base = c.state_directory.empty()
            ? c.plugin_directory : PathFromUtf8(c.state_directory);
        std::error_code error;
        const auto directory = base / "exports";
        std::filesystem::create_directories(directory, error);
        const auto path = directory / ("diagnostics-" + Timestamp() + ".txt");
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) {
            c.diagnostics_error = "write";
        } else {
    out << "Map Exploration Sync diagnostics\n";
    out << "version=" << kPluginVersion << "\n";
    out << "time=" << Timestamp() << "\n";
    out << "plugin_directory=" << c.plugin_directory << "\n";
    out << "plugin_root=" << c.plugin_root << "\n";
    out << "cabbird_version=" << c.cabbird_version << "\n";
    out << "state_directory=" << c.state_directory << "\n";
    out << "config_schema=" << kSettingsSchemaId << "\n";
    out << "ap_root=" << c.ap_location.root << "\n";
    out << "ap_user_json=" << c.ap_location.user_json << "\n";
    out << "ap_version=" << c.ap_location.version << "\n";
    out << "ap_source=" << c.ap_location.source << "\n";
    out << "index_source=" << c.index.SourceVersion() << "\n";
    out << "ap_token_present=" << (!c.ap_lan_token.empty() ? "true" : "false") << "\n";
    out << "ap_port=" << c.ap_lan_port << "\n";
    out << "ap_error=" << c.apbettermap_error << "\n";
    {
        std::lock_guard lock(c.ap_health_mutex);
        out << "ap_health_ok=" << (c.ap_health_ok ? "true" : "false") << "\n";
        out << "ap_health_code=" << c.ap_health_code << "\n";
        out << "ap_health=" << c.ap_health_text << "\n";
    }
    out << "filters_disabled=";
    bool first_filter = true;
    for (const auto& [category, enabled] : c.ap_filters) {
        if (enabled) continue;
        if (!first_filter) out << ',';
        first_filter = false;
        out << category;
    }
    out << "\n";
    out << "scan_region=" << c.scan_region_id << "\n";
    out << "scan_world_id=" << c.scan_world_id << "\n";
    out << "scan_local_map_id=" << c.scan_local_map_id << "\n";
    out << "scan_scene_warning=" << c.scan_scene_warning << "\n";
    out << "objects=" << c.scan_cursor << "/" << c.scan_candidates.size() << "\n";
    if (const auto model = c.model.load(std::memory_order_acquire)) {
        out << "points_total=" << model->points_total << "\n";
        out << "complete=" << model->complete << "\n";
        out << "incomplete=" << model->incomplete << "\n";
        out << "unknown=" << model->unknown << "\n";
        out << "unknown_no_record=" << model->unknown_no_record << "\n";
        out << "unknown_not_active=" << model->unknown_not_active << "\n";
        out << "unknown_no_map_row=" << model->unknown_no_map_row << "\n";
        out << "unknown_not_in_collection=" << model->unknown_not_in_collection << "\n";
        out << "unknown_unclassified=" << model->unknown_unclassified << "\n";
        out << "server_points=" << model->server_points_total << "\n";
        out << "server_points_unknown=" << model->server_points_unknown << "\n";
        out << "server_partial=" << (model->server_partial ? "true" : "false") << "\n";
        out << "message=" << model->message << "\n";
        out << "categories:\n";
        for (const auto& row : model->categories) {
            out << "  " << row.category << " total=" << row.total
                << " complete=" << row.complete << " incomplete=" << row.incomplete
                << " unknown=" << row.unknown << " unavailable=" << row.unavailable << "\n";
        }
        out << "details_total=" << model->detail_total
            << " synced=" << model->detail_synced
            << " pending=" << model->detail_pending
            << " rejected=" << model->detail_rejected
            << " failed=" << model->detail_failed
            << " no_token=" << model->detail_no_token << "\n";
    }
            out.flush();
            c.diagnostics_path = out.good() ? PathToUtf8(path) : std::string{};
            if (!out.good()) c.diagnostics_error = "write";
        }
    } catch (...) {
        c.diagnostics_error = "exception";
    }
    c.diagnostics_worker.store(false, std::memory_order_release);
    c.diagnostics_done.store(true, std::memory_order_release);
}

void BuildDiagnostics(Context& c) {
    if (c.scanning) return;
    if (c.diagnostics_worker.exchange(true, std::memory_order_acq_rel)) return;
    c.diagnostics_path.clear();
    c.diagnostics_error.clear();
    CabbirdGenerationHandleV1 task{};
    const auto status = c.scheduler->schedule(c.scheduler->user, 0,
        DiagnosticsTask, &c, &task);
    if (!Succeeded(status)) {
        c.diagnostics_worker.store(false, std::memory_order_release);
        Publish(c, BuildModel(c, Phase::Ready,
            Localized(c, "diagnostics.failed", "Diagnostics write failed")));
        return;
    }
    Publish(c, BuildModel(c, Phase::Ready,
        Localized(c, "diagnostics.writing", "Writing diagnostics...")));
}

bool DoneTextContains(std::string_view text, std::string_view region, std::string_view id) {
    if (text.empty() || region.empty() || id.empty()) return false;
    const auto done_at = text.find("\"done\"");
    if (done_at == std::string_view::npos) return false;
    const auto region_at = text.find("\"" + std::string(region) + "\"", done_at);
    if (region_at == std::string_view::npos) return false;
    const auto open = text.find('[', region_at);
    if (open == std::string_view::npos) return false;
    const auto close = text.find(']', open);
    if (close == std::string_view::npos) return false;
    return text.substr(open, close - open).find(
        "\"" + std::string(id) + "\"") != std::string_view::npos;
}

void QueueDone(Context& c, const std::string& region, const std::string& id) {
    if (c.ap_lan_token.empty() || c.ap_lan_port <= 0 ||
        c.sync_failed.load(std::memory_order_acquire) || id.empty()) return;
    {
        std::lock_guard lock(c.done_mutex);
        if (!c.sent_done.insert(id).second) return;
        c.rejected_done.erase(id);
        c.failed_done.erase(id);
        c.done_queue.emplace_back(region, id);
    }
    c.sync_ui_dirty.store(true, std::memory_order_release);
    if (c.sync_worker.exchange(true, std::memory_order_acq_rel)) return;
    CabbirdGenerationHandleV1 task{};
    const auto status = c.scheduler->schedule(c.scheduler->user, 0, [](void* raw,
        CabbirdGenerationHandleV1) noexcept {
        auto& context = *static_cast<Context*>(raw);
        std::size_t sent{}, failed{};
        context.sync_rejected.store(0, std::memory_order_release);
        std::string last_error;
        std::string done_text;
        if (!context.apbettermap_path.empty())
            static_cast<void>(ReadTextIfStable(PathFromUtf8(context.apbettermap_path), done_text));
        for (;;) {
            std::pair<std::string, std::string> action;
            {
                std::lock_guard lock(context.done_mutex);
                if (context.done_queue.empty()) break;
                action = std::move(context.done_queue.front());
                context.done_queue.pop_front();
            }
            if (DoneTextContains(done_text, action.first, action.second)) continue;
            int http_status{};
            std::string error;
            if (apbridge::PostDone(context.ap_lan_token, context.ap_lan_port,
                    action.first, action.second, http_status, error)) {
                ++sent;
                std::lock_guard lock(context.done_mutex);
                context.synced_done.insert(action.second);
                context.rejected_done.erase(action.second);
                context.failed_done.erase(action.second);
            } else {
                ++failed;
                last_error = error;
                if (http_status == 404) {
                    context.sync_rejected.fetch_add(1, std::memory_order_release);
                    std::lock_guard lock(context.done_mutex);
                    context.rejected_done.insert(action.second);
                    context.failed_done.erase(action.second);
                    context.sent_done.erase(action.second);
                    continue;
                }
                if (http_status == 0 || http_status == 403) {
                    context.sync_failed.store(true, std::memory_order_release);
                    std::lock_guard lock(context.done_mutex);
                    context.done_queue.clear();
                    break;
                }
                std::lock_guard lock(context.done_mutex);
                context.sent_done.erase(action.second);
                context.synced_done.erase(action.second);
                context.rejected_done.erase(action.second);
                context.failed_done.insert(action.second);
            }
            Sleep(10);
        }
        if (context.core && context.core->log && (sent || failed)) {
            const std::string detail = "APbetterMap bridge live sync: sent=" +
                std::to_string(sent) + " failed=" + std::to_string(failed) +
                (last_error.empty() ? "" : " last=" + last_error);
            context.core->log(context.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
        }
        context.sync_ui_dirty.store(true, std::memory_order_release);
        context.sync_worker.store(false, std::memory_order_release);
    }, &c, &task);
    if (!Succeeded(status)) {
        c.sync_worker.store(false, std::memory_order_release);
        if (c.core && c.core->log)
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                StringView("APbetterMap bridge: live sync scheduling failed"));
    }
}

void QueueAllDone(Context& c) {
    if (c.ap_reload_worker.load(std::memory_order_acquire)) return;
    if (c.ap_lan_token.empty() || c.ap_lan_port <= 0) return;
    const Region* region = CurrentRegion(c);
    if (!region) return;
    for (std::size_t i = 0; i < c.scan_candidates.size() && i < c.scan_results.size(); ++i) {
        if (c.scan_results[i] != Completion::Complete) continue;
        for (const auto& point : c.scan_candidates[i]->points) {
            if (!PolicyEnabled(c, point.policy)) continue;
            if (ApbetterMapSaysDone(c, point.ap_id)) continue;
            QueueDone(c, c.scan_region_id, point.ap_id);
        }
    }
    for (std::size_t i = 0; i < region->child_chests.size(); ++i) {
        const bool confirmed = i < c.child_chest_matched.size() && c.child_chest_matched[i] &&
            i < c.child_chest_results.size() &&
            c.child_chest_results[i] == Completion::Complete;
        const bool inferred = i < c.child_chest_inferred.size() && c.child_chest_inferred[i];
        if (!confirmed && !inferred) continue;
        if (ApbetterMapSaysDone(c, region->child_chests[i].ap_id)) continue;
        QueueDone(c, c.scan_region_id, region->child_chests[i].ap_id);
    }
}

void SetApHealth(Context& c, bool ok, int code, std::string text) {
    std::lock_guard lock(c.ap_health_mutex);
    c.ap_health_ok = ok;
    c.ap_health_code = code;
    c.ap_health_text = std::move(text);
}

void QueueApHealthCheck(Context& c) {
    if (c.ap_lan_token.empty() || c.ap_lan_port <= 0) {
        SetApHealth(c, false, 0, "APbetterMap token not found");
        return;
    }
    if (c.ap_health_worker.exchange(true, std::memory_order_acq_rel)) return;
    CabbirdGenerationHandleV1 task{};
    const auto status = c.scheduler->schedule(c.scheduler->user, 0, [](void* raw,
        CabbirdGenerationHandleV1) noexcept {
        auto& context = *static_cast<Context*>(raw);
        int http_status{};
        std::string body;
        std::string error;
        const bool ok = apbridge::GetState(context.ap_lan_token, context.ap_lan_port,
                                           http_status, body, error);
        std::string text;
        if (ok) {
            text = "API OK";
            const auto region = JsonStringField(body, "region");
            if (!region.empty()) text += " · region=" + region;
        } else {
            text = "Connection failed: " + error;
        }
        SetApHealth(context, ok, http_status, std::move(text));
        context.ap_health_worker.store(false, std::memory_order_release);
    }, &c, &task);
    if (!Succeeded(status)) {
        c.ap_health_worker.store(false, std::memory_order_release);
        SetApHealth(c, false, 0, "Cannot start connection check task");
    }
}

void CABBIRD_CALL ApReloadTask(void* raw, CabbirdGenerationHandleV1) noexcept {
    auto& c = *static_cast<Context*>(raw);
    try {
        const auto pending = c.pending_ap_config.load(std::memory_order_acquire);
        const std::string path = pending ? pending->path : std::string{};
        const int port = pending ? pending->port : 0;
        static_cast<void>(SaveSettingsDocument(c, path, port));
        c.configured_ap_path = path;
        c.configured_ap_port = port;
        LoadApbetterMapProgress(c);
        {
            std::lock_guard lock(c.ap_health_mutex);
            c.ap_health_text.clear();
            c.ap_health_ok = false;
            c.ap_health_code = 0;
        }
    } catch (...) {
    }
    c.ap_health_requested.store(true, std::memory_order_release);
    c.ap_reload_worker.store(false, std::memory_order_release);
    c.ap_reload_done.store(true, std::memory_order_release);
}

void CABBIRD_CALL Update(void* raw, double) noexcept {
    auto* context = static_cast<Context*>(raw);
    if (!context) return;
    try {
        auto& c = *context;
        if (!c.active.load(std::memory_order_acquire)) return;

        if (c.reset_requested.exchange(false, std::memory_order_acq_rel)) {
            c.scanning = false;
            c.scan_region_id.clear();
            c.scan_world_id = 0;
            c.scan_candidates.clear();
            c.scan_policy_mask = 0;
            c.scan_results.clear();
            c.child_chest_results.clear();
            c.child_chest_matched.clear();
            c.child_chest_inferred.clear();
            c.child_chest_error.clear();
            c.chest_probe = ChestProbe{};
            c.playable_probe = PlayableProbe{};
            c.playable_reward_cache.clear();
            c.scan_cursor = 0;
            c.probe = WorldProbe{};
            c.detail_filter.store(std::make_shared<const DetailFilter>(), std::memory_order_release);
            c.detail_reset_requested.store(true, std::memory_order_release);
            Publish(c, BuildModel(c, Phase::Idle, Localized(c, "scan.region_switched", "Region changed; scan again")));
        }
        if (c.policy_dirty.exchange(false, std::memory_order_acq_rel) && !c.scanning) {
            const auto previous = c.model.load(std::memory_order_acquire);
            if (previous && previous->phase == Phase::Ready) {
                if (const Region* region = CurrentRegion(c))
                    ApplyParentChestInference(c, *region);
                auto model = BuildModel(c, Phase::Ready, Localized(c, "export.options_updated", "Export options updated"));
                if (c.scan_policy_mask != PolicyMask(c))
                    model->message = Localized(c, "export.scope_changed", "Scan scope changed; scan again for new categories");
                else if (model->exportable == 0)
                    model->message = Localized(c, "export.none", "No confirmed points for the current export options");
                Publish(c, std::move(model));
            }
        }

        const bool detail_dirty = c.detail_filter_dirty.exchange(false);
        const bool sync_dirty = c.sync_ui_dirty.exchange(false);
        if (!c.scanning && (detail_dirty || sync_dirty)) Republish(c);

        switch (c.command.exchange(Command::None, std::memory_order_acq_rel)) {
            case Command::Scan: BeginScan(c); break;
            case Command::Export: BuildExport(c); break;
            case Command::Diagnostics: BuildDiagnostics(c); break;
            default: break;
        }

        if (c.ap_reload_requested.load(std::memory_order_acquire) && !c.scanning &&
            !c.sync_worker.load(std::memory_order_acquire) &&
            !c.ap_health_worker.load(std::memory_order_acquire) &&
            !c.ap_reload_worker.load(std::memory_order_acquire)) {
            c.ap_reload_requested.store(false, std::memory_order_release);
            c.ap_reload_worker.store(true, std::memory_order_release);
            CabbirdGenerationHandleV1 task{};
            const auto status = c.scheduler->schedule(c.scheduler->user, 0,
                ApReloadTask, &c, &task);
            if (!Succeeded(status)) {
                c.ap_reload_worker.store(false, std::memory_order_release);
                c.ap_reload_done.store(true, std::memory_order_release);
            }
        }
        if (c.ap_reload_done.exchange(false, std::memory_order_acq_rel)) {
            Publish(c, BuildModel(c, Phase::Ready,
                c.ap_location.user_json.empty()
                    ? Localized(c, "ap.path_missing", "APbetterMap path not found; set it manually")
                    : Localized(c, "ap.path_updated", "APbetterMap path updated")));
        }
        if (c.diagnostics_done.exchange(false, std::memory_order_acq_rel)) {
            auto model = std::make_shared<Model>();
            if (const auto previous = c.model.load(std::memory_order_acquire)) *model = *previous;
            model->diagnostics_path = c.diagnostics_path;
            model->message = c.diagnostics_error.empty()
                ? Localized(c, "diagnostics.done", "Diagnostics written")
                : Localized(c, "diagnostics.failed", "Diagnostics write failed");
            Publish(c, std::move(model));
        }
        if (c.ap_health_requested.exchange(false, std::memory_order_acq_rel))
            QueueApHealthCheck(c);
        if (c.ap_lan_token.empty()) {
            // UI reports the missing token.
        } else if (!c.ap_health_worker.load(std::memory_order_acquire) &&
                   c.ap_health_text.empty()) {
            QueueApHealthCheck(c);
        }
        {
            const auto now = std::chrono::steady_clock::now();
            if (!c.ap_lan_token.empty() && now >= c.next_health_check) {
                c.next_health_check = now + std::chrono::seconds(60);
                c.ap_health_requested.store(true, std::memory_order_release);
            }
        }
        if (!c.sync_worker.load(std::memory_order_acquire) &&
            !c.ap_health_worker.load(std::memory_order_acquire) &&
            c.sync_retry.exchange(false, std::memory_order_acq_rel)) {
            c.sync_failed.store(false, std::memory_order_release);
            {
                std::lock_guard lock(c.done_mutex);
                c.sent_done.clear();
                c.synced_done.clear();
                c.rejected_done.clear();
                c.failed_done.clear();
            }
            c.ap_health_requested.store(true, std::memory_order_release);
            QueueAllDone(c);
        }
        if (c.scanning) {
            const auto status = c.il2cpp->with_runtime(c.il2cpp->user, GameCallback, &c);
            if (!Succeeded(status)) {
                Publish(c, BuildModel(c, Phase::Failed,
                    Localized(c, "error.il2cpp", "IL2CPP call failed; enter the open-world map and scan again")));
                c.scanning = false;
            }
        } else if (!c.scan_results.empty() ||
                   (c.include_chests.load(std::memory_order_relaxed) &&
                    !c.child_chest_results.empty())) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= c.next_child_scan) {
                c.next_child_scan = now + std::chrono::seconds(2);
                static_cast<void>(c.il2cpp->with_runtime(
                    c.il2cpp->user, NearbyChestCallback, &c));
            }
        }
    } catch (...) {
        Publish(*context, BuildModel(*context, Phase::Failed,
            Localized(*context, "error.internal", "Plugin internal error")));
    }
}

bool HasUi(const CabbirdUiServiceV1* ui) {
    return ui && ui->struct_size >= offsetof(CabbirdUiServiceV1, button_enabled) +
        sizeof(ui->button_enabled) && ui->text && ui->checkbox && ui->button_enabled &&
        ui->begin_table && ui->table_next_row && ui->table_next_column && ui->end_table;
}

void Text(const CabbirdUiServiceV1* ui, std::string_view value) {
    ui->text(ui->user, StringView(value));
}

void WrappedText(const CabbirdUiServiceV1* ui, std::string_view value) {
    if (ui->struct_size >= offsetof(CabbirdUiServiceV1, text_wrapped) +
            sizeof(ui->text_wrapped) && ui->text_wrapped) {
        ui->text_wrapped(ui->user, StringView(value));
    } else {
        Text(ui, value);
    }
}

void DrawCategoryTable(Context& c, const CabbirdUiServiceV1* ui, const Model& model) {
    if (model.categories.empty()) return;
    Text(ui, Localized(c, "table.title", "Permanent categories"));
    if (!ui->begin_table(ui->user, StringView("apmap-categories"), 6,
                         CABBIRD_UI_TABLE_V1_SIZING_STRETCH_PROP, 0, 0)) return;
    const auto cell = [&](std::string_view value) {
        ui->table_next_column(ui->user);
        Text(ui, value);
    };
    ui->table_next_row(ui->user);
    cell(Localized(c, "table.category", "Category"));
    cell(Localized(c, "table.total", "Total"));
    cell(Localized(c, "table.complete", "Complete"));
    cell(Localized(c, "table.incomplete", "Incomplete"));
    cell(Localized(c, "table.no_record", "No record"));
    cell(Localized(c, "table.failed", "Failed"));
    for (const auto& row : model.categories) {
        ui->table_next_row(ui->user);
        cell(row.category);
        cell(std::to_string(row.total));
        cell(std::to_string(row.complete));
        cell(std::to_string(row.incomplete));
        cell(std::to_string(row.unknown));
        cell(std::to_string(row.unavailable));
    }
    ui->end_table(ui->user);
}

void DrawDetailsSection(Context& c, const CabbirdUiServiceV1* ui, const Model& model,
                         bool scanning) {
    Text(ui, Localized(c, "details.title", "Point details"));
    if (model.phase != Phase::Ready || model.objects_total == 0) {
        WrappedText(ui, Localized(c, "details.scan_first",
            "Scan the current map to see point details"));
        return;
    }

    const bool has_input_text = ui->struct_size >= offsetof(CabbirdUiServiceV1, input_text) +
        sizeof(ui->input_text) && ui->input_text;
    const bool has_selected = ui->struct_size >= offsetof(CabbirdUiServiceV1, button_selected) +
        sizeof(ui->button_selected) && ui->button_selected;
    auto filter_ptr = c.detail_filter.load(std::memory_order_acquire);
    if (!filter_ptr) filter_ptr = std::make_shared<const DetailFilter>();
    DetailFilter filter = *filter_ptr;
    const auto apply = [&](DetailFilter next) {
        c.detail_filter.store(std::make_shared<const DetailFilter>(std::move(next)),
            std::memory_order_release);
        c.detail_filter_dirty.store(true, std::memory_order_release);
    };
    const auto select_button = [&](std::string_view label, bool selected) {
        return has_selected
            ? ui->button_selected(ui->user, StringView(label), 0, 0, selected, !scanning) != 0
            : ui->button_enabled(ui->user, StringView(label), 0, 0, !scanning) != 0;
    };
    const auto status_button = [&](DetailStatusFilter status, std::string_view key,
                                   std::string_view fallback) {
        const auto label = Localized(c, key, fallback);
        if (select_button(label, filter.status == status)) {
            auto next = filter;
            next.status = status;
            next.page = 0;
            apply(std::move(next));
        }
        if (ui->same_line) ui->same_line(ui->user, 0, 6);
    };
    status_button(DetailStatusFilter::All, "details.filter.all", "All");
    status_button(DetailStatusFilter::Complete, "details.filter.complete", "Complete");
    status_button(DetailStatusFilter::Incomplete, "details.filter.incomplete", "Incomplete");
    status_button(DetailStatusFilter::Unknown, "details.filter.unknown", "No record");
    status_button(DetailStatusFilter::Failed, "details.filter.failed", "Failed");

    const auto category_count = model.categories.size();
    long current_category = -1;
    if (!filter.category.empty()) {
        for (std::size_t i = 0; i < model.categories.size(); ++i) {
            if (model.categories[i].category == filter.category) {
                current_category = static_cast<long>(i);
                break;
            }
        }
    }
    if (current_category < 0) filter.category.clear();
    const auto category_label = current_category >= 0
        ? model.categories[static_cast<std::size_t>(current_category)].category
        : Localized(c, "details.category.all", "All categories");
    if (ui->button_enabled(ui->user,
            StringView(Localized(c, "details.category_prev", "Prev category")), 0, 0,
            !scanning && category_count > 0)) {
        auto next = filter;
        if (current_category < 0) current_category = static_cast<long>(category_count);
        current_category = current_category <= 0 ? static_cast<long>(category_count) - 1
                                                 : current_category - 1;
        next.category = model.categories[static_cast<std::size_t>(current_category)].category;
        next.page = 0;
        apply(std::move(next));
    }
    if (ui->same_line) ui->same_line(ui->user, 0, 6);
    if (ui->button_enabled(ui->user,
            StringView(Localized(c, "details.category_next", "Next category")), 0, 0,
            !scanning && category_count > 0)) {
        auto next = filter;
        if (current_category + 1 >= static_cast<long>(category_count)) next.category.clear();
        else next.category = model.categories[static_cast<std::size_t>(current_category + 1)].category;
        next.page = 0;
        apply(std::move(next));
    }
    if (ui->same_line) ui->same_line(ui->user, 0, 6);
    Text(ui, LocalizedFormat(c, "details.category.current", "Category: {0}",
        {category_label}));

    if (has_input_text) {
        if (ui->input_text(ui->user,
                StringView(Localized(c, "details.search", "Search name or APbetterMap ID")),
                c.detail_search_buffer.data(), c.detail_search_buffer.size(), 0)) {
            auto next = filter;
            next.search = c.detail_search_buffer.data();
            next.page = 0;
            apply(std::move(next));
        }
    }

    WrappedText(ui, LocalizedFormat(c, "details.summary",
        "{0} matching \u00B7 page {1}/{2}",
        {std::to_string(model.detail_total), std::to_string(model.detail_page + 1),
         std::to_string(model.detail_pages)}));
    WrappedText(ui, LocalizedFormat(c, "details.sync_summary",
        "Synced {0} \u00B7 pending {1} \u00B7 rejected {2} \u00B7 failed {3} \u00B7 no token {4}",
        {std::to_string(model.detail_synced), std::to_string(model.detail_pending),
         std::to_string(model.detail_rejected), std::to_string(model.detail_failed),
         std::to_string(model.detail_no_token)}));
    if (ui->button_enabled(ui->user,
            StringView(Localized(c, "details.page_prev", "Prev page")), 0, 0,
            !scanning && model.detail_page > 0 && model.detail_pages > 1)) {
        auto next = filter;
        next.page = model.detail_page > 0 ? model.detail_page - 1 : 0;
        apply(std::move(next));
    }
    if (ui->same_line) ui->same_line(ui->user, 0, 6);
    if (ui->button_enabled(ui->user,
            StringView(Localized(c, "details.page_next", "Next page")), 0, 0,
            !scanning && model.detail_page + 1 < model.detail_pages)) {
        auto next = filter;
        next.page = model.detail_page + 1;
        apply(std::move(next));
    }
    if (model.detail_total == 0) {
        WrappedText(ui, Localized(c, "details.empty", "No points match the current filter"));
        return;
    }

    const bool has_child = ui->struct_size >= offsetof(CabbirdUiServiceV1, begin_child) +
        sizeof(ui->begin_child) && ui->begin_child && ui->end_child;
    if (has_child) ui->begin_child(ui->user, StringView("apmap-details-scroll"), 0, 280, 0);
    if (ui->begin_table(ui->user, StringView("apmap-details"), 7,
                         CABBIRD_UI_TABLE_V1_SIZING_STRETCH_PROP, 0, 0)) {
        const auto cell = [&](std::string_view value) {
            ui->table_next_column(ui->user);
            Text(ui, value);
        };
        ui->table_next_row(ui->user);
        cell(Localized(c, "details.col.category", "Category"));
        cell(Localized(c, "details.col.name", "Name"));
        cell(Localized(c, "details.col.map_id", "Map ID"));
        cell(Localized(c, "details.col.ap_id", "APbetterMap ID"));
        cell(Localized(c, "details.col.status", "Status"));
        cell(Localized(c, "details.col.sync", "Sync"));
        cell(Localized(c, "details.col.source", "Source"));
        for (const auto& row : model.details) {
            ui->table_next_row(ui->user);
            cell(row.category);
            cell(row.name);
            cell(row.map_id);
            cell(row.ap_id);
            cell(row.status);
            cell(row.sync);
            cell(row.source);
        }
        ui->end_table(ui->user);
    }
    if (has_child) ui->end_child(ui->user);
}

void CABBIRD_CALL Draw(void* raw, const CabbirdUiServiceV1* ui) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        if (!c.window.id || !ui) return;
        CabbirdWindowStateV1 state{sizeof(state)};
        if (!Succeeded(c.windows->state(c.windows->user, c.window, &state)) || !state.open) return;
        int visible{};
        if (!Succeeded(c.windows->begin(c.windows->user, c.window, 0, &visible))) return;
        struct End {
            Context& c;
            ~End() { c.windows->end(c.windows->user, c.window); }
        } end{c};
        if (!visible) return;

        if (c.detail_reset_requested.exchange(false, std::memory_order_acq_rel))
            c.detail_search_buffer.fill('\0');
        const auto model = c.model.load(std::memory_order_acquire);
        const auto scanning = model && model->phase == Phase::Scanning;

        if (!c.load_error.empty()) {
            WrappedText(ui, LocalizedFormat(c, "error.index", "Index load failed: {0}",
                {c.load_error}));
            return;
        }

        Text(ui, Localized(c, "region.title", "Region"));
        const auto region_button = [&](std::string_view label, int choice) {
            if (ui->button_enabled(ui->user, StringView(label), 0, 0, !scanning)) {
                c.region_choice.store(choice, std::memory_order_release);
                c.reset_requested.store(true, std::memory_order_release);
            }
        };
        region_button(Localized(c, "region.auto", "Auto"), 0);
        region_button(Localized(c, "region.xysg", "New Sprout Valley"), 1);
        region_button(Localized(c, "region.fls", "Frisia"), 2);
        region_button(Localized(c, "region.xll", "Xialulu Village"), 3);
        const int choice = c.region_choice.load(std::memory_order_acquire);
        const auto current = choice == 0
            ? Localized(c, "region.auto", "Auto")
            : RegionLabel(c, ChoiceRegion(choice));
        Text(ui, LocalizedFormat(c, "region.current", "Current: {0}", {current}));

        int safe = c.include_safe.load(std::memory_order_acquire) ? 1 : 0;
        int chests = c.include_chests.load(std::memory_order_acquire) ? 1 : 0;
        const auto option = [&](std::string_view key, std::string_view fallback,
                                std::string_view id, int* value) {
            return ui->checkbox(ui->user,
                StringView(c.text.Label(key, fallback, id)), value);
        };
        if (option("option.permanent", "Permanent collection and gameplay states",
                   "option.permanent", &safe)) {
            c.include_safe.store(safe != 0, std::memory_order_release);
            c.policy_dirty.store(true, std::memory_order_release);
        }
        if (option("option.chests", "Chests and child chests", "option.chests", &chests)) {
            c.include_chests.store(chests != 0, std::memory_order_release);
            c.policy_dirty.store(true, std::memory_order_release);
        }
        if (chests) {
            int infer = c.infer_parent_chests.load(std::memory_order_acquire) ? 1 : 0;
            if (option("option.infer_children",
                       "Infer child chests when the parent gameplay rewards are claimed",
                       "option.infer_children", &infer)) {
                c.infer_parent_chests.store(infer != 0, std::memory_order_release);
                c.policy_dirty.store(true, std::memory_order_release);
            }
        }

        if (ui->button_enabled(ui->user,
                StringView(c.text.Label("action.scan", "Scan current map", "action.scan")),
                0, 0, !scanning)) {
            c.command.store(Command::Scan, std::memory_order_release);
        }
        const bool can_export = !scanning && model && model->phase == Phase::Ready &&
            !model->server_partial && !c.export_pending.load(std::memory_order_acquire);
        if (ui->button_enabled(ui->user,
                StringView(c.text.Label("action.export", "Export JSON and report", "action.export")),
                0, 0, can_export)) {
            c.command.store(Command::Export, std::memory_order_release);
        }

        if (model) {
            if (!model->message.empty()) WrappedText(ui, model->message);
            if (!model->scene_warning.empty()) {
                WrappedText(ui, LocalizedFormat(c, "warning.scene",
                    "Scene data may be incomplete: {0}", {model->scene_warning}));
            }
            if (model->server_partial) {
                WrappedText(ui, LocalizedFormat(c, "warning.partial",
                    "ServerMap data is incomplete ({0}/{1} records), export is disabled; return to the open world and scan again",
                    {std::to_string(model->server_points_unknown),
                     std::to_string(model->server_points_total)}));
            }
            if (model->objects_total) {
                WrappedText(ui, LocalizedFormat(c, "stats.progress",
                    "Scan {0}/{1} · points {2} · complete {3} · incomplete {4} · no record {5} · failed {6}",
                    {std::to_string(model->objects_scanned), std::to_string(model->objects_total),
                     std::to_string(model->points_total), std::to_string(model->complete),
                     std::to_string(model->incomplete), std::to_string(model->unknown),
                     std::to_string(model->unavailable)}));
                if (model->unknown_no_record || model->unknown_not_active ||
                    model->unknown_no_map_row || model->unknown_not_in_collection ||
                    model->unknown_unclassified) {
                    WrappedText(ui, LocalizedFormat(c, "stats.unknown_breakdown",
                        "Server no-record reasons: server record {0} · inactive {1} · no map row {2} · not in collection {3} · unclassified {4}",
                        {std::to_string(model->unknown_no_record),
                         std::to_string(model->unknown_not_active),
                         std::to_string(model->unknown_no_map_row),
                         std::to_string(model->unknown_not_in_collection),
                         std::to_string(model->unknown_unclassified)}));
                }
                if (model->child_chests_total &&
                    c.include_chests.load(std::memory_order_relaxed)) {
                    const auto unmatched = model->child_chests_total >
                        model->child_chests_matched + model->child_chests_inferred
                        ? model->child_chests_total - model->child_chests_matched -
                            model->child_chests_inferred : 0;
                    Text(ui, LocalizedFormat(c, "stats.child_chests",
                        "Child chests {0}: confirmed {1} · inferred {2} · unconfirmed {3}",
                        {std::to_string(model->child_chests_total),
                         std::to_string(model->child_chests_matched),
                         std::to_string(model->child_chests_inferred),
                         std::to_string(unmatched)}));
                }
                const auto exportable = std::to_string(model->exportable);
                Text(ui, LocalizedFormat(c, "stats.exportable",
                    "{0} confirmed points will be written", {exportable}));
                if (model->phase == Phase::Ready && model->complete && !model->exportable) {
                    Text(ui, Localized(c, "stats.none_exportable",
                        "No confirmed points to write; enable chests or scan again"));
                }
                if (!model->ap_error.empty()) {
                    WrappedText(ui, LocalizedFormat(c, "ap.error", "APbetterMap: {0}",
                        {model->ap_error}));
                }
            }
            DrawCategoryTable(c, ui, *model);
            DrawDetailsSection(c, ui, *model, scanning);
            if (!model->export_path.empty()) {
                WrappedText(ui, LocalizedFormat(c, "export.json_path", "Progress JSON: {0}",
                    {model->export_path}));
                if (!model->report_path.empty()) {
                    WrappedText(ui, LocalizedFormat(c, "export.report_path", "Status report CSV: {0}",
                        {model->report_path}));
                }
            }
        }

        Text(ui, Localized(c, "ap.title", "APbetterMap"));
        if (!model || model->ap_root.empty()) {
            WrappedText(ui, Localized(c, "ap.not_found",
                "APbetterMap not found; set its directory below"));
        } else {
            WrappedText(ui, LocalizedFormat(c, "ap.path", "Path: {0}", {model->ap_root}));
            if (!model->ap_version.empty()) {
                Text(ui, LocalizedFormat(c, "ap.version", "Version {0}", {model->ap_version}));
            }
        }
        const bool has_input_text = ui->struct_size >= offsetof(CabbirdUiServiceV1, input_text) +
            sizeof(ui->input_text) && ui->input_text;
        const bool has_input_uint = ui->struct_size >= offsetof(CabbirdUiServiceV1, input_uint32) +
            sizeof(ui->input_uint32) && ui->input_uint32;
        if (has_input_text) {
            ui->input_text(ui->user,
                StringView(Localized(c, "ap.input_path", "APbetterMap directory or data/user.json")),
                c.ap_path_buffer.data(), c.ap_path_buffer.size(), 0);
        }
        std::uint32_t port_input = c.ap_port_input;
        if (has_input_uint) {
            if (ui->input_uint32(ui->user,
                    StringView(Localized(c, "ap.input_port", "Port (0 = automatic)")),
                    &port_input, 0, 0)) {
                c.ap_port_input = port_input;
            }
        }
        const bool can_reload = !scanning &&
            !c.sync_worker.load(std::memory_order_acquire) &&
            !c.ap_health_worker.load(std::memory_order_acquire);
        if (ui->button_enabled(ui->user,
                StringView(c.text.Label("action.apply_path", "Apply path and reconnect",
                    "action.apply_path")), 0, 0, can_reload)) {
            c.pending_ap_config.store(std::make_shared<const PendingApConfig>(
                PendingApConfig{c.ap_path_buffer.data(), static_cast<int>(port_input)}),
                std::memory_order_release);
            c.ap_reload_requested.store(true, std::memory_order_release);
        }
        if (ui->same_line) ui->same_line(ui->user, 0, 8);
        if (ui->button_enabled(ui->user,
                StringView(c.text.Label("action.auto_detect", "Auto-detect APbetterMap",
                    "action.auto_detect")), 0, 0, can_reload)) {
            c.pending_ap_config.store(std::make_shared<const PendingApConfig>(
                PendingApConfig{}), std::memory_order_release);
            c.ap_reload_requested.store(true, std::memory_order_release);
        }
        if (ui->same_line) ui->same_line(ui->user, 0, 8);
        if (ui->button_enabled(ui->user,
                StringView(c.text.Label("action.recheck", "Recheck connection", "action.recheck")),
                0, 0, !c.ap_health_worker.load(std::memory_order_acquire))) {
            c.ap_health_requested.store(true, std::memory_order_release);
        }

        if (model && !model->ap_health_ok && !model->ap_health.empty()) {
            WrappedText(ui, LocalizedFormat(c, "ap.health_error", "Connection failed: {0}",
                {model->ap_health}));
        }
        if (!model || !model->ap_token_present) {
            WrappedText(ui, Localized(c, "sync.no_token",
                "Sync token missing; enable phone sync in APbetterMap"));
        } else if (c.sync_failed.load(std::memory_order_acquire)) {
            WrappedText(ui, Localized(c, "sync.failed",
                "Sync failed; check APbetterMap, phone sync, port and layers"));
            if (ui->button_enabled(ui->user,
                    StringView(c.text.Label("action.retry_sync", "Retry sync", "action.retry_sync")),
                    0, 0, true)) {
                c.sync_retry.store(true, std::memory_order_release);
            }
        } else if (c.sync_rejected.load(std::memory_order_acquire) > 0) {
            WrappedText(ui, LocalizedFormat(c, "sync.rejected",
                "{0} points were rejected by APbetterMap; enable the corresponding layers and scan again",
                {std::to_string(c.sync_rejected.load(std::memory_order_acquire))}));
        }
        if (model && !model->ap_filters_disabled.empty()) {
            WrappedText(ui, LocalizedFormat(c, "sync.layers",
                "APbetterMap layers disabled: {0}", {model->ap_filters_disabled}));
        }
        if (model) {
            WrappedText(ui, LocalizedFormat(c, "about.version",
                "Plugin {0} · Cabbird {1} · Index {2}",
                {model->plugin_version,
                 model->cabbird_version.empty() ? std::string("-") : model->cabbird_version,
                 model->index_source.empty() ? std::string("-") : model->index_source}));
        }
        if (ui->button_enabled(ui->user,
                StringView(c.text.Label("action.diagnostics", "Export diagnostics",
                    "action.diagnostics")), 0, 0, !scanning)) {
            c.command.store(Command::Diagnostics, std::memory_order_release);
        }
        if (model && !model->diagnostics_path.empty()) {
            WrappedText(ui, LocalizedFormat(c, "diagnostics.path", "Diagnostics file: {0}",
                {model->diagnostics_path}));
        }
    } catch (...) {
    }
}

void SetApPathBuffer(Context& c, std::string_view value) {
    const auto length = std::min(value.size(), c.ap_path_buffer.size() - 1);
    std::memcpy(c.ap_path_buffer.data(), value.data(), length);
    c.ap_path_buffer[length] = '\0';
}

std::string JsonStringField(std::string_view text, std::string_view key) {
    const auto at = text.find("\"" + std::string(key) + "\"");
    if (at == std::string_view::npos) return {};
    auto pos = text.find(':', at + key.size() + 2);
    if (pos == std::string_view::npos) return {};
    pos = text.find('"', pos);
    if (pos == std::string_view::npos) return {};
    const auto end = text.find('"', pos + 1);
    if (end == std::string_view::npos) return {};
    return std::string(text.substr(pos + 1, end - pos - 1));
}

int JsonIntField(std::string_view text, std::string_view key, int fallback) {
    const auto at = text.find("\"" + std::string(key) + "\"");
    if (at == std::string_view::npos) return fallback;
    auto pos = text.find(':', at + key.size() + 2);
    if (pos == std::string_view::npos) return fallback;
    ++pos;
    while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t')) ++pos;
    int value{};
    bool any{};
    while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
        any = true;
        value = value * 10 + (text[pos] - '0');
        ++pos;
    }
    return any && value > 0 ? value : fallback;
}

bool ReadTextIfStable(const std::filesystem::path& path, std::string& text) {
    std::error_code error;
    const auto before = std::filesystem::file_size(path, error);
    if (error) return false;
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    text.assign((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (!input.good() && !input.eof()) return false;
    const auto after = std::filesystem::file_size(path, error);
    if (error) return false;
    return before == after && text.size() == static_cast<std::size_t>(before);
}

bool ReadSettingsDocument(Context& c, std::string& document) {
    document.clear();
    if (!c.config || !c.config->read) return false;
    uint32_t version{};
    std::size_t size{};
    auto status = c.config->read(c.config->user, StringView(kSettingsSchemaId), &version, {}, &size);
    if (status.code == CABBIRD_STATUS_V1_NOT_FOUND) return false;
    if (!Succeeded(status) && status.code != CABBIRD_STATUS_V1_BUFFER_TOO_SMALL) return false;
    if (size == 0 || size > 64u * 1024u) return false;
    document.resize(size);
    std::size_t required = size;
    status = c.config->read(c.config->user, StringView(kSettingsSchemaId), &version,
        {reinterpret_cast<std::uint8_t*>(document.data()), document.size()}, &required);
    if (!Succeeded(status) || required == 0 || required > document.size()) {
        document.clear();
        return false;
    }
    document.resize(required);
    if (!document.empty() && document.back() == '\0') document.pop_back();
    return true;
}

bool SaveSettingsDocument(Context& c, std::string_view path, int port) {
    if (!c.config || !c.config->write_atomic) return false;
    std::string document = "{\"apbettermap_path\":\"";
    document += JsonEscapePath(path);
    document += "\",\"port\":";
    document += std::to_string(port > 0 && port <= 65535 ? port : 0);
    document += "}";
    return Succeeded(c.config->write_atomic(c.config->user, StringView(kSettingsSchemaId), 1,
        {reinterpret_cast<const std::uint8_t*>(document.data()), document.size()}));
}

void LoadSettings(Context& c) {
    c.configured_ap_path.clear();
    c.configured_ap_port = 0;
    std::string document;
    if (ReadSettingsDocument(c, document)) {
        c.configured_ap_path = JsonStringField(document, "apbettermap_path");
        c.configured_ap_port = JsonIntField(document, "port", 0);
        if (c.configured_ap_port < 0 || c.configured_ap_port > 65535) c.configured_ap_port = 0;
        return;
    }
    // One-time migration from the installer/bootstrap file.  New writes go
    // through cabbird.config only.
    const auto legacy = LoadBridgeConfig(c.state_directory);
    c.configured_ap_path = legacy.apbettermap_path;
    c.configured_ap_port = legacy.port;
}

void LoadApbetterMapProgress(Context& c) {
    std::string configured_path;
    int configured_port{};
    {
        std::lock_guard lock(c.ap_ui_mutex);
        configured_path = c.configured_ap_path;
        configured_port = c.configured_ap_port;
    }

    auto location = FindApbetterMap(configured_path, c.plugin_root, c.state_directory);
    std::string path_text;
    std::string text;
    std::string error;
    std::string token;
    int port{};
    std::vector<std::pair<std::string, bool>> filters;
    if (location.user_json.empty()) {
        error = location.error;
    } else {
        const auto path = DiscoveryPathFromUtf8(location.user_json);
        if (!ReadTextIfStable(path, text)) {
            error = "APbetterMap data/user.json is busy or unreadable; retry later";
        } else if (text.size() > 64u * 1024u * 1024u) {
            error = "APbetterMap user.json is too large";
        } else {
            path_text = PathToUtf8(path);
            filters = ParseApbetterMapFilters(text);
            const auto token_path = path.parent_path() / "lan.json";
            std::ifstream token_input(token_path, std::ios::binary);
            if (token_input) {
                std::string token_text((std::istreambuf_iterator<char>(token_input)),
                                       std::istreambuf_iterator<char>());
                token = JsonStringField(token_text, "token");
            }
            if (!token.empty()) {
                const int config_port = configured_port > 0 && configured_port <= 65535
                    ? configured_port : 0;
                port = config_port ? config_port : JsonIntField(text, "port", 8765);
                if (port <= 0 || port > 65535) port = 8765;
            } else {
                error = "APbetterMap phone-sync token not found (data/lan.json)";
            }
        }
    }

    std::lock_guard lock(c.ap_ui_mutex);
    c.ap_location = std::move(location);
    c.apbettermap_path = std::move(path_text);
    c.apbettermap_text = std::move(text);
    c.apbettermap_error = std::move(error);
    c.ap_filters = std::move(filters);
    c.ap_lan_token = std::move(token);
    c.ap_lan_port = port;
    ++c.apbettermap_generation;
    c.next_health_check = std::chrono::steady_clock::now() + std::chrono::seconds(5);
}

std::string ParentChestId(std::string_view child_id) {
    const auto first = child_id.find(':');
    if (first == std::string_view::npos) return {};
    const auto second = child_id.find(':', first + 1);
    if (second == std::string_view::npos) return {};
    return std::string(child_id.substr(0, second));
}

bool ApbetterMapSaysDone(const Context& c, std::string_view id) {
    return DoneTextContains(c.apbettermap_text, c.scan_region_id, id);
}

void ApplyParentChestInference(Context& c, const Region& region) {
    if (c.child_chest_results.size() != region.child_chests.size()) return;
    const bool enabled = c.infer_parent_chests.load(std::memory_order_relaxed);
    for (std::size_t i = 0; i < region.child_chests.size(); ++i) {
        if (c.child_chest_matched[i]) continue;
        if (i < c.child_chest_inferred_game.size() && c.child_chest_inferred_game[i]) continue;
        const auto parent = ParentChestId(region.child_chests[i].ap_id);
        const bool inferred = enabled && ApbetterMapSaysDone(c, parent);
        if (inferred) {
            c.child_chest_results[i] = Completion::Complete;
            c.child_chest_inferred[i] = true;
        } else if (c.child_chest_inferred[i]) {
            c.child_chest_inferred[i] = false;
            c.child_chest_results[i] = Completion::Unknown;
        }
    }
}

std::filesystem::path ResolveIndexPath(Context& c, std::string& error) {
    std::vector<std::filesystem::path> candidates;
    const auto add = [&](std::filesystem::path path) {
        if (path.empty()) return;
        if (std::find(candidates.begin(), candidates.end(), path) == candidates.end())
            candidates.push_back(std::move(path));
    };
    std::uint64_t generation{};
    if (c.runtime_info && c.runtime_info->snapshot) {
        CabbirdRuntimeInfoV1 snapshot{sizeof(snapshot)};
        if (Succeeded(c.runtime_info->snapshot(c.runtime_info->user, &snapshot)))
            generation = snapshot.plugin_generation;
    }
    const auto root = c.plugin_root.empty() ? std::filesystem::path{} : PathFromUtf8(c.plugin_root);
    if (!root.empty()) {
        add(root / "assets" / "apmap-points.tsv");
        const auto package = root / ".cache" / std::to_wstring(GetCurrentProcessId()) /
            "packages" / "io.github.yyyy52.map-exploration-sync";
        if (generation) add(package / std::to_wstring(generation) / "assets" / "apmap-points.tsv");
        std::error_code error_code;
        if (std::filesystem::is_directory(package, error_code)) {
            for (const auto& entry : std::filesystem::directory_iterator(package, error_code)) {
                if (entry.is_directory(error_code))
                    add(entry.path() / "assets" / "apmap-points.tsv");
            }
        }
        add(root / "MapExplorationSync" / "assets" / "apmap-points.tsv");
        add(root / "io.github.yyyy52.map-exploration-sync" / "assets" / "apmap-points.tsv");
    }
    add(std::filesystem::current_path() / "assets" / "apmap-points.tsv");
    if (!c.plugin_directory.empty()) add(c.plugin_directory / "assets" / "apmap-points.tsv");

    std::string tried;
    std::error_code error_code;
    for (const auto& path : candidates) {
        if (std::filesystem::is_regular_file(path, error_code)) return path;
        if (!tried.empty()) tried += "；";
        tried += PathToUtf8(path);
    }
    error = "assets/apmap-points.tsv not found; tried: " + tried;
    return {};
}

CabbirdStatusV1 CABBIRD_CALL Load(const CabbirdHostApiV1* host, void** output) noexcept {
    if (!host || !output) return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
    *output = nullptr;
    try {
        auto c = std::make_unique<Context>(host);
        c->core = Query<CabbirdCoreServiceV1>(host, CABBIRD_CORE_SERVICE_V1_ID);
        c->ui = Query<CabbirdUiServiceV1>(host, CABBIRD_UI_SERVICE_V1_ID);
        c->windows = Query<CabbirdWindowServiceV1>(host, CABBIRD_WINDOW_SERVICE_V1_ID);
        c->il2cpp = Query<CabbirdIl2CppServiceV1>(host, CABBIRD_IL2CPP_SERVICE_V1_ID);
        const auto* scheduler = Query<CabbirdSchedulerServiceV1>(host, CABBIRD_SCHEDULER_SERVICE_V1_ID);
        c->detail_filter.store(std::make_shared<const DetailFilter>(), std::memory_order_release);
        c->config = Query<CabbirdConfigServiceV1>(host, CABBIRD_CONFIG_SERVICE_V1_ID);
        c->plugin_state = Query<CabbirdPluginStateServiceV1>(host, CABBIRD_PLUGIN_STATE_SERVICE_V1_ID);
        c->runtime_info = Query<CabbirdRuntimeInfoServiceV1>(host, CABBIRD_RUNTIME_INFO_SERVICE_V1_ID);
        if (c->runtime_info && c->runtime_info->snapshot) {
            CabbirdRuntimeInfoV1 info{sizeof(info)};
            if (Succeeded(c->runtime_info->snapshot(c->runtime_info->user, &info))) {
                c->cabbird_version = std::to_string(info.runtime_version_major) + "." +
                    std::to_string(info.runtime_version_minor) + "." +
                    std::to_string(info.runtime_version_patch);
            }
        }
        c->player = Query<CabbirdUnityPlayerServiceV1>(host, CABBIRD_UNITY_PLAYER_SERVICE_V1_ID);
        c->scheduler = scheduler;
        if (!HasUi(c->ui) || !c->windows || !c->windows->register_window || !c->windows->release_window ||
            !c->windows->state || !c->windows->begin || !c->windows->end ||
            !c->il2cpp || !c->il2cpp->with_runtime || !c->scheduler || !c->scheduler->schedule ||
            !c->config || !c->config->register_schema || !c->config->read || !c->config->write_atomic) {
            return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        }

        c->plugin_directory = ModuleDirectory();
        if (c->core && c->core->plugin_directory) {
            c->plugin_root = QueryDirectory([&](char* data, std::size_t* size) {
                return c->core->plugin_directory(c->core->user, data, size);
            });
        }
        if (c->plugin_directory.empty() && !c->plugin_root.empty())
            c->plugin_directory = PathFromUtf8(c->plugin_root);
        if (c->state_directory.empty() && c->plugin_state && c->plugin_state->directory) {
            c->state_directory = QueryDirectory([&](char* data, std::size_t* size) {
                return c->plugin_state->directory(c->plugin_state->user, data, size);
            });
        }
        if (c->state_directory.empty()) c->state_directory = PathToUtf8(c->plugin_directory);
        LoadApbetterMapProgress(*c);

        std::string error;
        const auto index_path = ResolveIndexPath(*c, error);
        if (index_path.empty() || !c->index.Load(index_path, error)) {
            c->load_error = error;
            if (c->core && c->core->log) {
                const std::string detail = "Map Exploration Sync: " + error;
                c->core->log(c->core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
            }
        } else {
            c->index_ready = true;
        }
        auto initial = std::make_shared<Model>();
        initial->phase = Phase::Idle;
        initial->message = c->index_ready
            ? Localized(*c, "start.ready", "Ready; enter the open-world map and scan")
            : Localized(*c, "start.no_index", "Point index not loaded");
        c->model.store(initial, std::memory_order_release);
        *output = c.release();
        return Ok();
    } catch (...) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
}

CabbirdStatusV1 CABBIRD_CALL Start(void* raw) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        CabbirdWindowSpecV1 spec{sizeof(spec)};
        spec.id = StringView("map-exploration-sync");
        const auto title = c.text.Text("window.title", "Map Exploration Sync");
        spec.title = StringView(title);
        spec.initial_width = 680;
        spec.initial_height = 520;
        spec.minimum_width = 320;
        spec.minimum_height = 220;
        spec.maximum_width = 4096;
        spec.maximum_height = 4096;
        spec.default_open = 1;
        const auto status = c.windows->register_window(c.windows->user, &spec, &c.window);
        if (Succeeded(status)) c.active.store(true, std::memory_order_release);
        return status;
    } catch (...) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
}

CabbirdStatusV1 CABBIRD_CALL Stop(void* raw, std::uint32_t) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        c.active.store(false, std::memory_order_release);
        c.command.store(Command::None, std::memory_order_release);
        c.scanning = false;
        if (c.export_task.id) {
            c.scheduler->cancel(c.scheduler->user, c.export_task);
            c.export_task = {};
        }
        if (c.window.id) {
            const auto status = c.windows->release_window(c.windows->user, c.window);
            c.window = {};
            if (!Succeeded(status) && status.code != CABBIRD_STATUS_V1_NOT_FOUND &&
                status.code != CABBIRD_STATUS_V1_UNAVAILABLE) return status;
        }
        return Ok();
    } catch (...) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
}

void CABBIRD_CALL Unload(void* raw) noexcept {
    try {
        delete static_cast<Context*>(raw);
    } catch (...) {
    }
}

}  // namespace

CABBIRD_SDK_EXPORT CabbirdStatusV1 CABBIRD_CALL CabbirdPluginEntryV1(
    CabbirdPluginDescriptorV1* descriptor) {
    if (!descriptor || descriptor->struct_size < sizeof(*descriptor))
        return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
    *descriptor = {
        sizeof(*descriptor), CABBIRD_PLUGIN_API_V1_MAJOR, CABBIRD_PLUGIN_API_V1_MINOR,
        StringView(plugin_metadata::id), StringView(plugin_metadata::name),
        StringView(plugin_metadata::author), StringView(plugin_metadata::version),
        Load, Start, Stop, Unload, Update, Draw,
    };
    return Ok();
}
