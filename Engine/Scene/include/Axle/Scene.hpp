#pragma once
#include <Axle/Types.hpp>
#include <Axle/UUID.hpp>
#include <Axle/Timestep.hpp>
#include <Axle/Shader.hpp>
#include <Axle/PerspectiveCamera.hpp>
#include <Axle/PhysicsScene.hpp>
#include <Axle/SceneData.hpp>
#include <Axle/SceneEventBus.hpp>
#include <Axle/Entity.hpp>
#include <Axle/ScenePhase.hpp>
#include <Axle/CameraDirector.hpp>
#include <Axle/UI/UIDataContext.hpp>
#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <filesystem>
#include <Axle/LightingComponents.hpp>

namespace Axle {

    class Entity;
    class SceneVFXSystem;
    class SkinningPipeline;
    class SimulationClock;
    class SceneSpatialGrid;
    class SceneSignificance;
    class SceneScheduler;
    class SceneTransformHistory;
    struct SimulationDecision;
    struct SimulationScaleSettings;
    struct SimulationSignificanceStats;
    struct PhysicsSyncStats;
    struct DirectionalLightComponent;
    struct SkyboxComponent;

    struct SceneRuntimeControl {
        std::function<void(bool)> SetPaused;
        std::function<bool()> IsPaused;
        std::function<void()> RequestQuit;
        std::function<void(float)> SetTimeScale;
        std::function<void(const std::filesystem::path&)> RequestSceneLoad;
    };

    struct AnimationPresentationCameraHint {
        glm::vec3 Position{ 0.0f };
        glm::vec3 Forward{ 0.0f, 0.0f, -1.0f };
        float VerticalFovDegrees = 60.0f;
        bool Valid = false;
    };

    struct AnimationPresentationQualitySettings {
        float NearScreenFraction = 0.14f;
        float MidScreenFraction = 0.06f;
        float FarScreenFraction = 0.02f;
        float DefaultRigRadiusMeters = 1.0f;
        float MinBoneFractionMid = 0.50f;
        float MinBoneFractionFar = 0.25f;
        float MinBoneFractionVeryFar = 0.15f;
        uint32_t MinActiveBones = 8;
        uint32_t OffscreenPoseIntervalTicks = 8;
    };

    class Scene : public SceneData {
    public:
        Scene();
        virtual ~Scene() override;

        // Prefab instantiation (with physics body creation)
        Entity InstantiatePrefab(const std::filesystem::path& filepath,
                                 PhysicsScene* physicsScene,
                                 const glm::vec3& spawnPosition = glm::vec3(0.0f),
                                 const struct SceneSerializerContext* context = nullptr);
        Entity InstantiatePrefab(const std::filesystem::path& filepath,
                                 const glm::vec3& spawnPosition = glm::vec3(0.0f)) override;
        void SetSerializerContext(const struct SceneSerializerContext* context) { m_SerializerContext = context; }

        // Entity destruction with optional PhysicsScene cleanup
        void DestroyEntity(Entity entity, PhysicsScene* physicsScene);
        void DestroyEntity(Entity entity) override;
        void DestroyEntityWithPhysics(Entity entity, PhysicsScene* physicsScene) override { DestroyEntity(entity, physicsScene); }
        Scene* GetRuntimeScene() override { return this; }
        const Scene* GetRuntimeScene() const override { return this; }
        std::shared_ptr<void>* GetPresentationPoseCacheSlot() const override { return &m_PresentationPoseCache; }
        bool IsRuntimeSimulationActive() const override { return m_RuntimeActive; }
        void BeforeComponentRemove(entt::entity entity, entt::id_type type) override;
        void AfterComponentAdd(entt::entity entity, entt::id_type type) override;
        void OnCommandsApplied() override;
        void OnEntityEffectiveStateChanged(Entity entity) override;
        void OnEntityLayerChanged(Entity entity, u8 newLayer) override;
        void OnEntityHierarchyChanged(entt::entity entity) override;

        // Entity duplication with optional PhysicsScene creation
        Entity DuplicateEntity(Entity entity, PhysicsScene* physicsScene);
        Entity DuplicateEntity(Entity entity) override;

        virtual void Clear() override;

        // Physics body query and restoration (Physics Bridge)
        Entity FindEntityByBodyID(BodyID bodyID);
        void RestorePhysicsBodies(PhysicsScene* physicsScene);
        void SynchronizePhysicsTransforms(PhysicsScene* physicsScene);

