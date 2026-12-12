#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/UUID.hpp>
#include <Kite/Timestep.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneEventBus.hpp>
#include <Kite/SceneSpatialGrid.hpp>
#include <Kite/Entity.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/ScenePhase.hpp>
#include <Kite/CameraDirector.hpp>
#include <Kite/UI/UIDataContext.hpp>
#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <filesystem>
#include <Kite/LightingComponents.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/DecalProjectionHelper.hpp>

namespace Kite {

    class Entity;
    class SceneVFXSystem;
    class SimulationClock;
    class SceneSpatialGrid;
    class SceneSignificance;
    class SceneScheduler;
    class SceneTransformHistory;
    class WindField;
    class SceneNavigationBridge;

    namespace Navigation {
        class NavigationWorld;
        struct NavBakeProgress;
    }
    struct SimulationDecision;
    struct SimulationScaleSettings;
    struct SimulationSignificanceStats;
    struct PhysicsSyncStats;
    struct CollisionDetail;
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
        KITE_API Scene();
        KITE_API virtual ~Scene() override;

        // Prefab instantiation (with physics body creation)
        KITE_API Entity InstantiatePrefab(const std::filesystem::path& filepath,
                                 PhysicsScene* physicsScene,
                                 const glm::vec3& spawnPosition = glm::vec3(0.0f),
                                 const struct SceneSerializerContext* context = nullptr);
        KITE_API Entity InstantiatePrefab(const std::filesystem::path& filepath,
                                 const glm::vec3& spawnPosition = glm::vec3(0.0f)) override;
        void SetSerializerContext(const struct SceneSerializerContext* context) { m_SerializerContext = context; }

        // Entity destruction with optional PhysicsScene cleanup
        KITE_API void DestroyEntity(Entity entity, PhysicsScene* physicsScene);
        KITE_API void DestroyEntity(Entity entity) override;
        void DestroyEntityWithPhysics(Entity entity, PhysicsScene* physicsScene) override { DestroyEntity(entity, physicsScene); }
        Scene* GetRuntimeScene() override { return this; }
        const Scene* GetRuntimeScene() const override { return this; }
        std::shared_ptr<void>* GetPresentationPoseCacheSlot() const override { return &m_PresentationPoseCache; }
        bool IsRuntimeSimulationActive() const override { return m_RuntimeActive; }
        const SimulationClock* GetObservedSimulationClock() const { return m_ObservedClock; }
        KITE_API void BeforeComponentRemove(entt::entity entity, entt::id_type type) override;
        KITE_API void AfterComponentAdd(entt::entity entity, entt::id_type type) override;
        KITE_API void OnCommandsApplied() override;
        KITE_API void OnEntityEffectiveStateChanged(Entity entity) override;
        KITE_API void OnEntityLayerChanged(Entity entity, u8 newLayer) override;
        KITE_API void OnEntityHierarchyChanged(entt::entity entity) override;
        KITE_API void OnEntityReparented(entt::entity child, entt::entity previousParent, entt::entity newParent) override;

        // Entity duplication with optional PhysicsScene creation
        KITE_API Entity DuplicateEntity(Entity entity, PhysicsScene* physicsScene);
        KITE_API Entity DuplicateEntity(Entity entity) override;

        KITE_API virtual void Clear() override;

        // Physics body query and restoration (Physics Bridge)
        KITE_API Entity FindEntityByBodyID(PhysicsBodyHandle handle);
        KITE_API Entity FindEntityByBodyID(BodyID bodyID);
        KITE_API void RestorePhysicsBodies(PhysicsScene* physicsScene);
        KITE_API void SynchronizePhysicsTransforms(PhysicsScene* physicsScene);

        // Deep copy entire scene (Phase 18.2)
        KITE_API static std::shared_ptr<Scene> Copy(std::shared_ptr<Scene> other);

        // Primary lighting / skybox / camera queries
        KITE_API bool GetPrimaryDirectionalLight(DirectionalLightComponent& outLight) const;
        KITE_API bool GetPrimarySkybox(SkyboxComponent& outSkybox) const;
        KITE_API Entity GetPrimaryCameraEntity();

        // Simulation runtime lifecycle
        KITE_API void OnRuntimeStart(PhysicsScene* physicsScene = nullptr);
        KITE_API void OnUpdateRuntime(Timestep ts, PhysicsScene* physicsScene = nullptr);
        KITE_API void OnRuntimeStop(PhysicsScene* physicsScene = nullptr);

