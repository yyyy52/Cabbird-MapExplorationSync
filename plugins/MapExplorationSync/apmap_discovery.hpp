#pragma once

// APbetterMap discovery and a tiny persisted configuration.  This header is
// deliberately independent of the game/IL2CPP code so the path and health
// checks can be reasoned about (and unit-tested) in isolation.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <TlHelp32.h>
#include <winver.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace apbridge {
namespace fs = std::filesystem;

struct ApbetterMapLocation {
    std::string root;
    std::string user_json;
    std::string exe;
    std::string version;
    std::string source;
    std::string error;
};

inline std::wstring DiscoveryUtf8ToWide(std::string_view text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
            static_cast<int>(text.size()), result.data(), size) != size) return {};
    return result;
}

inline std::string DiscoveryWideToUtf8(std::wstring_view text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string result(static_cast<std::size_t>(size), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
            static_cast<int>(text.size()), result.data(), size, nullptr, nullptr) != size) return {};
    return result;
}

inline std::string DiscoveryPathToUtf8(const fs::path& path) {
#ifdef _WIN32
    return DiscoveryWideToUtf8(path.native());
#else
    return path.string();
#endif
}

inline fs::path DiscoveryPathFromUtf8(std::string_view text) {
#ifdef _WIN32
    const auto wide = DiscoveryUtf8ToWide(text);
    return wide.empty() ? fs::path(std::string(text)) : fs::path(wide);
#else
    return fs::path(std::string(text));
#endif
}

inline std::wstring LowerWide(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(),
        [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    return value;
}

inline bool EqualsIgnoreCase(std::wstring_view left, std::wstring_view right) {
    if (left.size() != right.size()) return false;
    for (std::size_t i = 0; i < left.size(); ++i)
        if (std::towlower(left[i]) != std::towlower(right[i])) return false;
    return true;
}

inline bool IsRegularFile(const fs::path& path) {
    std::error_code error;
    return fs::is_regular_file(path, error);
}

inline bool IsDirectory(const fs::path& path) {
    std::error_code error;
    return fs::is_directory(path, error);
}

// A usable APbetterMap root contains data/user.json, or is the outer portable
// directory that contains APbetterMap/data/user.json.
inline bool ResolveApbetterMapRoot(const fs::path& candidate, fs::path& root, fs::path& user_json) {
    if (candidate.empty()) return false;
    if (IsRegularFile(candidate)) {
        if (candidate.filename() == L"user.json") {
            user_json = candidate;
            root = candidate.parent_path().parent_path();
            return true;
        }
        return false;
    }
    if (!IsDirectory(candidate)) return false;
    const fs::path direct = candidate / L"data" / L"user.json";
    if (IsRegularFile(direct)) {
        root = candidate;
        user_json = direct;
        return true;
    }
    const fs::path nested = candidate / L"APbetterMap" / L"data" / L"user.json";
    if (IsRegularFile(nested)) {
        root = candidate / L"APbetterMap";
        user_json = nested;
        return true;
    }
    return false;
}

inline bool StartsWithApbetterMap(const fs::path& path) {
    const auto name = LowerWide(path.filename().wstring());
    return name.size() >= 11 && name.compare(0, 11, L"apbettermap") == 0;
}

inline std::wstring RunningProcessPath(const wchar_t* exe_name) {
#ifdef _WIN32
    if (!exe_name) return {};
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return {};
    PROCESSENTRY32W entry{sizeof(entry)};
    std::wstring result;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, exe_name) != 0) continue;
            HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
            if (!process) continue;
            wchar_t buffer[32768]{};
            DWORD length = static_cast<DWORD>(std::size(buffer));
            if (QueryFullProcessImageNameW(process, 0, buffer, &length)) {
                result.assign(buffer, length);
                CloseHandle(process);
                break;
            }
            CloseHandle(process);
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return result;
#else
    static_cast<void>(exe_name);
    return {};
#endif
}

inline std::string GuessVersionFromPath(const fs::path& root) {
    const auto text = root.wstring();
    for (std::size_t i = 0; i + 1 < text.size(); ++i) {
        if (text[i] != L'v' && text[i] != L'V') continue;
        if (text[i + 1] < L'0' || text[i + 1] > L'9') continue;
        std::string version;
        for (std::size_t j = i + 1; j < text.size() && version.size() < 16; ++j) {
            const wchar_t ch = text[j];
            if ((ch >= L'0' && ch <= L'9') || ch == L'.') {
                version.push_back(static_cast<char>(ch));
            } else {
                break;
            }
        }
        while (!version.empty() && version.back() == '.') version.pop_back();
        if (!version.empty()) return version;
    }
    return {};
}

inline std::string FileVersionString(const fs::path& exe) {
#ifdef _WIN32
    DWORD ignored{};
    const DWORD size = GetFileVersionInfoSizeW(exe.c_str(), &ignored);
    if (!size) return {};
    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(exe.c_str(), 0, size, data.data())) return {};
    VS_FIXEDFILEINFO* info{};
    UINT length{};
    if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) ||
        !info || length < sizeof(*info)) return {};
    const auto major = HIWORD(info->dwFileVersionMS);
    const auto minor = LOWORD(info->dwFileVersionMS);
    const auto build = HIWORD(info->dwFileVersionLS);
    return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(build);
