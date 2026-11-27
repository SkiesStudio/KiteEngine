#pragma once

#include <Axle/ParticleEffectDefinition.hpp>
#include <Axle/ParticleSystem.hpp>
#include <Axle/SceneData.hpp>
#include <Axle/Timestep.hpp>
#include <Axle/VFXBlackboard.hpp>
#include <Axle/VFXResourceCache.hpp>
#include <Axle/VFXRibbonBuilder.hpp>
#include <Axle/VFXSchemaTypes.hpp>
#include <Axle/VFXTransportController.hpp>

#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Axle {

    class PhysicsScene;
    class Texture2D;
    struct VFXComponent;
    struct CharacterVFXComponent;

    struct VFXRuntimeStats {
        uint64_t DroppedCollisionQueries = 0;
        uint64_t DroppedEvents = 0;
        uint64_t DroppedSpawns = 0;
        uint64_t CollisionEventsPublished = 0;
        uint64_t FinishedEventsPublished = 0;
    };

    struct VFXRuntimeEmitterStack {
        EmitterId Id;
        std::string Name = "Emitter";
        bool Enabled = true;
        bool Visible = true;
        bool TriggerOnly = false;
        VFXOutputKind OutputKind = VFXOutputKind::Billboard;
        std::string MeshRef;
        int32_t SortLayer = 0;
        int32_t SortOrder = 0;
        EmitterTransform LocalTransform;
        ParticleEmitterConfig Config;
        EmitterResources Resources;
        std::shared_ptr<ParticleSystem> System;
        VFXRibbonBuilder RibbonBuilder;
        uint64_t ObservedTeleportCount = 0;
        std::shared_ptr<Texture2D> Texture;
        std::shared_ptr<Texture2D> NormalMap;

        void SetDefinition(const EmitterDefinition& def);
        EmitterDefinition GetDefinition() const;
        void Initialize(uint32_t baseSeed = 1);
        EmitterTransform GetWorldTransform(const glm::vec3& pos = glm::vec3(0.0f),
                                           const glm::quat& rot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                                           const glm::vec3& scale = glm::vec3(1.0f)) const;
    };

    struct VFXRuntimeInstance {
        VFXInstanceHandle Handle;
        entt::entity OwnerEntity = entt::null;
        std::shared_ptr<const VFXAssetRecord> SharedRecord;
        ParticleEffectDefinition AuthoredDefinition;
        ParticleEffectDefinition EffectiveDefinition;
        VFXParameterOverrides ActiveParameterOverrides;
        VFXMaterialOverrides ActiveMaterialOverrides;
        VFXResolvedBlackboard ResolvedBlackboard;
        std::vector<VFXDiagnostic> OverrideDiagnostics;
        std::vector<VFXDiagnostic> RuntimeDiagnostics;
        VFXRuntimeStats Stats{};
        std::vector<uint32_t> OwnerIgnoreBodyRawIDs;
        uint32_t Seed = 1;
        bool Playing = true;
        bool IsCharacterEffect = false;
        bool FinishedEventEmitted = false;
        uint32_t PrevActiveParticleCount = 0;
        uint64_t LastPublishedCollisionCount = 0;
        glm::vec3 LastWorldPosition{ 0.0f };
        glm::quat LastWorldRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec3 LastWorldScale{ 1.0f };
        VFXTransportController Transport;
        std::vector<VFXRuntimeEmitterStack> Emitters;
    };

    class SceneVFXSystem {
    public:
        SceneVFXSystem() = default;
        ~SceneVFXSystem() = default;

        SceneVFXSystem(const SceneVFXSystem&) = delete;
        SceneVFXSystem& operator=(const SceneVFXSystem&) = delete;

        void SetResourceCache(VFXResourceCache* cache) { m_ResourceCache = cache ? cache : &VFXResourceCache::GetShared(); }
        VFXResourceCache& GetResourceCache() const { return *(m_ResourceCache ? m_ResourceCache : &VFXResourceCache::GetShared()); }

        // Scene lifecycle
        void OnRuntimeStart(SceneData& scene, PhysicsScene* physicsScene);
        void OnRuntimeStop(SceneData& scene);
        void Clear();
        void TeardownEntity(SceneData& scene, entt::entity entity);

        // Fixed-tick simulation (called inside ExecuteAnimationVFXPhase after BoneSocket resolution) & Edit preview
        void TickFixed(SceneData& scene, Timestep fixedDt, PhysicsScene* physicsScene);
        void TickEditPreview(SceneData& scene, Timestep dt, PhysicsScene* physicsScene);

        // Instance management (generation-safe)
        VFXInstanceHandle EnsureInstance(SceneData& scene, entt::entity entity, PhysicsScene* physicsScene = nullptr);
        VFXInstanceHandle RebuildInstance(SceneData& scene, entt::entity entity, PhysicsScene* physicsScene = nullptr);
        void EnsureCharacterInstances(SceneData& scene, entt::entity entity, PhysicsScene* physicsScene = nullptr);

        VFXRuntimeInstance* GetInstance(VFXInstanceHandle handle);
        const VFXRuntimeInstance* GetInstance(VFXInstanceHandle handle) const;
        VFXRuntimeInstance* GetEntityInstance(SceneData& scene, entt::entity entity);
        const VFXRuntimeInstance* GetEntityInstance(const SceneData& scene, entt::entity entity) const;

        // Playback / transport
        void Play(VFXInstanceHandle handle);
        void Pause(VFXInstanceHandle handle);
        void Resume(VFXInstanceHandle handle);
        void Stop(VFXInstanceHandle handle);
        void StopEmitting(VFXInstanceHandle handle);
        void StopAndClear(VFXInstanceHandle handle);
        void Restart(VFXInstanceHandle handle, PhysicsScene* physicsScene = nullptr);
        void Reset(VFXInstanceHandle handle);
        void Seek(VFXInstanceHandle handle, float targetTimeSeconds, PhysicsScene* physicsScene = nullptr);
        uint32_t PumpSeek(VFXInstanceHandle handle, PhysicsScene* physicsScene = nullptr);
        bool IsSeekPending(VFXInstanceHandle handle) const;
        VFXPlaybackState GetPlaybackState(VFXInstanceHandle handle) const;
        uint64_t GetSimulationTick(VFXInstanceHandle handle) const;
        void NotifyTeleportCut(VFXInstanceHandle handle);
        void EmitBurst(VFXInstanceHandle handle,
                       uint32_t count,
                       const glm::vec3& worldPos = glm::vec3(0.0f),
                       const glm::quat& worldRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        void UpdateSingleInstance(VFXInstanceHandle handle,
                                  float dt,
                                  const glm::vec3& worldPos = glm::vec3(0.0f),
                                  const glm::quat& worldRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                                  const glm::vec3& worldScale = glm::vec3(1.0f));

        // Queries & Collision / Event Budgets (M20-04)
        uint32_t GetActiveParticleCount(VFXInstanceHandle handle) const;
        uint32_t GetCharacterActiveParticleCount(const CharacterVFXComponent& cvfx) const;
        uint32_t GetTotalActiveParticleCount() const;
        const std::vector<VFXRuntimeInstance>& GetInstances() const { return m_Instances; }
        void SetMaxSceneCollisionQueriesPerTick(uint32_t maxQueries) { m_MaxSceneCollisionQueriesPerTick = maxQueries; }
        uint32_t GetMaxSceneCollisionQueriesPerTick() const { return m_MaxSceneCollisionQueriesPerTick; }
        uint64_t GetDroppedCollisionQueryCount() const { return m_DroppedCollisionQueries; }
        uint64_t GetDroppedEventCount() const;
        uint64_t GetDroppedSpawnCount() const;
        VFXRuntimeStats GetInstanceStats(VFXInstanceHandle handle) const;

        // Hot-reload (retains previous valid generation if reload fails)
        bool ReloadAsset(SceneData& scene,
                         UUID assetUUID,
                         const std::string& assetPath,
                         std::vector<VFXDiagnostic>* outDiagnostics = nullptr);

        // Typed Blackboard Parameter Overrides (live without restarting simulation or mutating shared asset)
        bool SetParameterOverride(SceneData& scene,
                                  entt::entity entity,
                                  const std::string& paramId,
                                  const VFXTypedValue& value,
                                  std::vector<VFXDiagnostic>* outDiagnostics = nullptr);
        bool ResetParameterOverride(SceneData& scene, entt::entity entity, const std::string& paramId);
        void ResetAllParameterOverrides(SceneData& scene, entt::entity entity);

        bool SetInstanceParameter(VFXInstanceHandle handle,
                                  const std::string& paramId,
                                  const VFXTypedValue& value,
                                  std::vector<VFXDiagnostic>* outDiagnostics = nullptr);
        bool ResetInstanceParameter(VFXInstanceHandle handle, const std::string& paramId);
        bool GetEffectiveParameter(VFXInstanceHandle handle, const std::string& paramId, VFXTypedValue& outValue) const;

        // Helper for intra-effect sub-emitter routing
        static void DispatchEffectEvents(std::vector<VFXRuntimeEmitterStack>& stacks,
                                         uint32_t maxEventsPerTick = 500,
                                         uint32_t maxSpawnsPerTick = 2000,
                                         uint64_t* outDroppedEvents = nullptr,
                                         uint64_t* outDroppedSpawns = nullptr);

    private:
        VFXInstanceHandle AllocateSlot(entt::entity owner,
                                       const ParticleEffectDefinition& def,
                                       std::shared_ptr<const VFXAssetRecord> sharedRecord,
                                       uint32_t seedOverride,
                                       bool startPlaying,
                                       bool isCharacterEffect,
                                       const VFXParameterOverrides& paramOverrides,
                                       const VFXMaterialOverrides& materialOverrides,
                                       PhysicsScene* physicsScene);
        bool ApplyOverridesInPlace(VFXRuntimeInstance& inst,
                                   const VFXParameterOverrides& paramOverrides,
                                   const VFXMaterialOverrides& materialOverrides,
                                   std::vector<VFXDiagnostic>* outDiagnostics);
        void DestroySlot(VFXInstanceHandle handle);
        VFXInstanceHandle CreateStandaloneDefinitionInstance(entt::entity owner,
                                                             UUID assetUUID,
                                                             const std::string& assetPath,
                                                             const ParticleEffectDefinition& fallbackDef,
                                                             PhysicsScene* physicsScene);
        void BindPhysicsSceneToInstance(VFXRuntimeInstance& inst,
                                        PhysicsScene* physicsScene,
                                        const SceneData* scene = nullptr);
        void StepInstance(VFXRuntimeInstance& inst,
                          float dt,
                          PhysicsScene* physicsScene,
                          bool suppressExternalCallbacks = false,
                          const SceneData* scene = nullptr,
                          uint32_t* sceneQueryBudgetRemaining = nullptr);
        VFXTransportHooks MakeTransportHooks(VFXRuntimeInstance& inst, PhysicsScene* physicsScene);
        void PrewarmInstance(VFXRuntimeInstance& inst, PhysicsScene* physicsScene);

        VFXResourceCache* m_ResourceCache = &VFXResourceCache::GetShared();
        std::vector<VFXRuntimeInstance> m_Instances;
        std::vector<uint32_t> m_FreeSlots;
        uint32_t m_NextGeneration = 1;
        uint32_t m_MaxSceneCollisionQueriesPerTick = 2048;
        uint64_t m_DroppedCollisionQueries = 0;
    };

} // namespace Axle
