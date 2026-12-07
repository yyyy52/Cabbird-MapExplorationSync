#pragma once

#include "cabbird/sdk/il2cpp.hpp"

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace apbridge {

using Runtime = cabbird::sdk::il2cpp::Context;
using Object = CabbirdIl2CppObjectV1;
using Method = CabbirdMethodInfoV1;
using Field = CabbirdFieldInfoV1;

enum class Completion {
    Complete,
    Incomplete,
    Unknown,
    Unavailable,
};

// Why ServerMap returned NoData for a point.  This mirrors the built-in
// Collectibles plugin: ServerMap is still the completion source; the extra
// checks only explain whether the object belongs to the current map at all.
enum class UnknownReason {
    None,
    NoServerRecord,
    NotActive,
    NoMapRow,
    NotInCollection,
    Unavailable,
};

enum class SceneStatus {
    Ready,
    Waiting,
    Failed,
};

struct Scene {
    Object* world{};
    Object* map{};
    Object* server{};
    Object* local{};
};

class WorldProbe {
public:
    // Called on the Game thread, once per scan.  All identities are resolved
    // by managed name/type, so no game RVA or field offset is embedded here.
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
            if (actual_static != is_static) {
                error = std::string("Method static flag mismatch: ") + ns + "." + cls + "." + name;
                return nullptr;
            }
            if (runtime.TypeName(api.il2cpp_method_get_return_type(found)) != result) {
                error = std::string("Method return type mismatch: ") + ns + "." + cls + "." + name;
                return nullptr;
            }
            return found;
        };

        get_instance_ = method("Lens.Gameplay.Modules.Azur", "AzurWorld", "get_Instance",
            "Lens.Gameplay.Modules.Azur.AzurWorld", true, {});
        get_world_id_ = method("Lens.Gameplay.Modules.Azur", "AzurWorld", "get_CurWorldId",
            "System.Int32", false, {});
        get_scene_ = method("Lens.Gameplay.Modules.Azur", "AzurWorld", "get_service",
            "Azur.Gameplay.World.Service.SceneService", true, {});
        is_prepared_ = method("Azur.Gameplay.World.Service.Map", "MapService", "get_IsScenePrepared",
            "System.Boolean", false, {});
        get_completion_ = method("Azur.Gameplay.World.Service.Map", "ServerMap",
            "GetObjectServerCompleteState",
            "Azur.Gameplay.World.Service.Map.EObjectServerCompleteState", false,
            {"System.Int32"});
        if (!get_instance_ || !get_world_id_ || !get_scene_ || !is_prepared_ || !get_completion_) return false;

        // Optional diagnostics used only to label Unknown.  A missing optional
        // method must not disable the core completion scan.
        const auto optional_method = [&](const char* ns, const char* cls, const char* name,
                                         const char* result, bool is_static,
                                         std::initializer_list<const char*> parameters) -> const Method* {
            auto* klass = runtime.FindClassAnyImage(ns, cls);
            if (!klass) return nullptr;
            const auto* found = runtime.FindMethodBySignature(klass, name, parameters);
            if (!found) return nullptr;
            const auto& api = runtime.Functions();
            std::uint32_t implementation{};
            if (((api.il2cpp_method_get_flags(found, &implementation) & 0x10u) != 0) != is_static)
                return nullptr;
            if (runtime.TypeName(api.il2cpp_method_get_return_type(found)) != result) return nullptr;
            return found;
        };
        map_row_ = optional_method("Azur.Gameplay.Table", "TDWorldmapTable", "GetData",
            "Azur.Gameplay.Table.TDWorldmap", true, {"System.Int32", "System.Int32"});
        map_spawner_ = optional_method("Azur.Gameplay.Table", "TDWorldmap", "get_spawnerId",
            "System.Int32", false, {});
        is_object_active_ = optional_method("Azur.Gameplay.World.Service.Map", "MapService",
            "IsObjectActive", "System.Boolean", false, {"System.Int32"});
        request_object_info_ = optional_method("Azur.Gameplay.World.Service.Map", "ServerMap",
            "RequestObjectInfoIfNeeded", "System.Boolean", false, {"System.Int32"});
        have_server_data_ = optional_method("Azur.Gameplay.World.Service.Map", "ServerMap",
            "HaveServerData", "System.Boolean", false, {"System.Int32"});
        get_objects_by_type_ = optional_method("Azur.Gameplay.World.Service.Map", "LocalMap",
            "GetObjectsIdByType", "System.Collections.Generic.List<System.Int32>", false,
            {"Lens.Gameplay.Modules.Azur.EWorldObjectType"});
        BindLocalObjectTypes(runtime);

        if (!BindField(runtime, "Azur.Gameplay.World.Service", "SceneService", "map",
                       "Azur.Gameplay.World.Service.Map.MapService", scene_map_, error)) return false;
        if (!BindField(runtime, "Azur.Gameplay.World.Service.Map", "MapService", "m_Server",
                       "Azur.Gameplay.World.Service.Map.ServerMap", map_server_, error)) return false;
        std::string local_error;
        static_cast<void>(BindField(runtime, "Azur.Gameplay.World.Service.Map", "MapService", "m_Local",
                       "Azur.Gameplay.World.Service.Map.LocalMap", map_local_, local_error));
        std::string cache_error;
        static_cast<void>(BindField(runtime, "Azur.Gameplay.World.Service.Map", "LocalMap", "m_CacheMapId",
                       "System.Int32", local_cache_map_id_, cache_error));
        if (!BindEnum(runtime, "Complete", complete_, error) ||
            !BindEnum(runtime, "UnComplete", incomplete_, error) ||
            !BindEnum(runtime, "NoData", no_data_, error)) return false;
        resolved_ = true;
        return true;
    }

    bool Resolved() const noexcept { return resolved_; }

    bool CurrentWorld(const Runtime& runtime, std::int32_t& world_id, std::string& error) const {
        Scene scene;
        if (!World(runtime, scene, error)) return false;
        return Value(runtime, get_world_id_, scene.world, nullptr, world_id) ||
            (error = "AzurWorld.get_CurWorldId failed", false);
    }

    SceneStatus SceneState(const Runtime& runtime, Scene& scene, std::string& error) const {
        Object* service{};
        if (!World(runtime, scene, error)) return SceneStatus::Failed;
        if (!Reference(runtime, get_scene_, nullptr, nullptr, service) || !service) {
            error = "AzurWorld.get_service failed";
            return SceneStatus::Failed;
        }
        Object* map{};
        runtime.Functions().il2cpp_field_get_value(service, scene_map_, &map);
        if (!map) {
            error = "SceneService.map is null";
            return SceneStatus::Waiting;
        }
        bool prepared{};
        if (!Value(runtime, is_prepared_, map, nullptr, prepared)) {
            error = "MapService.get_IsScenePrepared failed";
            return SceneStatus::Failed;
        }
        if (!prepared) {
            error = "World map is not prepared";
            return SceneStatus::Waiting;
        }
        Object* server{};
        runtime.Functions().il2cpp_field_get_value(map, map_server_, &server);
        if (!server) {
            error = "MapService.m_Server is null";
            return SceneStatus::Waiting;
        }
        scene.map = map;
        scene.server = server;
        if (map_local_)
            runtime.Functions().il2cpp_field_get_value(map, map_local_, &scene.local);
        return SceneStatus::Ready;
    }

    Completion Query(const Runtime& runtime, Object* server, std::int32_t map_id, std::string& error) const {
        if (!server) {
            error = "ServerMap is null";
            return Completion::Unavailable;
        }
        std::int32_t value{};
        void* args[]{&map_id};
        if (!Value(runtime, get_completion_, server, args, value)) {
            error = "ServerMap.GetObjectServerCompleteState failed";
            return Completion::Unavailable;
        }
        if (value == complete_) return Completion::Complete;
        if (value == incomplete_) return Completion::Incomplete;
        if (value == no_data_) return Completion::Unknown;
        return Completion::Unknown;
    }

    bool RequestServerData(const Runtime& runtime, Object* server, std::int32_t map_id) const {
        if (!request_object_info_ || !server) return false;
        bool requested{};
        void* args[]{&map_id};
        return Value(runtime, request_object_info_, server, args, requested) && requested;
    }

    bool HasServerData(const Runtime& runtime, Object* server, std::int32_t map_id) const {
        if (!have_server_data_ || !server) return false;
        bool present{};
        void* args[]{&map_id};
        return Value(runtime, have_server_data_, server, args, present) && present;
    }

    // Called only after Query() returned Unknown.  This does not change the
    // completion result or export decision; it only separates "the object is
    // not part of this map" from "the object exists but has no server state".
    UnknownReason ClassifyUnknown(const Runtime& runtime, const Scene& scene,
                                  std::int32_t map_id, std::int32_t world_id,
                                  const std::map<std::int32_t, std::string>* local_types = nullptr,
                                  std::int32_t* spawner_id = nullptr) const {
        if (spawner_id) *spawner_id = 0;
        if (!scene.map) return UnknownReason::Unavailable;
        bool checked = false;
        if (map_row_) {
            checked = true;
            Object* row{};
            void* args[]{&map_id, &world_id};
            if (!runtime.Invoke(map_row_, nullptr, args, &row))
                return UnknownReason::Unavailable;
            if (!row) return UnknownReason::NoMapRow;
            if (spawner_id && map_spawner_) {
                std::int32_t value{};
                if (Value(runtime, map_spawner_, row, nullptr, value)) *spawner_id = value;
            }
        }
        if (is_object_active_) {
            checked = true;
            bool active{};
            void* args[]{&map_id};
            if (Value(runtime, is_object_active_, scene.map, args, active) && !active)
                return UnknownReason::NotActive;
        }
        if (local_types && !local_types->empty() &&
            local_types->find(map_id) == local_types->end())
            return UnknownReason::NotInCollection;
        return checked ? UnknownReason::NoServerRecord : UnknownReason::Unavailable;
    }

    // Mirrors the built-in Collectibles plugin's enumeration: only object IDs
    // present in LocalMap matter for collection semantics.  This index is used
    // solely to label Unknown, never to declare a point complete.
    bool LocalMapId(const Runtime& runtime, const Scene& scene, std::int32_t& map_id) const {
        if (!map_local_ || !local_cache_map_id_ || !scene.map) return false;
        Object* local = scene.local;
        if (!local) runtime.Functions().il2cpp_field_get_value(scene.map, map_local_, &local);
        if (!local) return false;
        runtime.Functions().il2cpp_field_get_value(local, local_cache_map_id_, &map_id);
        return true;
    }

    bool BuildLocalObjectIndex(const Runtime& runtime, const Scene& scene,
                               std::map<std::int32_t, std::string>& out,
                               std::string& error) const {
        out.clear();
        error.clear();
        if (!get_objects_by_type_ || !scene.local) {
            error = "LocalMap.GetObjectsIdByType unavailable";
            return false;
        }
        bool any = false;
        for (const auto& [name, value] : local_object_types_) {
            Object* list{};
            std::int32_t type = value;
            void* args[]{&type};
            if (!runtime.Invoke(get_objects_by_type_, scene.local, args, &list) || !list)
                continue;
            const auto& api = runtime.Functions();
            auto* klass = api.il2cpp_object_get_class(list);
            const auto* count_method = runtime.FindMethodBySignature(klass, "get_Count", {});
            const auto* item_method = runtime.FindMethodBySignature(klass, "get_Item", {"System.Int32"});
            std::int32_t count{};
            if (!count_method || !item_method ||
                !Value(runtime, count_method, list, nullptr, count) || count < 0 || count > 200000)
                continue;
            any = true;
            for (std::int32_t index = 0; index < count; ++index) {
                std::int32_t id{};
                void* item_args[]{&index};
                if (Value(runtime, item_method, list, item_args, id) && id > 0)
                    out.emplace(id, name);
            }
        }
        if (!any) error = "LocalMap collection object list is empty or unreadable";
        return any;
    }

