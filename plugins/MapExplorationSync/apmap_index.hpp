// Category names and identifiers are game data; CJK is encoded as \uXXXX.
#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace apbridge {

// How a point is treated when the user has not opted into experimental data.
enum class Policy {
    Safe,        // one-time collection / gameplay with a usable server state
    Chest,       // object complete != reward claimed; opt-in
    Repeat,      // respawning materials, creatures, bosses; opt-in
    Other,       // facilities / miscellaneous; opt-in
    Playable,    // challenge / open-world playable; completed via PlayableUnitHelper
    Unsupported, // the server map has no completion state for this category
};

struct Point {
    std::int32_t map_id{};
    std::string ap_id;
    std::string marker_type;
    std::string category;
    std::string name;
    float x{};
    float y{};
    float z{};
    bool primary{true};
    std::int32_t playable_id{};
    Policy policy{Policy::Other};
};

// APbetterMap can carry more than one marker for the same game map object.
// They share one completion query but are emitted as separate point ids.
struct Candidate {
    std::int32_t map_id{};
    std::vector<Point> points;
};

struct Region {
    std::string id;
    std::int32_t scene_id{};
    std::int32_t world_area_id{};
    std::vector<Candidate> candidates;
    // Chest sub-points under a playable/challenge parent. They have no
    // independent server Map ID, so the runtime chest scanner matches them by
    // world coordinates.
    std::vector<Point> child_chests;
};

inline Policy ClassifyPoint(std::string_view marker_type, std::string_view category) {
    static_cast<void>(marker_type);
    // Never scanned: these are not collection or gameplay markers.
    static constexpr std::string_view ignored[] = {
        "NPC", "\u4EFB\u52A1\u914D\u7F6E\u70B9", "\u652F\u7EBF\u4EFB\u52A1", "\u4F20\u9001\u8BBE\u65BD", "\u51FA\u751F\u4E0E\u4F20\u9001\u843D\u70B9",
        "\u4F20\u9001\u70B9", "\u5546\u5E97", "\u4EA4\u4E92\u70B9", "\u5730\u533A\u59D4\u6258",
    };
    for (const auto value : ignored) {
        if (category == value) return Policy::Other;  // filtered out by the loader
    }
    if (category == "\u5B9D\u7BB1") return Policy::Chest;
    if (category == "\u6311\u6218" || category == "\u63A2\u7D22\u6311\u6218" || category == "\u573A\u666F\u73A9\u6CD5" ||
        category == "\u89C2\u666F\u70B9" || category == "\u62CD\u7167\u70B9") {
        return Policy::Playable;
    }
    if (category == "\u91C7\u96C6\u7269" || category == "\u53EF\u6355\u6349\u5947\u6CE2" || category == "\u666E\u901A\u751F\u7269" ||
        category == "\u5730\u533A\u9996\u9886" || category == "\u5947\u6CE2\u86CB" || category == "\u88C5\u9970\u86CB" ||
        category == "\u6295\u98DF\u70B9") {
        return Policy::Repeat;
    }
    // These categories were observed returning NoData for every point on the
    // current map. They do not carry a ServerMap completion state, so scanning
    // them only fills the report with false "unknown" noise. Keep them out of
    // the scan and list them separately as unsupported data.
    static constexpr std::string_view unsupported[] = {
        "\u5EFA\u7B51\u4FEE\u590D\u70B9", "\u5947\u6CE2\u5BF9\u51B3\u4E2D\u5FC3", "\u661F\u8109\u8282\u70B9", "\u4FE1\u4EF6",
        "\u5B9D\u7BB1\u5237\u65B0\u5019\u9009", "\u5947\u6CE2\u86CB\u5237\u65B0\u5019\u9009", "\u95EA\u5149\u8C03\u67E5\u70B9",
    };
    for (const auto value : unsupported) {
        if (category == value) return Policy::Unsupported;
    }
    // Categories with observed completion states: puzzle/chest rewards,
    // 星律, 乌咪, books and the small puzzle variants.
    static constexpr std::string_view safe[] = {
        "\u5947\u6CE2\u89E3\u8C1C", "\u89E3\u8C1C(\u96F7)", "\u89E3\u8C1C(\u98CE)", "\u89E3\u8C1C(\u6C34)", "\u661F\u5F8B", "\u4E4C\u54AA",
        "\u9605\u8BFB\u7269", "\u7CBE\u88C5\u5178\u7C4D",
    };
    for (const auto value : safe) {
        if (category == value) return Policy::Safe;
    }
    return Policy::Other;
}