#else
    static_cast<void>(exe);
    return {};
#endif
}

inline void AddUniquePath(std::vector<fs::path>& paths, fs::path path) {
    if (path.empty()) return;
    std::error_code error;
    path = fs::weakly_canonical(path, error);
    if (error) path = path.lexically_normal();
    for (const auto& existing : paths) {
        std::error_code compare_error;
        if (fs::equivalent(existing, path, compare_error) && !compare_error) return;
        if (existing == path) return;
    }
    paths.push_back(std::move(path));
}

inline std::vector<fs::path> DiscoveryRoots(std::string_view plugin_root,
                                            std::string_view state_directory,
                                            const std::wstring& process_path) {
    std::vector<fs::path> roots;
    if (!process_path.empty()) {
        const fs::path exe(process_path);
        AddUniquePath(roots, exe.parent_path());
        AddUniquePath(roots, exe.parent_path().parent_path());
    }
    for (const auto text : {plugin_root, state_directory}) {
        if (text.empty()) continue;
        auto path = DiscoveryPathFromUtf8(text);
        for (int level = 0; level < 5 && !path.empty(); ++level) {
            AddUniquePath(roots, path);
            path = path.parent_path();
        }
    }
    wchar_t buffer[32768]{};
    const auto add_env = [&](const wchar_t* name, const wchar_t* suffix = L"") {
        const DWORD length = GetEnvironmentVariableW(name, buffer, static_cast<DWORD>(std::size(buffer)));
        if (!length || length >= std::size(buffer)) return;
        fs::path path(buffer);
        if (name == std::wstring(L"SystemDrive")) path = fs::path(std::wstring(buffer) + L"\\");
        if (suffix && *suffix) path /= suffix;
        AddUniquePath(roots, path);
    };
    add_env(L"LOCALAPPDATA");
    add_env(L"USERPROFILE");
    add_env(L"USERPROFILE", L"Downloads");
    add_env(L"USERPROFILE", L"Desktop");
    add_env(L"ProgramFiles");
    add_env(L"ProgramFiles(x86)");
    add_env(L"SystemDrive");
    for (const auto* drive : {L"D:\\", L"E:\\", L"F:\\"}) {
        if (GetDriveTypeW(drive) == DRIVE_FIXED) AddUniquePath(roots, fs::path(drive));
    }
    return roots;
}

inline ApbetterMapLocation FindApbetterMap(std::string_view configured_path,
                                           std::string_view plugin_root,
                                           std::string_view state_directory) {
    ApbetterMapLocation result;
    const auto configured = DiscoveryPathFromUtf8(configured_path);
    fs::path configured_root;
    fs::path configured_user;
    if (!configured.empty() && ResolveApbetterMapRoot(configured, configured_root, configured_user)) {
        result.root = DiscoveryPathToUtf8(configured_root);
        result.user_json = DiscoveryPathToUtf8(configured_user);
        result.source = "config";
        result.exe = DiscoveryPathToUtf8(configured_root / L"APbetterMap.exe");
        result.version = FileVersionString(configured_root / L"APbetterMap.exe");
        if (result.version.empty()) result.version = GuessVersionFromPath(configured_root);
        return result;
    }

    const auto process = RunningProcessPath(L"APbetterMap.exe");
    auto roots = DiscoveryRoots(plugin_root, state_directory, process);
    std::size_t visited{};
    constexpr std::size_t kVisitLimit = 6000;

    const auto try_candidate = [&](const fs::path& candidate) -> bool {
        fs::path root;
        fs::path user;
        if (!ResolveApbetterMapRoot(candidate, root, user)) return false;
        result.root = DiscoveryPathToUtf8(root);
        result.user_json = DiscoveryPathToUtf8(user);
        result.exe = DiscoveryPathToUtf8(root / L"APbetterMap.exe");
        result.version = FileVersionString(root / L"APbetterMap.exe");
        if (result.version.empty()) result.version = GuessVersionFromPath(root);
        result.source = "search";
        if (!process.empty()) {
            const auto process_parent = LowerWide(fs::path(process).parent_path().wstring());
            const auto candidate_text = LowerWide(candidate.wstring());
            if (candidate_text.starts_with(process_parent)) result.source = "process";
        }
        return true;
    };

    for (const auto& root : roots) {
        if (++visited > kVisitLimit) break;
        if (try_candidate(root)) return result;
        if (!IsDirectory(root)) continue;
        std::error_code error;
        // Check direct children, then one level below them (portable folders are
        // commonly APbetterMap-vX.Y-win64-full/APbetterMap or Games/APbetterMap).
        std::vector<fs::path> children;
        for (fs::directory_iterator it(root, fs::directory_options::skip_permission_denied, error), end;
             it != end && !error && children.size() < 512; it.increment(error)) {
            const auto& path = it->path();
            if (!it->is_directory(error)) continue;
            children.push_back(path);
            if (StartsWithApbetterMap(path) && try_candidate(path)) return result;
        }
        const auto skipped = [](const fs::path& path) {
            const auto name = LowerWide(path.filename().wstring());
            return name == L"windows" || name == L"$recycle.bin" ||
                name == L"system volume information" || name == L"programdata" ||
                name == L"appdata" || name == L"node_modules" || name == L".git";
        };
        for (const auto& child : children) {
            if (++visited > kVisitLimit) break;
            if (skipped(child)) continue;
            if (try_candidate(child)) return result;
            std::error_code child_error;
            std::size_t inspected{};
            for (fs::directory_iterator it(child, fs::directory_options::skip_permission_denied, child_error), end;
                 it != end && !child_error && inspected < 256; it.increment(child_error)) {
                if (++visited > kVisitLimit) break;
                if (!it->is_directory(child_error)) continue;
                ++inspected;
                if (!StartsWithApbetterMap(it->path())) continue;
                if (try_candidate(it->path())) return result;
            }
        }
    }
    result.error = "APbetterMap/data/user.json not found; set the APbetterMap directory manually.";
    return result;
}

