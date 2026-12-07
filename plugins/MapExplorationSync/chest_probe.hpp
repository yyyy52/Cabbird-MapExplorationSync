#pragma once

#include "world_probe.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

namespace apbridge {

using Class = CabbirdIl2CppClassV1;

struct Vector3 { float x{}, y{}, z{}; };

struct ChestObject {
    std::int32_t map_id{};
    std::array<float, 3> position{};
};

// Enumerates the game's loaded WorldInteractObject registry and keeps only
// interactions whose action class is one of the native chest actions.  The
// registry is the same source Cabbird's Collectibles plugin uses for dynamic
// and child chests.
class ChestProbe {
public:
    bool Resolve(const Runtime& runtime, std::string& error) {
        if (resolved_) return true;
        auto method = [&](const char* ns, const char* cls, const char* name,
                          const char* result, bool is_static,
                          std::initializer_list<const char*> parameters) -> const Method* {
            auto* klass = runtime.FindClassAnyImage(ns, cls);
            if (!klass) {
                error = std::string("Type not found: ") + ns + "." + cls;
                return nullptr;
            }
            const auto* found = runtime.FindMethodBySignature(klass, name, parameters);
            if (!found) {
                error = std::string("Method not found: ") + ns + "." + cls + "." + name;
                return nullptr;
            }
            const auto& api = runtime.Functions();
            std::uint32_t implementation{};
            const bool actual_static = (api.il2cpp_method_get_flags(found, &implementation) & 0x10u) != 0;
            if (actual_static != is_static ||
                runtime.TypeName(api.il2cpp_method_get_return_type(found)) != result) {
                error = std::string("Method signature mismatch: ") + ns + "." + cls + "." + name;
                return nullptr;
            }
            return found;
        };

        get_manager_ = method("Lens.Gameplay.Modules.Azur", "AzurWorld", "get_InteractMgr",
            "Azur.Gameplay.World.WorldInteract.WorldInteractManager", true, {});
        // The ValueCollection type is nested/private; resolve get_Values,
        // get_Count and CopyTo from the live values object at scan time.
        get_action_ = method("Azur.Gameplay.World.WorldInteract", "WorldInteractObject", "GetAction",
            "Azur.Gameplay.World.WorldInteract.WorldInteractActionBase", false, {});
        get_host_ = method("Azur.Gameplay.World.WorldInteract", "WorldInteractObject", "get_Host",
            "Azur.Gameplay.World.WorldInteract.WorldInteractHost", false, {});
        get_entity_ = method("Azur.Gameplay.World.WorldInteract", "WorldInteractHost", "GetWorldEntity",
            "Lens.Gameplay.Modules.BigWorld.WorldEntity", false, {});
        get_guid_ = method("Lens.Gameplay.Modules.BigWorld", "WorldEntity", "GetWorldGuid",
            "System.Int32", false, {});
        get_position_ = method("Azur.Gameplay.World.WorldInteract", "WorldInteractHost", "GetWorldPosition",
            "UnityEngine.Vector3", false, {});
        create_array_ = method("System", "Array", "CreateInstance", "System.Array", true,
            {"System.Type", "System.Int32"});
        if (!get_manager_ || !get_action_ || !get_host_ || !get_entity_ || !get_guid_ ||
            !get_position_ || !create_array_) return false;

        if (!BindField(runtime, "Azur.Gameplay.World.WorldInteract", "WorldInteractManager",
                       "m_AllWorldInteracts",
                       "System.Collections.Generic.Dictionary<System.Int32,Azur.Gameplay.World.WorldInteract.WorldInteractObject>",
                       interactions_, error)) return false;
        object_class_ = runtime.FindClassAnyImage("Azur.Gameplay.World.WorldInteract", "WorldInteractObject");
        if (!object_class_) {
            error = "WorldInteractObject type not found";
            return false;
        }
        const auto& api = runtime.Functions();
        object_type_ = api.il2cpp_type_get_object(api.il2cpp_class_get_type(object_class_));
        if (!object_type_) {
            error = "Cannot get WorldInteractObject type object";
            return false;
        }
        default_action_ = runtime.FindClassAnyImage("Azur.Gameplay.World.WorldInteract", "DefaultWorldInteractAction");
        direct_action_ = runtime.FindClassAnyImage("Azur.Gameplay.World.WorldInteract", "DirectSendMessageAction");
        set_action_ = runtime.FindClassAnyImage("Azur.Gameplay.World.WorldInteract", "SetWorldObjComplete");
        if (!default_action_ || !direct_action_ || !set_action_) {
            error = "Chest interaction action types not found";
            return false;
        }
        resolved_ = true;
        return true;
    }

