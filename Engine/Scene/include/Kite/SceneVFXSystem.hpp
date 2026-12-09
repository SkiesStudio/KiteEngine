#pragma once
#include <Kite/Export.hpp>

#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/ParticleSystem.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/Timestep.hpp>
#include <Kite/VFXBlackboard.hpp>
#include <Kite/VFXBeamBuilder.hpp>
#include <Kite/VFXInstancePool.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/VFXResourceCache.hpp>
#include <Kite/VFXRibbonBuilder.hpp>
#include <Kite/VFXScalability.hpp>
#include <Kite/VFXSchemaTypes.hpp>
#include <Kite/VFXTransportController.hpp>
#include <Kite/VFXComponents.hpp>

#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite {

    class PhysicsScene;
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
        VFXExecutionRoute RequestedRoute = VFXExecutionRoute::Auto;
        VFXOutputKind OutputKind = VFXOutputKind::Billboard;
        std::string MeshRef;
        int32_t SortLayer = 0;
        int32_t SortOrder = 0;
        EmitterTransform LocalTransform;
        ParticleEmitterConfig Config;
        EmitterResources Resources;
        std::shared_ptr<ParticleSystem> System;
        VFXRibbonBuilder RibbonBuilder;
        VFXBeamBuilder BeamBuilder;
        uint64_t ObservedTeleportCount = 0;

        VFXExecutionRoute ResolvedRoute = VFXExecutionRoute::CPU;
        bool RouteFallbackUsed = false;
        std::string RouteDiagnosticCode;
        std::string RouteDiagnosticReason;
        uint64_t GpuPoolKey = 0ull;
        uint64_t GpuCustomShaderKey = 0ull;
        uint32_t GpuPoolCapacity = 0u;
        uint64_t GpuLogicalTickID = 0ull;
        uint64_t GpuConsumedTickID = 0ull;
        float GpuSimulationTime = 0.0f;
        float GpuCycleTime = 0.0f;
        float GpuPendingDeltaTime = 0.0f;
        float GpuEmissionAccumulator = 0.0f;
        uint32_t GpuPendingSpawns = 0u;
        bool GpuResetPending = true;
        bool GpuHasPrevWorldPos = false;
        glm::vec3 GpuPrevWorldPos{0.0f};
        glm::vec3 GpuLastExtractedPrevWorldPos{0.0f};
        glm::vec3 GpuEmitterWorldVelocity{0.0f};
        float GpuDistanceAccumulator = 0.0f;
        uint32_t GpuPendingDistanceSpawns = 0u;
        uint32_t GpuPendingPrewarmTicks = 0u;
        float GpuPrewarmStepDt = 1.0f / 60.0f;
        VFXEmitterGraph VisualGraph;
        std::vector<glm::vec4> GpuBridgePositionsAndScales;
        std::vector<glm::vec4> GpuBridgeVelocitiesAndSalts;
        std::vector<glm::vec4> GpuBridgeColors;

        KITE_API void SetDefinition(const EmitterDefinition& def);
        KITE_API EmitterDefinition GetDefinition() const;
        KITE_API void Initialize(uint32_t baseSeed = 1);
        KITE_API EmitterTransform GetWorldTransform(const glm::vec3& pos = glm::vec3(0.0f),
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
        VFXSignificanceDecision LastSignificance{};
        glm::vec3 WorldBoundsMin{ -2.0f };
        glm::vec3 WorldBoundsMax{ 2.0f };
        float MaxRenderDistance = 0.0f;
        int32_t Priority = 0;
        VFXOffscreenPolicy OffscreenPolicy = VFXOffscreenPolicy::PauseAndHold;
        bool IsPooledTransient = false;
        bool WasCulledOffscreen = false;
        bool HasSteppedOnce = false;
        uint32_t DecimationCounter = 0u;
        float AccumulatedDecimatedDt = 0.0f;
        uint64_t SpawnedThisTick = 0u;
        uint64_t CollisionQueriesUsedThisTick = 0u;
        uint64_t EventsDispatchedThisTick = 0u;
        VFXExecutionRoute RequestedRoute = VFXExecutionRoute::Auto;
        VFXExecutionRoute EffectiveRoute = VFXExecutionRoute::CPU;
        std::string FallbackOrFailureReason;
        PhysicsScene* BoundPhysicsScene = nullptr;
        uint64_t BoundIgnoreBodiesHash = 0ull;
        bool PhysicsBindingsDirty = true;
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
        KITE_API void OnRuntimeStart(SceneData& scene, PhysicsScene* physicsScene);
        KITE_API void OnRuntimeStop(SceneData& scene);
        KITE_API void Clear();
        KITE_API void TeardownEntity(SceneData& scene, entt::entity entity);

        // Fixed-tick simulation (called inside ExecuteAnimationVFXPhase after BoneSocket resolution) & Edit preview
        KITE_API void TickFixed(SceneData& scene, Timestep fixedDt, PhysicsScene* physicsScene);
        KITE_API void TickEditPreview(SceneData& scene, Timestep dt, PhysicsScene* physicsScene);

        // Instance management (generation-safe)
        KITE_API VFXInstanceHandle EnsureInstance(SceneData& scene, entt::entity entity, PhysicsScene* physicsScene = nullptr);
        KITE_API VFXInstanceHandle RebuildInstance(SceneData& scene, entt::entity entity, PhysicsScene* physicsScene = nullptr);
        KITE_API void EnsureCharacterInstances(SceneData& scene, entt::entity entity, PhysicsScene* physicsScene = nullptr);

        KITE_API VFXRuntimeInstance* GetInstance(VFXInstanceHandle handle);
        KITE_API const VFXRuntimeInstance* GetInstance(VFXInstanceHandle handle) const;
        KITE_API VFXRuntimeInstance* GetEntityInstance(SceneData& scene, entt::entity entity);
        KITE_API const VFXRuntimeInstance* GetEntityInstance(const SceneData& scene, entt::entity entity) const;

        // Playback / transport
        KITE_API void Play(VFXInstanceHandle handle);
        KITE_API void Pause(VFXInstanceHandle handle);
        KITE_API void Resume(VFXInstanceHandle handle);
        KITE_API void Stop(VFXInstanceHandle handle);
        KITE_API void StopEmitting(VFXInstanceHandle handle);
        KITE_API void StopAndClear(VFXInstanceHandle handle);
        void SetGpuSimulationAvailable(bool available) { m_GpuSimulationAvailable = available; }
        bool IsGpuSimulationAvailable() const { return m_GpuSimulationAvailable; }
        void SetAllowAutoGpuRoute(bool allow) { m_AllowAutoGpuRoute = allow; }
        bool GetAllowAutoGpuRoute() const { return m_AllowAutoGpuRoute; }
        void SetAutoGpuMinMaxParticles(uint32_t minParticles) { m_AutoGpuMinMaxParticles = minParticles; }
        uint32_t GetAutoGpuMinMaxParticles() const { return m_AutoGpuMinMaxParticles; }
        KITE_API void AcknowledgeGpuSimulatedTick(uint64_t poolKey, uint64_t logicalTickID);
        KITE_API void PublishGpuTelemetry(const std::vector<VFXGpuAsyncPoolTelemetry>& pools,
                                 double gpuSimUs,
                                 double gpuSortUs,
                                 double gpuRenderUs);
        KITE_API void Restart(VFXInstanceHandle handle, PhysicsScene* physicsScene = nullptr);
        KITE_API void Reset(VFXInstanceHandle handle);
        KITE_API void Seek(VFXInstanceHandle handle, float targetTimeSeconds, PhysicsScene* physicsScene = nullptr);
        KITE_API uint32_t PumpSeek(VFXInstanceHandle handle, PhysicsScene* physicsScene = nullptr);
        KITE_API bool IsSeekPending(VFXInstanceHandle handle) const;
        KITE_API VFXPlaybackState GetPlaybackState(VFXInstanceHandle handle) const;
        KITE_API uint64_t GetSimulationTick(VFXInstanceHandle handle) const;
        KITE_API void NotifyTeleportCut(VFXInstanceHandle handle);
        KITE_API void EmitBurst(VFXInstanceHandle handle,
                       uint32_t count,
                       const glm::vec3& worldPos = glm::vec3(0.0f),
                       const glm::quat& worldRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        KITE_API void UpdateSingleInstance(VFXInstanceHandle handle,
                                  float dt,
                                  const glm::vec3& worldPos = glm::vec3(0.0f),
                                  const glm::quat& worldRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                                  const glm::vec3& worldScale = glm::vec3(1.0f));

        // Queries & Collision / Event / Scalability Budgets & Telemetry (M20-04, M20-10)
        KITE_API uint32_t GetActiveParticleCount(VFXInstanceHandle handle) const;
        KITE_API uint32_t GetCharacterActiveParticleCount(const CharacterVFXComponent& cvfx) const;
        KITE_API uint32_t GetTotalActiveParticleCount() const;
        const std::vector<VFXRuntimeInstance>& GetInstances() const { return m_Instances; }
        const std::vector<VFXRuntimeInstance>& GetTransientInstances() const { return m_TransientInstances; }
        const VFXInstancePool& GetTransientPool() const { return m_TransientPool; }
        void SetMaxSceneCollisionQueriesPerTick(uint32_t maxQueries) {
            m_MaxSceneCollisionQueriesPerTick = maxQueries;
            m_Budget.MaxCollisionQueriesPerTick = maxQueries;
        }
        uint32_t GetMaxSceneCollisionQueriesPerTick() const { return m_MaxSceneCollisionQueriesPerTick; }
        uint64_t GetDroppedCollisionQueryCount() const { return m_DroppedCollisionQueries; }
        KITE_API uint64_t GetDroppedEventCount() const;
        KITE_API uint64_t GetDroppedSpawnCount() const;
        KITE_API VFXRuntimeStats GetInstanceStats(VFXInstanceHandle handle) const;

        KITE_API void SetBudget(const VFXSceneBudget& budget);
        const VFXSceneBudget& GetBudget() const { return m_Budget; }
        void SetSignificanceThresholds(const VFXSignificanceThresholds& thresholds) { m_SignificanceThresholds = thresholds; }
        const VFXSignificanceThresholds& GetSignificanceThresholds() const { return m_SignificanceThresholds; }
        void SetSignificanceObserver(const VFXSignificanceObserver& observer) {
            m_ManualObserver = observer;
            m_HasManualObserver = true;
        }
        void ClearSignificanceObserver() {
            m_ManualObserver = {};
            m_HasManualObserver = false;
        }
        const VFXRuntimeTelemetry& GetTelemetry() const { return m_Telemetry; }
        KITE_API VFXInstanceTelemetry GetInstanceTelemetry(VFXInstanceHandle handle) const;

        // Generation-safe Pooled Transient One-Shot Effects (M20-10.1)
        KITE_API VFXInstanceHandle SpawnTransientEffect(const ParticleEffectDefinition& def,
                                                 std::shared_ptr<const VFXAssetRecord> sharedRecord,
                                                 const glm::vec3& worldPos,
                                                 const glm::quat& worldRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                                                 const glm::vec3& worldScale = glm::vec3(1.0f),
                                                 int32_t priority = 0,
                                                 uint32_t seedOverride = 0,
                                                 PhysicsScene* physicsScene = nullptr,
                                                 uint64_t assetKeyOverride = 0);
        KITE_API VFXInstanceHandle SpawnTransientEffectByAsset(UUID assetUUID,
                                                        const std::string& assetPath,
                                                        const glm::vec3& worldPos,
                                                        const glm::quat& worldRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                                                        const glm::vec3& worldScale = glm::vec3(1.0f),
                                                        int32_t priority = 0,
                                                        uint32_t seedOverride = 0,
                                                        PhysicsScene* physicsScene = nullptr);
        KITE_API bool ReleaseTransientEffect(VFXInstanceHandle handle);

        // Hot-reload (retains previous valid generation if reload fails)
        KITE_API bool ReloadAsset(SceneData& scene,
                         UUID assetUUID,
                         const std::string& assetPath,
                         std::vector<VFXDiagnostic>* outDiagnostics = nullptr);

        // Typed Blackboard Parameter Overrides (live without restarting simulation or mutating shared asset)
        KITE_API bool SetParameterOverride(SceneData& scene,
                                  entt::entity entity,
                                  const std::string& paramId,
                                  const VFXTypedValue& value,
                                  std::vector<VFXDiagnostic>* outDiagnostics = nullptr);
        KITE_API bool ResetParameterOverride(SceneData& scene, entt::entity entity, const std::string& paramId);
        KITE_API void ResetAllParameterOverrides(SceneData& scene, entt::entity entity);

        KITE_API bool SetInstanceParameter(VFXInstanceHandle handle,
                                  const std::string& paramId,
                                  const VFXTypedValue& value,
                                  std::vector<VFXDiagnostic>* outDiagnostics = nullptr);
        KITE_API bool ResetInstanceParameter(VFXInstanceHandle handle, const std::string& paramId);
        KITE_API bool GetEffectiveParameter(VFXInstanceHandle handle, const std::string& paramId, VFXTypedValue& outValue) const;

        KITE_API uint32_t TriggerTerrainDeformDebrisBurst(
            const glm::vec3& worldPos,
            float radiusMeters,
            float depthMagnitude,
            float scorchOrMudFactor = 0.8f,
            PhysicsScene* physicsScene = nullptr);

        // Helper for intra-effect sub-emitter routing
        KITE_API static void DispatchEffectEvents(std::vector<VFXRuntimeEmitterStack>& stacks,
                                         uint32_t maxEventsPerTick = 500,
                                         uint32_t maxSpawnsPerTick = 2000,
                                         uint64_t* outDroppedEvents = nullptr,
                                         uint64_t* outDroppedSpawns = nullptr,
                                         uint64_t* outEventsDispatched = nullptr);

    private:
        KITE_API VFXInstanceHandle AllocateSlot(entt::entity owner,
                                       const ParticleEffectDefinition& def,
                                       std::shared_ptr<const VFXAssetRecord> sharedRecord,
                                       uint32_t seedOverride,
                                       bool startPlaying,
                                       bool isCharacterEffect,
                                       const VFXParameterOverrides& paramOverrides,
                                       const VFXMaterialOverrides& materialOverrides,
                                       PhysicsScene* physicsScene);
        KITE_API bool ApplyOverridesInPlace(VFXRuntimeInstance& inst,
                                   const VFXParameterOverrides& paramOverrides,
                                   const VFXMaterialOverrides& materialOverrides,
                                   std::vector<VFXDiagnostic>* outDiagnostics);
        KITE_API void DestroySlot(VFXInstanceHandle handle);
        KITE_API VFXInstanceHandle CreateStandaloneDefinitionInstance(entt::entity owner,
                                                             UUID assetUUID,
                                                             const std::string& assetPath,
                                                             const ParticleEffectDefinition& fallbackDef,
                                                             PhysicsScene* physicsScene);
        KITE_API void BindPhysicsSceneToInstance(VFXRuntimeInstance& inst,
                                        PhysicsScene* physicsScene,
                                        const SceneData* scene = nullptr);
        KITE_API void StepInstance(VFXRuntimeInstance& inst,
                          float dt,
                          PhysicsScene* physicsScene,
                          bool suppressExternalCallbacks = false,
                          const SceneData* scene = nullptr,
                          uint32_t* sceneQueryBudgetRemaining = nullptr,
                          uint32_t* sceneSpawnBudgetRemaining = nullptr,
                          uint32_t* sceneEventBudgetRemaining = nullptr);
        KITE_API void UpdateInstanceWorldBounds(VFXRuntimeInstance& inst);
        KITE_API VFXTransportHooks MakeTransportHooks(VFXRuntimeInstance& inst, PhysicsScene* physicsScene);
        KITE_API void PrewarmInstance(VFXRuntimeInstance& inst, PhysicsScene* physicsScene);

        VFXResourceCache* m_ResourceCache = &VFXResourceCache::GetShared();
        std::vector<VFXRuntimeInstance> m_Instances;
        std::vector<uint32_t> m_FreeSlots;
        std::vector<VFXRuntimeInstance> m_TransientInstances;
        VFXInstancePool m_TransientPool;
        VFXInstanceHandle m_TerrainDebrisPoolHandle;
        uint32_t m_NextGeneration = 1;
        uint32_t m_MaxSceneCollisionQueriesPerTick = 2048;
        uint64_t m_DroppedCollisionQueries = 0;
        uint64_t m_SceneDroppedSpawns = 0;
        uint64_t m_HistoricalDroppedSpawns = 0;
        uint64_t m_HistoricalDroppedEvents = 0;
        VFXSceneBudget m_Budget{};
        VFXSignificanceThresholds m_SignificanceThresholds{};
        VFXSignificanceObserver m_ManualObserver{};
        bool m_HasManualObserver = false;
        VFXRuntimeTelemetry m_Telemetry{};
        std::unordered_map<uint64_t, VFXGpuAsyncPoolTelemetry> m_GpuPoolAsyncStats;
        double m_LatestGpuSimUs = 0.0;
        double m_LatestGpuSortUs = 0.0;
        double m_LatestGpuRenderUs = 0.0;
        uint32_t m_AutoGpuMinMaxParticles = 16384u;
        bool m_AllowAutoGpuRoute = true;
        bool m_GpuSimulationAvailable = true;
    };

} // namespace Kite