struct BridgeConfig {
    std::string apbettermap_path;
    int port{};
};

inline fs::path BridgeConfigPath(std::string_view state_directory) {
    if (state_directory.empty()) return {};
    return DiscoveryPathFromUtf8(state_directory) / L"apmap-config.json";
}

inline std::string JsonEscapePath(std::string_view value) {
    std::string result;
    result.reserve(value.size() + 8);
    for (const char ch : value) {
        if (ch == '\\' || ch == '"') result.push_back('\\');
        result.push_back(ch);
    }
    return result;
}

inline BridgeConfig LoadBridgeConfig(std::string_view state_directory) {
    BridgeConfig config;
    const auto path = BridgeConfigPath(state_directory);
    if (path.empty()) return config;
    std::ifstream input(path, std::ios::binary);
    if (!input) return config;
    std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    const auto read_string = [&](std::string_view key) {
        const auto at = text.find("\"" + std::string(key) + "\"");
        if (at == std::string::npos) return std::string{};
        auto pos = text.find(':', at + key.size() + 2);
        if (pos == std::string::npos) return std::string{};
        pos = text.find('"', pos);
        if (pos == std::string::npos) return std::string{};
        std::string value;
        for (++pos; pos < text.size(); ++pos) {
            if (text[pos] == '\\' && pos + 1 < text.size()) { value.push_back(text[++pos]); continue; }
            if (text[pos] == '"') break;
            value.push_back(text[pos]);
        }
        return value;
    };
    const auto read_int = [&](std::string_view key, int fallback) {
        const auto at = text.find("\"" + std::string(key) + "\"");
        if (at == std::string::npos) return fallback;
        auto pos = text.find(':', at + key.size() + 2);
        if (pos == std::string::npos) return fallback;
        ++pos;
        while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t')) ++pos;
        int value{};
        bool any{};
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
            any = true;
            value = value * 10 + (text[pos] - '0');
            ++pos;
        }
        return any ? value : fallback;
    };
    config.apbettermap_path = read_string("apbettermap_path");
    config.port = read_int("port", 0);
    return config;
}


inline std::vector<std::pair<std::string, bool>> ParseApbetterMapFilters(std::string_view user_json) {
    std::vector<std::pair<std::string, bool>> result;
    const auto key = user_json.find("\"filters\"");
    if (key == std::string_view::npos) return result;
    const auto open = user_json.find('{', key);
    if (open == std::string_view::npos) return result;
    int depth{};
    std::size_t close = std::string_view::npos;
    bool in_string{};
    bool escaped{};
    for (std::size_t i = open; i < user_json.size(); ++i) {
        const char ch = user_json[i];
        if (in_string) {
            if (escaped) { escaped = false; continue; }
            if (ch == '\\') { escaped = true; continue; }
            if (ch == '"') in_string = false;
            continue;
        }
        if (ch == '"') { in_string = true; continue; }
        if (ch == '{') ++depth;
        else if (ch == '}') {
            if (--depth == 0) { close = i; break; }
        }
    }
    if (close == std::string_view::npos) return result;
    const auto body = user_json.substr(open + 1, close - open - 1);
    for (std::size_t pos = 0; pos < body.size();) {
        const auto name_start = body.find('"', pos);
        if (name_start == std::string_view::npos) break;
        const auto name_end = body.find('"', name_start + 1);
        if (name_end == std::string_view::npos) break;
        const auto colon = body.find(':', name_end + 1);
        if (colon == std::string_view::npos) break;
        auto value = body.find_first_not_of(" \t\r\n", colon + 1);
        if (value == std::string_view::npos) break;
        bool enabled = true;
        if (body.compare(value, 4, "true") == 0) enabled = true;
        else if (body.compare(value, 5, "false") == 0) enabled = false;
        else { pos = value; continue; }
        result.emplace_back(std::string(body.substr(name_start + 1, name_end - name_start - 1)), enabled);
        pos = value + (enabled ? 4 : 5);
    }
    return result;
}

}  // namespace apbridge