        // Discrete Simulation Phase Execution (EJ-11)
        KITE_API void ExecuteFrameScriptPhase(Timestep dt);
        KITE_API void ExecuteFixedControlsPhase(Timestep fixedDt, PhysicsScene* physicsScene = nullptr);
        KITE_API void ExecutePhysicsPhase(Timestep fixedDt, PhysicsScene* physicsScene = nullptr);
        KITE_API void ExecutePostStepSyncPhase(PhysicsScene* physicsScene = nullptr);
        KITE_API void ExecuteAnimationVFXPhase(Timestep fixedDt, PhysicsScene* physicsScene = nullptr);
        KITE_API void ExecuteLatePresentationPhase(Timestep dt, PhysicsScene* physicsScene = nullptr);

        // Entire Fixed Tick (Controls -> Physics -> PostStepSync -> AnimationVFX)
        KITE_API void ExecuteFixedTick(Timestep fixedDt, PhysicsScene* physicsScene = nullptr);

        // Full Simulation Step (FrameScripts -> FixedTick -> LatePresentation)
        KITE_API void StepSimulation(Timestep dt, PhysicsScene* physicsScene = nullptr);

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
        KITE_API void OnPreScriptReload();
        KITE_API void OnPostScriptReload(bool isRuntimeActive = false);

        UIDataContext& GetUIDataContext() { return m_UIDataContext; }
        const UIDataContext& GetUIDataContext() const { return m_UIDataContext; }

        SceneEventBus& GetEventBus() { return m_EventBus; }
        const SceneEventBus& GetEventBus() const { return m_EventBus; }

        SceneVFXSystem& GetVFXSystem() { return *m_VFXSystem; }
        const SceneVFXSystem& GetVFXSystem() const { return *m_VFXSystem; }

        CameraDirector& GetCameraDirector() { return m_CameraDirector; }
        const CameraDirector& GetCameraDirector() const { return m_CameraDirector; }

        // Possession & Controller Routing (PlayerControllerComponent -> PawnControlInputComponent)
        KITE_API void PossessPawn(Entity controller, Entity pawn);
        KITE_API void UnpossessPawn(Entity controller);
        KITE_API Entity GetPossessedPawn(Entity controller) const;
        KITE_API void UpdatePlayerControllers();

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

        void SetIsPreviewScene(bool isPreview) { m_IsPreviewScene = isPreview; }
        bool IsPreviewScene() const { return m_IsPreviewScene; }

        uint64_t GetFixedTickIndex() const { return m_SimulationTickCounter; }
        const FixedTickContext* GetActiveFixedTickContext() const {
            return m_ActiveFixedTick ? &*m_ActiveFixedTick : nullptr;
        }
        const CollisionDetail* GetActiveCollisionDetail() const { return m_ActiveCollisionDetail; }
        uint64_t GetLastCommittedTickId() const { return m_LastCommittedTickId; }
        uint64_t GetCommittedTickCount() const { return m_CommittedTickCount; }
        // Spatial membership published at scene start and completed fixed ticks.
        const SceneSpatialGrid& GetSpatialGrid() const { return *m_SpatialGrid; }
        using EntityLocalBoundsProvider = std::function<bool(const Scene&, entt::entity, glm::vec3&, glm::vec3&)>;
        void SetEntityLocalBoundsProvider(EntityLocalBoundsProvider provider) {
            m_LocalBoundsProvider = std::move(provider);
        }
        KITE_API bool TryGetEntityLocalBounds(entt::entity entity, glm::vec3& localMin, glm::vec3& localMax) const;
        KITE_API SpatialBounds ComputeEntityWorldBounds(entt::entity entity) const;
        KITE_API bool SetSimulationScaleSettings(const SimulationScaleSettings& settings);
        SceneSignificance* GetSignificance() noexcept { return m_Significance.get(); }
        const SceneSignificance* GetSignificance() const noexcept { return m_Significance.get(); }
        KITE_API SimulationDecision GetSimulationDecision(entt::entity entity) const;
        KITE_API SimulationSignificanceStats GetSimulationSignificanceStats() const;
        KITE_API void RequestSimulationWake(entt::entity entity);
        KITE_API bool IsSimulationDormant(entt::entity entity) const;
        KITE_API bool QueuePhysicsLinearImpulse(entt::entity entity, const glm::vec3& impulse, bool wakeDormant = true);
        KITE_API PhysicsSyncStats GetPhysicsSyncStats() const;
        KITE_API void NotifyTransformDiscontinuity(entt::entity entity);
        KITE_API bool SamplePresentationWorldTransform(entt::entity entity, float alpha,
                                              glm::mat4& outWorld, glm::mat4* outPrevWorld = nullptr,
                                              bool* outHasPair = nullptr) const;
        KITE_API size_t GetTransformHistoryCount() const;
        SceneScheduler& GetScheduler() { return *m_Scheduler; }
        const SceneScheduler& GetScheduler() const { return *m_Scheduler; }