        // Deep copy entire scene (Phase 18.2)
        static std::shared_ptr<Scene> Copy(std::shared_ptr<Scene> other);

        // Primary lighting / skybox / camera queries
        bool GetPrimaryDirectionalLight(DirectionalLightComponent& outLight) const;
        bool GetPrimarySkybox(SkyboxComponent& outSkybox) const;
        Entity GetPrimaryCameraEntity();

        // Render Bridge forwarding
        void RenderGeometryPass(const PerspectiveCamera& camera, Shader& shader,
                                const glm::mat4& lightSpaceMatrix = glm::mat4(1.0f),
                                const glm::vec3& lightDir = glm::vec3(0.45f, 1.0f, 0.65f),
                                int shadowMapSlot = 1,
                                const std::vector<glm::mat4>& cascadeMatrices = {},
                                const std::vector<float>& cascadeSplitDistances = {});

        void OnUpdate(Timestep ts, PhysicsScene* physicsScene, const PerspectiveCamera& camera, Shader& shader,
                      const glm::mat4& lightSpaceMatrix = glm::mat4(1.0f),
                      const glm::vec3& lightDir = glm::vec3(0.45f, 1.0f, 0.65f),
                      int shadowMapSlot = 1);

        void RenderShadowPass(Shader& shadowShader, const glm::mat4& lightSpaceMatrix);

        void RenderSkeletalMeshes(SkinningPipeline& skinningPipeline, const PerspectiveCamera& camera,
                                 const glm::mat4& lightSpaceMatrix = glm::mat4(1.0f),
                                 const glm::vec3& lightDir = glm::vec3(0.45f, 1.0f, 0.65f),
                                 bool shadowPass = false);

        // Simulation runtime lifecycle
        void OnRuntimeStart(PhysicsScene* physicsScene = nullptr);
        void OnUpdateRuntime(Timestep ts, PhysicsScene* physicsScene = nullptr);
        void OnRuntimeStop(PhysicsScene* physicsScene = nullptr);

        // Discrete Simulation Phase Execution (EJ-11)
        void ExecuteFrameScriptPhase(Timestep dt);
        void ExecuteFixedControlsPhase(Timestep fixedDt, PhysicsScene* physicsScene = nullptr);
        void ExecutePhysicsPhase(Timestep fixedDt, PhysicsScene* physicsScene = nullptr);
        void ExecutePostStepSyncPhase(PhysicsScene* physicsScene = nullptr);
        void ExecuteAnimationVFXPhase(Timestep fixedDt, PhysicsScene* physicsScene = nullptr);
        void ExecuteLatePresentationPhase(Timestep dt, PhysicsScene* physicsScene = nullptr);

        // Entire Fixed Tick (Controls -> Physics -> PostStepSync -> AnimationVFX)
        void ExecuteFixedTick(Timestep fixedDt, PhysicsScene* physicsScene = nullptr);

        // Full Simulation Step (FrameScripts -> FixedTick -> LatePresentation)
        void StepSimulation(Timestep dt, PhysicsScene* physicsScene = nullptr);

        // Simulation Phase Tracing & Telemetry
        void EnablePhaseTracing(bool enable) { m_PhaseTracingEnabled = enable; }
        bool IsPhaseTracingEnabled() const { return m_PhaseTracingEnabled; }
        void ClearPhaseTrace() { m_PhaseTrace.clear(); }
        const std::vector<SimulationPhase>& GetPhaseTrace() const { return m_PhaseTrace; }
        void EnablePhaseTimings(bool enable) { m_PhaseTimingsEnabled = enable; }
        void ClearPhaseTimings() { m_PhaseTimings = {}; }
        const SimulationPhaseTimings& GetPhaseTimings() const { return m_PhaseTimings; }
        void RecordPhase(SimulationPhase phase) {
            if (m_PhaseTracingEnabled) {
                m_PhaseTrace.push_back(phase);
            }
        }

        PhysicsScene* GetPhysicsScene() const { return m_RuntimePhysicsScene; }
        bool IsRuntimeActive() const { return m_RuntimeActive; }
        bool IsSimulationFaulted() const { return m_SimulationFaulted; }
        void StopAfterScriptReloadFailure() { OnRuntimeStop(m_RuntimePhysicsScene); m_SimulationFaulted = true; }
        void StopAfterExtensionFailure() { OnRuntimeStop(m_RuntimePhysicsScene); m_SimulationFaulted = true; }

