#pragma once

#include "world_probe.hpp"

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>

namespace apbridge {

// Reads the game's own playable/challenge completion state from
// Lens.Gameplay.Modules.Azur.PlayableUnitHelper.
class PlayableProbe {
public:
    bool Resolve(const Runtime& runtime, std::string& error) {
        if (resolved_) return true;
        auto method = [&](const char* name, const char* result) -> const Method* {
            auto* klass = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "PlayableUnitHelper");
            if (!klass) {
                error = "PlayableUnitHelper type not found";
                return nullptr;
            }
            const auto* found = runtime.FindMethodBySignature(klass, name, {"System.Int32"});
            if (!found) {
                error = std::string("PlayableUnitHelper method not found: ") + name;
                return nullptr;
            }
            const auto& api = runtime.Functions();
            std::uint32_t implementation{};
            const bool is_static = (api.il2cpp_method_get_flags(found, &implementation) & 0x10u) != 0;
            if (!is_static || runtime.TypeName(api.il2cpp_method_get_return_type(found)) != result) {
                error = std::string("PlayableUnitHelper.") + name + " Signature mismatch";
                return nullptr;
            }
            return found;
        };
        check_finished_ = method("CheckPlayableFinish", "System.Boolean");
        check_has_finished_ = method("CheckPlayableHasFinished", "System.Boolean");
        check_all_rewards_ = method("CheckAllRewardClaimed", "System.Boolean");
        if (!check_finished_ || !check_has_finished_ || !check_all_rewards_) return false;
        resolved_ = true;
        return true;
    }

    bool Ready() const noexcept { return resolved_; }

    bool AllRewardsClaimed(const Runtime& runtime, std::int32_t playable_id,
                           bool& claimed, std::string& error) const {
        return Value(runtime, check_all_rewards_, playable_id, claimed, error);
    }

    bool Finished(const Runtime& runtime, std::int32_t playable_id,
                  bool& finished, std::string& error) const {
        return Value(runtime, check_finished_, playable_id, finished, error);
    }

    bool HasFinished(const Runtime& runtime, std::int32_t playable_id,
                     bool& finished, std::string& error) const {
        return Value(runtime, check_has_finished_, playable_id, finished, error);
    }

    static bool ParsePlayableId(std::string_view child_id, std::int32_t& playable_id) {
        constexpr std::string_view marker = ":playable:";
        const auto start = child_id.find(marker);
        if (start == std::string_view::npos) return false;
        const auto begin = start + marker.size();
        if (begin >= child_id.size()) return false;
        std::int32_t value{};
        for (auto i = begin; i < child_id.size(); ++i) {
            const char ch = child_id[i];
            if (ch == ':') break;
            if (ch < '0' || ch > '9') return false;
            value = value * 10 + (ch - '0');
            if (value > 100000000) return false;
        }
        if (value <= 0) return false;
        playable_id = value;
        return true;
    }

private:
    template <class T>
    static bool Value(const Runtime& runtime, const Method* method, std::int32_t argument,
                      T& out, std::string& error) {
        if (!method) {
            error = "PlayableUnitHelper method unresolved";
            return false;
        }
        void* args[]{&argument};
        Object* result{};
        if (!runtime.Invoke(method, nullptr, args, &result) || !result) {
            error = "PlayableUnitHelper call failed";
            return false;
        }
        const auto* storage = runtime.Functions().il2cpp_object_unbox(result);
        if (!storage) {
            error = "PlayableUnitHelper return type unreadable";
            return false;
        }
        std::memcpy(&out, storage, sizeof(out));
        return true;
    }

    const Method* check_finished_{};
    const Method* check_has_finished_{};
    const Method* check_all_rewards_{};
    bool resolved_{};
};

}  // namespace apbridge