        KITE_API Navigation::NavigationWorld* GetNavigationWorld();
        KITE_API const Navigation::NavigationWorld* GetNavigationWorld() const;
        KITE_API WindField& GetWindField();
        KITE_API const WindField& GetWindField() const;
        KITE_API double GetDeterministicSimTimeSeconds() const noexcept;
        KITE_API double GetInterpolatedWindSimTimeSeconds() const noexcept;
        KITE_API void CancelActiveNavMeshBake();
        KITE_API std::shared_ptr<Navigation::NavBakeProgress> GetActiveNavBakeProgress() const;
        KITE_API bool IsNavMeshBakeInProgress() const;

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
        KITE_API void ApplySimulationDecision(entt::entity entity, const SimulationDecision& decision, uint64_t tick);
        KITE_API void RefreshSpatialGrid();
        KITE_API void QueueSpatialEntity(entt::registry& registry, entt::entity entity);
        KITE_API void RemoveSpatialEntity(entt::registry& registry, entt::entity entity);
        SimulationPhaseTiming* GetPhaseTiming(SimulationPhase phase) {
            return m_PhaseTimingsEnabled ? &m_PhaseTimings[static_cast<size_t>(phase)] : nullptr;
        }
        KITE_API void ResetFixedTickSession();
        KITE_API void InvalidateFixedTickContinuity();
        KITE_API void ObserveSimulationClock(const SimulationClock& clock);
        KITE_API void ExecuteFixedTickInternal(Timestep fixedDt, PhysicsScene* physicsScene, bool stepPhysics);
        KITE_API bool RunExtensionPhase(ExtensionPhase phase, float dt);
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
        mutable std::shared_ptr<void> m_PresentationPoseCache;
        bool m_PhaseTracingEnabled = false;
        bool m_RuntimeActive = false;
        bool m_SimulationFaulted = false;
        bool m_IsPreviewScene = false;
        float m_ExtensionFixedDelta = 0;
        uint64_t m_SimulationTickCounter = 0;
        std::unordered_set<entt::entity> m_PendingPhysicsEntities;
        std::unordered_set<entt::entity> m_PendingPhysicsRebuildEntities;
        std::unordered_set<entt::entity> m_PendingJointEntities;
        entt::sparse_set m_PendingPhysicsAttachRetry;
        std::vector<SimulationPhase> m_PhaseTrace;
        std::optional<FixedTickContext> m_ActiveFixedTick;
        uint64_t m_LastCommittedTickId = 0;
        uint64_t m_CommittedTickCount = 0;
        uint64_t m_SessionGeneration = 1;
        uint64_t m_DiscontinuityEpoch = 1;
        float m_PreviousFixedDt = 0.0f;
        float m_LastFixedDt = 1.0f / 60.0f;
        double m_CommittedSimTime = 0.0;
        const SimulationClock* m_ObservedClock = nullptr;
        uint64_t m_ObservedClockEpoch = 0;
        bool m_PhaseTimingsEnabled = false;
        SimulationPhaseTimings m_PhaseTimings{};
        std::unique_ptr<SceneSpatialGrid> m_SpatialGrid;
        std::unique_ptr<SceneSignificance> m_Significance;
        std::unique_ptr<SceneScheduler> m_Scheduler;
        std::unique_ptr<SceneTransformHistory> m_TransformHistory;
        EntityLocalBoundsProvider m_LocalBoundsProvider;
        entt::sparse_set m_PendingSpatialEntities;
        entt::sparse_set m_TickMovedEntities;
        entt::sparse_set m_DormantEntities;
        void SetActiveCollisionDetail(const CollisionDetail* detail) { m_ActiveCollisionDetail = detail; }
        AnimationPresentationCameraHint m_PresentationCameraHint{};
        AnimationPresentationQualitySettings m_AnimationPresentationSettings{};
        const CollisionDetail* m_ActiveCollisionDetail = nullptr;

        std::unique_ptr<Navigation::NavigationWorld> m_NavigationWorld;
        std::unique_ptr<WindField> m_WindField;
        OperationOwner m_NavBakeOwner;
        JobHandle m_NavBakeJob;
        std::shared_ptr<Navigation::NavBakeProgress> m_ActiveNavBakeProgress;
        bool m_NavBakeRunning = false;

        friend class Entity;
        friend class ScenePhysicsBridge;
        friend class SceneNavigationBridge;
        friend class SimulationDriver;
    };

}