        // Script reload hooks (Script Bridge)
        void OnPreScriptReload();
        void OnPostScriptReload(bool isRuntimeActive = false);

        UIDataContext& GetUIDataContext() { return m_UIDataContext; }
        const UIDataContext& GetUIDataContext() const { return m_UIDataContext; }

        SceneEventBus& GetEventBus() { return m_EventBus; }
        const SceneEventBus& GetEventBus() const { return m_EventBus; }

        SceneVFXSystem& GetVFXSystem() { return *m_VFXSystem; }
        const SceneVFXSystem& GetVFXSystem() const { return *m_VFXSystem; }

        CameraDirector& GetCameraDirector() { return m_CameraDirector; }
        const CameraDirector& GetCameraDirector() const { return m_CameraDirector; }

        // Possession & Controller Routing (PlayerControllerComponent -> PawnControlInputComponent)
        void PossessPawn(Entity controller, Entity pawn);
        void UnpossessPawn(Entity controller);
        Entity GetPossessedPawn(Entity controller) const;
        void UpdatePlayerControllers();

        void SetRuntimeControl(SceneRuntimeControl control) { m_RuntimeControl = std::move(control); }
        void ClearRuntimeControl() { m_RuntimeControl = {}; }
        void RequestPause(bool paused) { if (m_RuntimeControl.SetPaused) m_RuntimeControl.SetPaused(paused); }
        bool IsPaused() const { return m_RuntimeControl.IsPaused ? m_RuntimeControl.IsPaused() : false; }
        void RequestQuit() { if (m_RuntimeControl.RequestQuit) m_RuntimeControl.RequestQuit(); }
        void SetTimeScale(float timeScale) {
            m_TimeScale = timeScale;
            if (m_RuntimeControl.SetTimeScale) m_RuntimeControl.SetTimeScale(timeScale);
        }
        void RequestSceneLoad(const std::filesystem::path& scenePath) {
            if (m_RuntimeControl.RequestSceneLoad) m_RuntimeControl.RequestSceneLoad(scenePath);
        }

        void SetFrameTiming(float unscaledDt, float timeScale) {
            m_UnscaledDeltaTime = unscaledDt;
            m_TimeScale = timeScale;
        }
        float GetUnscaledDeltaTime() const { return m_UnscaledDeltaTime; }
        float GetTimeScale() const { return m_TimeScale; }

        void SetPresentationAlpha(float alpha) {
            m_PresentationAlpha = std::isfinite(alpha) ? std::clamp(alpha, 0.0f, 1.0f) : 1.0f;
        }
        float GetPresentationAlpha() const { return m_PresentationAlpha; }

        std::shared_ptr<void>& GetExtractionMaterialCacheSlot() const { return m_ExtractionMaterialCache; }

        void SetIsPreviewScene(bool isPreview) { m_IsPreviewScene = isPreview; }
        bool IsPreviewScene() const { return m_IsPreviewScene; }

        uint64_t GetFixedTickIndex() const { return m_SimulationTickCounter; }
        const FixedTickContext* GetActiveFixedTickContext() const {
            return m_ActiveFixedTick ? &*m_ActiveFixedTick : nullptr;
        }
        uint64_t GetLastCommittedTickId() const { return m_LastCommittedTickId; }
        uint64_t GetCommittedTickCount() const { return m_CommittedTickCount; }
        // Spatial membership published at scene start and completed fixed ticks.
        const SceneSpatialGrid& GetSpatialGrid() const { return *m_SpatialGrid; }
        bool SetSimulationScaleSettings(const SimulationScaleSettings& settings);
        SimulationDecision GetSimulationDecision(entt::entity entity) const;
        SimulationSignificanceStats GetSimulationSignificanceStats() const;
        void RequestSimulationWake(entt::entity entity);
        bool IsSimulationDormant(entt::entity entity) const;
        bool QueuePhysicsLinearImpulse(entt::entity entity, const glm::vec3& impulse, bool wakeDormant = true);
        PhysicsSyncStats GetPhysicsSyncStats() const;
        void NotifyTransformDiscontinuity(entt::entity entity);
        bool SamplePresentationWorldTransform(entt::entity entity, float alpha,
                                              glm::mat4& outWorld, glm::mat4* outPrevWorld = nullptr,
                                              bool* outHasPair = nullptr) const;
        size_t GetTransformHistoryCount() const;
        SceneScheduler& GetScheduler() { return *m_Scheduler; }
        const SceneScheduler& GetScheduler() const { return *m_Scheduler; }

