#pragma once
#include <Kite/Types.hpp>
#include <Kite/Timestep.hpp>
#include <entt/entt.hpp>

namespace Kite {

    class SceneData;

    class SceneScriptBridge {
    public:
        // Instantiate and initialize native scripts for runtime execution
        static void OnRuntimeStart(SceneData& scene);

        // Execute frame updates for native scripts
        static void OnUpdate(SceneData& scene, Timestep ts);

        // Execute fixed simulation tick updates for native scripts (OnFixedUpdate)
        static void OnFixedUpdate(SceneData& scene, Timestep ts);

        // Execute late presentation updates for native scripts (OnLateUpdate)
        static void OnLateUpdate(SceneData& scene, Timestep ts);

        static u64 GetSlotOrderRebuildCount(const SceneData& scene);
        static u64 GetFullSlotScanCount(const SceneData& scene);
        static void OnEntityDormancyChanged(SceneData& scene, entt::entity entityID, bool dormant);
        static void MarkEntityDirty(SceneData& scene, entt::entity entityID);
        static void SetDirectSlotAuditMode(SceneData& scene, bool enabled);

        // Teardown and destroy all active native script instances
        static void OnRuntimeStop(SceneData& scene);

        // Hot-reload preservation and sync
        static void OnPreScriptReload(SceneData& scene);
        static void OnPostScriptReload(SceneData& scene, bool isRuntimeActive);

        // Clean up single entity script on destruction
        static void TeardownEntityScript(SceneData& scene, entt::entity entityID);

        // Synchronize entity active state with script lifecycle (OnEnable/OnDisable/lazy OnCreate)
        static void SyncEntityState(SceneData& scene, entt::entity entityID);
    };

}