private:
    void BindLocalObjectTypes(const Runtime& runtime) {
        auto* klass = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "EWorldObjectType");
        if (!klass) return;
        const auto& api = runtime.Functions();
        for (const auto* name : {"Item", "BreakableItem", "PlayableBreakableItem", "Oculus",
                                 "KiboEgg", "Chest", "ChestWooden", "ChestSilver",
                                 "ChestIron", "ChestGold", "PuzzleChestItem"}) {
            auto* field = runtime.FindField(klass, name);
            if (!field || (api.il2cpp_field_get_flags(field) & 0x40u) == 0 ||
                runtime.TypeName(api.il2cpp_field_get_type(field)) !=
                    "Lens.Gameplay.Modules.Azur.EWorldObjectType")
                continue;
            std::int32_t value{};
            api.il2cpp_field_static_get_value(field, &value);
            local_object_types_.emplace_back(name, value);
        }
    }

    static bool BindField(const Runtime& runtime, const char* ns, const char* cls, const char* name,
                          const char* type, Field*& out, std::string& error) {
        auto* klass = runtime.FindClassAnyImage(ns, cls);
        auto* field = klass ? runtime.FindField(klass, name) : nullptr;
        if (!field) {
            error = std::string("Field not found: ") + ns + "." + cls + "." + name;
            return false;
        }
        const auto& api = runtime.Functions();
        if (runtime.TypeName(api.il2cpp_field_get_type(field)) != type) {
            error = std::string("Field type mismatch: ") + ns + "." + cls + "." + name;
            return false;
        }
        out = field;
        return true;
    }

    bool BindEnum(const Runtime& runtime, const char* name, std::int32_t& out, std::string& error) const {
        auto* klass = runtime.FindClassAnyImage("Azur.Gameplay.World.Service.Map",
                                                "EObjectServerCompleteState");
        auto* field = klass ? runtime.FindField(klass, name) : nullptr;
        const auto& api = runtime.Functions();
        if (!field || (api.il2cpp_field_get_flags(field) & 0x40u) == 0 ||
            runtime.TypeName(api.il2cpp_field_get_type(field)) !=
                "Azur.Gameplay.World.Service.Map.EObjectServerCompleteState") {
            error = std::string("EObjectServerCompleteState.") + name + " unavailable";
            return false;
        }
        api.il2cpp_field_static_get_value(field, &out);
        return true;
    }

    bool World(const Runtime& runtime, Scene& scene, std::string& error) const {
        if (!Reference(runtime, get_instance_, nullptr, nullptr, scene.world) || !scene.world) {
            error = "AzurWorld.get_Instance failed";
            return false;
        }
        return true;
    }

    static bool Reference(const Runtime& runtime, const Method* method, Object* object,
                          void** arguments, Object*& out) {
        out = nullptr;
        if (!method || !runtime.Invoke(method, object, arguments, &out)) return false;
        return out != nullptr;
    }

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

    const Method* get_instance_{};
    const Method* get_world_id_{};
    const Method* get_scene_{};
    const Method* is_prepared_{};
    const Method* get_completion_{};
    const Method* map_row_{};
    const Method* map_spawner_{};
    const Method* is_object_active_{};
    const Method* request_object_info_{};
    const Method* have_server_data_{};
    const Method* get_objects_by_type_{};
    Field* scene_map_{};
    Field* map_server_{};
    Field* map_local_{};
    Field* local_cache_map_id_{};
    std::vector<std::pair<std::string, std::int32_t>> local_object_types_;
    std::int32_t complete_{};
    std::int32_t incomplete_{};
    std::int32_t no_data_{};
    bool resolved_{};
};

}  // namespace apbridge