        void SetAnimationPresentationCameraHint(const AnimationPresentationCameraHint& hint) {
            m_PresentationCameraHint = hint;
        }
        const AnimationPresentationCameraHint& GetAnimationPresentationCameraHint() const {
            return m_PresentationCameraHint;
        }
        void ClearAnimationPresentationCameraHint() { m_PresentationCameraHint = {}; }
        void SetAnimationPresentationQualitySettings(const AnimationPresentationQualitySettings& settings) {
            m_AnimationPresentationSettings = settings;
        }
        const AnimationPresentationQualitySettings& GetAnimationPresentationQualitySettings() const {
            return m_AnimationPresentationSettings;
        }

    private:
        void ApplySimulationDecision(entt::entity entity, const SimulationDecision& decision, uint64_t tick);
        void RefreshSpatialGrid();
        void QueueSpatialEntity(entt::registry& registry, entt::entity entity);
        void RemoveSpatialEntity(entt::registry& registry, entt::entity entity);
        SimulationPhaseTiming* GetPhaseTiming(SimulationPhase phase) {
            return m_PhaseTimingsEnabled ? &m_PhaseTimings[static_cast<size_t>(phase)] : nullptr;
        }
        void ResetFixedTickSession();
        void InvalidateFixedTickContinuity();
        void ObserveSimulationClock(const SimulationClock& clock);
        void ExecuteFixedTickInternal(Timestep fixedDt, PhysicsScene* physicsScene, bool stepPhysics);
        bool RunExtensionPhase(ExtensionPhase phase, float dt);
        PhysicsScene* m_RuntimePhysicsScene = nullptr;
        const struct SceneSerializerContext* m_SerializerContext = nullptr;
        UIDataContext m_UIDataContext;
        SceneEventBus m_EventBus;
        std::unique_ptr<SceneVFXSystem> m_VFXSystem;
        CameraDirector m_CameraDirector;
        SceneRuntimeControl m_RuntimeControl{};
        float m_UnscaledDeltaTime = 0.0f;
        float m_TimeScale = 1.0f;
        float m_PresentationAlpha = 1.0f;
        mutable std::shared_ptr<void> m_ExtractionMaterialCache;
        mutable std::shared_ptr<void> m_PresentationPoseCache;
        bool m_PhaseTracingEnabled = false;
        bool m_RuntimeActive = false;
        bool m_SimulationFaulted = false;
        bool m_IsPreviewScene = false;
        float m_ExtensionFixedDelta = 0;
        uint64_t m_SimulationTickCounter = 0;
        std::unordered_set<entt::entity> m_PendingPhysicsEntities;
        entt::sparse_set m_PendingPhysicsAttachRetry;
        std::vector<SimulationPhase> m_PhaseTrace;
        std::optional<FixedTickContext> m_ActiveFixedTick;
        uint64_t m_LastCommittedTickId = 0;
        uint64_t m_CommittedTickCount = 0;
        uint64_t m_SessionGeneration = 1;
        uint64_t m_DiscontinuityEpoch = 1;
        float m_PreviousFixedDt = 0.0f;
        const SimulationClock* m_ObservedClock = nullptr;
        uint64_t m_ObservedClockEpoch = 0;
        bool m_PhaseTimingsEnabled = false;
        SimulationPhaseTimings m_PhaseTimings{};
        std::unique_ptr<SceneSpatialGrid> m_SpatialGrid;
        std::unique_ptr<SceneSignificance> m_Significance;
        std::unique_ptr<SceneScheduler> m_Scheduler;
        std::unique_ptr<SceneTransformHistory> m_TransformHistory;
        entt::sparse_set m_PendingSpatialEntities;
        entt::sparse_set m_TickMovedEntities;
        entt::sparse_set m_DormantEntities;
        AnimationPresentationCameraHint m_PresentationCameraHint{};
        AnimationPresentationQualitySettings m_AnimationPresentationSettings{};

        friend class Entity;
        friend class SimulationDriver;
    };

}