    bool Enumerate(const Runtime& runtime, std::vector<ChestObject>& out, std::string& error,
                   std::size_t* raw_count = nullptr) const {
        out.clear();
        if (raw_count) *raw_count = 0;
        Object* manager{};
        if (!Reference(runtime, get_manager_, nullptr, nullptr, manager) || !manager) {
            error = "WorldInteractManager unavailable";
            return false;
        }
        Object* dictionary{};
        runtime.Functions().il2cpp_field_get_value(manager, interactions_, &dictionary);
        if (!dictionary) {
            error = "WorldInteractManager.m_AllWorldInteracts is null";
            return false;
        }
        auto* get_values = runtime.FindMethodBySignature(
            runtime.Functions().il2cpp_object_get_class(dictionary), "get_Values", {});
        if (!get_values) {
            error = "Dictionary.get_Values unavailable";
            return false;
        }
        Object* values{};
        if (!runtime.Invoke(get_values, dictionary, nullptr, &values) || !values) {
            error = "Dictionary.get_Values failed";
            return false;
        }
        const auto* get_count = runtime.FindMethodBySignature(
            runtime.Functions().il2cpp_object_get_class(values), "get_Count", {});
        std::int32_t count{};
        if (!get_count || !Value(runtime, get_count, values, nullptr, count) || count < 0 || count > 8192) {
            error = "WorldInteract values.get_Count unavailable";
            return false;
        }
        if (raw_count) *raw_count = static_cast<std::size_t>(count);
        if (count == 0) return true;
        Object* snapshot{};
        void* create_args[]{object_type_, &count};
        if (!runtime.Invoke(create_array_, nullptr, create_args, &snapshot) || !snapshot) {
            error = "WorldInteractObject[] allocation failed";
            return false;
        }
        auto* copy_to = runtime.FindMethodBySignature(
            runtime.Functions().il2cpp_object_get_class(values), "CopyTo",
            {"Azur.Gameplay.World.WorldInteract.WorldInteractObject[]", "System.Int32"});
        if (!copy_to) {
            error = "WorldInteract values.CopyTo unavailable";
            return false;
        }
        std::int32_t index{};
        Object* ignored{};
        void* copy_args[]{snapshot, &index};
        if (!runtime.Invoke(copy_to, values, copy_args, &ignored)) {
            error = "WorldInteract values.CopyTo failed";
            return false;
        }
        const auto& api = runtime.Functions();
        const auto length = api.il2cpp_array_length(snapshot);
        for (std::uint32_t i = 0; i < length; ++i) {
            Object* interaction{};
            if (!runtime.ArrayReferenceAt(snapshot, i, &interaction) || !interaction) continue;
            Object* action{};
            if (!runtime.Invoke(get_action_, interaction, nullptr, &action) || !action) continue;
            auto* action_class = api.il2cpp_object_get_class(action);
            const bool chest_action = action_class == default_action_ ||
                action_class == direct_action_ || action_class == set_action_ ||
                (default_action_ && api.il2cpp_class_is_assignable_from(default_action_, action_class)) ||
                (direct_action_ && api.il2cpp_class_is_assignable_from(direct_action_, action_class)) ||
                (set_action_ && api.il2cpp_class_is_assignable_from(set_action_, action_class));
            if (!chest_action) continue;
            Object* host{};
            if (!runtime.Invoke(get_host_, interaction, nullptr, &host) || !host) continue;
            Object* entity{};
            if (!runtime.Invoke(get_entity_, host, nullptr, &entity) || !entity) continue;
            std::int32_t map_id{};
            if (!Value(runtime, get_guid_, entity, nullptr, map_id) || map_id <= 0) continue;
            Vector3 position{};
            if (!Value(runtime, get_position_, host, nullptr, position)) continue;
            if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z) ||
                std::abs(position.x) > 1e6f || std::abs(position.y) > 1e6f || std::abs(position.z) > 1e6f)
                continue;
            out.push_back({map_id, {position.x, position.y, position.z}});
        }
        return true;
    }

private:
    template <class T>
    static bool Value(const Runtime& runtime, const Method* method, Object* object,
                      void** arguments, T& out) {
        Object* result{};
        if (!method || !runtime.Invoke(method, object, arguments, &result) || !result) return false;
        const auto* storage = runtime.Functions().il2cpp_object_unbox(result);
        if (!storage) return false;
        std::memcpy(&out, storage, sizeof(out));
        return true;
    }

    static bool Reference(const Runtime& runtime, const Method* method, Object* object,
                          void** arguments, Object*& out) {
        out = nullptr;
        if (!method || !runtime.Invoke(method, object, arguments, &out)) return false;
        return out != nullptr;
    }

    static bool BindField(const Runtime& runtime, const char* ns, const char* cls, const char* name,
                          const char* type, Field*& out, std::string& error) {
        auto* klass = runtime.FindClassAnyImage(ns, cls);
        auto* field = klass ? runtime.FindField(klass, name) : nullptr;
        if (!field) {
            error = std::string("Field not found: ") + ns + "." + cls + "." + name;
            return false;
        }
        if (runtime.TypeName(runtime.Functions().il2cpp_field_get_type(field)) != type) {
            error = std::string("Field type mismatch: ") + ns + "." + cls + "." + name;
            return false;
        }
        out = field;
        return true;
    }

    const Method* get_manager_{};
    const Method* get_action_{};
    const Method* get_host_{};
    const Method* get_entity_{};
    const Method* get_guid_{};
    const Method* get_position_{};
    const Method* create_array_{};
    Field* interactions_{};
    Class* object_class_{};
    Object* object_type_{};
    Class* default_action_{};
    Class* direct_action_{};
    Class* set_action_{};
    bool resolved_{};
};

}  // namespace apbridge