inline bool IsIgnoredCategory(std::string_view category) {
    static constexpr std::string_view ignored[] = {
        "NPC", "\u4EFB\u52A1\u914D\u7F6E\u70B9", "\u652F\u7EBF\u4EFB\u52A1", "\u4F20\u9001\u8BBE\u65BD", "\u51FA\u751F\u4E0E\u4F20\u9001\u843D\u70B9",
        "\u4F20\u9001\u70B9", "\u5546\u5E97", "\u4EA4\u4E92\u70B9", "\u5730\u533A\u59D4\u6258",
    };
    for (const auto value : ignored) {
        if (category == value) return true;
    }
    return false;
}

class Index {
public:
    const std::string& SourceVersion() const noexcept { return source_version_; }

    bool Load(const std::filesystem::path& path, std::string& error) {
        source_version_.clear();
        std::ifstream input(path, std::ios::binary);
        if (!input) {
            error = "Cannot open point index: " + path.string();
            return false;
        }
        std::map<std::string, std::map<std::int32_t, std::vector<Point>>> grouped;
        std::map<std::string, Region> regions;
        std::string line;
        std::size_t line_number{};
        try {
            while (std::getline(input, line)) {
                ++line_number;
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty()) continue;
                if (line.front() == '#') {
                    const auto marker = line.find("source=");
                    if (marker != std::string::npos) {
                        auto value = line.substr(marker + 7);
                        const auto end = value.find_first_of(" \t");
                        if (end != std::string::npos) value.resize(end);
                        source_version_ = std::move(value);
                    }
                    continue;
                }
                std::vector<std::string_view> fields;
                fields.reserve(8);
                std::size_t start{};
                for (;;) {
                    const auto tab = line.find('\t', start);
                    if (tab == std::string::npos) {
                        fields.emplace_back(line.data() + start, line.size() - start);
                        break;
                    }
                    fields.emplace_back(line.data() + start, tab - start);
                    start = tab + 1;
                }
                if (fields.size() < 8) {
                    error = "\u70B9\u4F4D\u7D22\u5F15\u7B2C " + std::to_string(line_number) + " has too few columns";
                    return false;
                }
                const std::string region_id(fields[0]);
                Region& region = regions[region_id];
                region.id = region_id;
                if (!region.scene_id) {
                    region.scene_id = std::stoi(std::string(fields[1]));
                    region.world_area_id = std::stoi(std::string(fields[2]));
                }
                const std::string category(fields[6]);
                if (IsIgnoredCategory(category)) continue;
                const std::int32_t map_id = std::stoi(std::string(fields[3]));
                Point point;
                point.map_id = map_id;
                point.ap_id = std::string(fields[4]);
                point.marker_type = std::string(fields[5]);
                point.category = category;
                point.name = std::string(fields[7]);
                point.policy = ClassifyPoint(point.marker_type, point.category);
                if (fields.size() >= 12) {
                    point.x = std::stof(std::string(fields[8]));
                    point.y = std::stof(std::string(fields[9]));
                    point.z = std::stof(std::string(fields[10]));
                    point.primary = std::stoi(std::string(fields[11])) != 0;
                }
                if (fields.size() >= 13) point.playable_id = std::stoi(std::string(fields[12]));
                if (point.primary) {
                    grouped[region_id][map_id].push_back(std::move(point));
                } else if (point.marker_type == "chest" || point.category == "\u5B9D\u7BB1") {
                    region.child_chests.push_back(std::move(point));
                } else if (point.playable_id > 0) {
                    // Non-chest child markers such as 拍照点 / 解谜(雷) / 乌咪
                    // share the parent playable completion. Keep them in the
                    // parent candidate so PlayableUnitHelper can answer for them.
                    point.policy = Policy::Playable;
                    grouped[region_id][map_id].push_back(std::move(point));
                }
            }
        } catch (const std::exception& exception) {
            error = "\u70B9\u4F4D\u7D22\u5F15\u7B2C " + std::to_string(line_number) + " row cannot be parsed: " + exception.what();
            return false;
        }
        for (auto& [region_id, by_id] : grouped) {
            Region& region = regions[region_id];
            region.candidates.reserve(by_id.size());
            for (auto& [map_id, points] : by_id) {
                Candidate candidate;
                candidate.map_id = map_id;
                candidate.points = std::move(points);
                region.candidates.push_back(std::move(candidate));
            }
        }
        regions_ = std::move(regions);
        return true;
    }

    const Region* Get(std::string_view id) const {
        const auto found = regions_.find(std::string(id));
        return found == regions_.end() ? nullptr : &found->second;
    }

    const Region* MatchWorld(std::int32_t world_id) const {
        for (const auto& [_, region] : regions_) {
            if (region.scene_id == world_id || region.world_area_id == world_id) return &region;
        }
        return nullptr;
    }

    std::size_t PointCount() const {
        std::size_t count{};
        for (const auto& [_, region] : regions_) {
            for (const auto& candidate : region.candidates) count += candidate.points.size();
            count += region.child_chests.size();
        }
        return count;
    }

private:
    std::map<std::string, Region> regions_;
    std::string source_version_;
};

}  // namespace apbridge
