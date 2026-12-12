#pragma once
#include <Kite/Entity.hpp>
#include <Kite/Export.hpp>
#include <Kite/Navigation/NavTypes.hpp>
#include <Kite/PhysicsHandles.hpp>
#include <Kite/SceneEventBus.hpp>
#include <Kite/ScenePhase.hpp>
#include <Kite/Timestep.hpp>
#include <Kite/UI/UIDataContext.hpp>
#include <Kite/WindField.hpp>
#include <Kite/WorldQueryRegistry.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>
#include <string>

namespace Kite {

    class SceneCommandBuffer;
    class PhysicsScene;
    struct AnimationEventBufferComponent;

    struct CollisionInfo {
        Entity OtherEntity;
        glm::vec3 ContactPoint{ 0.0f };
        glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
        float Impulse = 0.0f;
    };

    // Extended collision/trigger telemetry borrowed during OnCollision* / OnTrigger* callbacks (keeps CollisionInfo & ABI v5 intact).
    struct CollisionDetail {
        Entity OtherEntity;
        glm::vec3 ContactPoint{ 0.0f };
        glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
        float RelativeImpactSpeed = 0.0f;
        float NormalImpulse = 0.0f;
        uint32_t SurfaceTagId = 0;
        uint32_t SelfSurfaceTagId = 0;
        uint32_t SubShapeIndex = 0;
        uint32_t SelfSubShapeIndex = 0;
        bool IsTrigger = false;
    };

    struct SceneHitResult {
        Entity HitEntity;
        glm::vec3 Position{ 0.0f };
        glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
        float Distance = 0.0f;
        float Fraction = 0.0f;
        uint32_t SubShapeIndex = 0;
        uint32_t SurfaceTagId = 0;
        bool IsTrigger = false;
    };

    enum class SceneQueryTriggerMode : uint8_t {
        Ignore = 0,
        Include = 1,
        TriggersOnly = 2
    };

    struct SceneMotionTypeMask {
        static constexpr uint8_t None = 0;
        static constexpr uint8_t Static = 1u << 0;
        static constexpr uint8_t Kinematic = 1u << 1;
        static constexpr uint8_t Dynamic = 1u << 2;
        static constexpr uint8_t All = Static | Kinematic | Dynamic;
    };

    struct SceneQueryFilter {
        uint32_t LayerMask = 0xFFFFFFFFu;
        SceneQueryTriggerMode TriggerMode = SceneQueryTriggerMode::Ignore;
        uint8_t MotionTypeMask = SceneMotionTypeMask::All;
        std::span<const Entity> IgnoreEntities{};
        std::span<const PhysicsBodyHandle> IgnoreBodies{};
        entt::entity SourceEntity = entt::null;
        bool IgnoreSelfHierarchy = false;
        bool HitBackFaces = false;
    };

    struct SceneOverlapResult {
        Entity HitEntity;
        PhysicsBodyHandle Body{};
        uint32_t SubShapeIndex = 0;
        uint32_t SurfaceTagId = 0;
        bool IsTrigger = false;
    };

    // ABI-safe POD handle matching VFXInstanceHandle slot/generation layout without pulling Engine/VFX headers.
    struct ScriptVFXHandle {
        uint32_t Slot = UINT32_MAX;
        uint32_t Generation = 0;

        bool IsValid() const { return Slot != UINT32_MAX && Generation != 0; }
        bool operator==(const ScriptVFXHandle&) const = default;
    };

    class ScriptableEntity {
    public:
        virtual ~ScriptableEntity() = default;

        template<typename T>
        T& GetComponent() {
            return m_Entity.GetComponent<T>();
        }

        template<typename T>
        const T& GetComponent() const {
            return m_Entity.GetComponent<T>();
        }

        template<typename T>
        bool HasComponent() const {
            return m_Entity.HasComponent<T>();
        }

        Entity GetEntity() const { return m_Entity; }
        void SetEntity(Entity entity) { m_Entity = entity; }
        UUID GetSlotID() const { return m_SlotID; }
        void SetSlotID(UUID slotID) { m_SlotID = slotID; }

        // Borrowed for the duration of the current fixed tick.
        const FixedTickContext* GetActiveFixedTickContext() const;
        // Borrowed only for the duration of an active OnCollision* / OnTrigger* callback (preserves KITE_SCRIPT_ABI_VERSION == 5).
        const CollisionDetail* GetActiveCollisionDetail() const;
        uint64_t GetLastCommittedTickId() const;
        bool RegisterScheduledTask(const std::string& name, uint32_t intervalTicks,
            uint32_t maxDeferralTicks, std::function<void(uint64_t)> callback);
        bool CancelScheduledTask(const std::string& name);
        void NotifyTransformDiscontinuity();
        void TeleportLocal(const glm::vec3& translation,
                           const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                           const glm::vec3& scale = glm::vec3(1.0f));

        // Non-virtual ABI v5 physics helpers (preserves vtable layout and KITE_SCRIPT_ABI_VERSION)
        void AddForce(const glm::vec3& force);
        void AddForceAtPosition(const glm::vec3& force, const glm::vec3& worldPosition);
        void AddTorque(const glm::vec3& torque);
        void AddImpulse(const glm::vec3& impulse);
        void AddImpulseAtPosition(const glm::vec3& impulse, const glm::vec3& worldPosition);
        void AddAngularImpulse(const glm::vec3& angularImpulse);
        glm::vec3 GetLinearVelocity() const;
        void SetLinearVelocity(const glm::vec3& velocity);
        glm::vec3 GetAngularVelocity() const;
        void SetAngularVelocity(const glm::vec3& velocity);
        glm::vec3 GetPointVelocity(const glm::vec3& worldPosition) const;
        bool Raycast(const glm::vec3& origin,
                     const glm::vec3& direction,
                     float maxDistance,
                     SceneHitResult& outHit,
                     const SceneQueryFilter& filter = {}) const;
        bool RaycastAll(const glm::vec3& origin,
                        const glm::vec3& direction,
                        float maxDistance,
                        std::vector<SceneHitResult>& outHits,
                        const SceneQueryFilter& filter = {}) const;
        bool RaycastAny(const glm::vec3& origin,
                        const glm::vec3& direction,
                        float maxDistance,
                        const SceneQueryFilter& filter = {}) const;
        bool SphereCast(const glm::vec3& origin,
                        float radius,
                        const glm::vec3& direction,
                        float maxDistance,
                        SceneHitResult& outHit,
                        const SceneQueryFilter& filter = {}) const;
        bool BoxCast(const glm::vec3& center,
                     const glm::vec3& halfExtents,
                     const glm::quat& orientation,
                     const glm::vec3& direction,
                     float maxDistance,
                     SceneHitResult& outHit,
                     const SceneQueryFilter& filter = {}) const;
        bool CapsuleCast(const glm::vec3& center,
                         float radius,
                         float halfHeight,
                         const glm::quat& orientation,
                         const glm::vec3& direction,
                         float maxDistance,
                         SceneHitResult& outHit,
                         const SceneQueryFilter& filter = {}) const;
        bool OverlapSphere(const glm::vec3& center,
                           float radius,
                           std::vector<SceneOverlapResult>& outResults,
                           const SceneQueryFilter& filter = {}) const;
        bool OverlapBox(const glm::vec3& center,
                        const glm::vec3& halfExtents,
                        const glm::quat& orientation,
                        std::vector<SceneOverlapResult>& outResults,
                        const SceneQueryFilter& filter = {}) const;
        bool OverlapCapsule(const glm::vec3& center,
                            float radius,
                            float halfHeight,
                            const glm::quat& orientation,
                            std::vector<SceneOverlapResult>& outResults,
                            const SceneQueryFilter& filter = {}) const;
        bool CollidePoint(const glm::vec3& point,
                          std::vector<SceneOverlapResult>& outResults,
                          const SceneQueryFilter& filter = {}) const;
        bool ClosestPoint(const glm::vec3& point,
                          float maxDistance,
                          SceneHitResult& outHit,
                          const SceneQueryFilter& filter = {}) const;

        // Hierarchy Traversal & Relationship Helpers
        Entity GetParent() const { return m_Entity.GetParent(); }
        void SetParent(Entity parent, bool keepWorldPosition = true) { m_Entity.SetParent(parent, keepWorldPosition); }
        std::vector<Entity> GetChildren() const { return m_Entity.GetChildren(); }
        size_t GetChildCount() const { return m_Entity.GetChildCount(); }
        Entity FindChildByTag(const std::string& tag, bool recursive = true) const { return m_Entity.FindChildByTag(tag, recursive); }
        void ForEachChild(const std::function<void(Entity)>& func, bool recursive = true) const { m_Entity.ForEachChild(func, recursive); }
        bool IsChildOf(Entity potentialParent) const { return m_Entity.IsChildOf(potentialParent); }
        const std::string& GetName() const { return m_Entity.GetName(); }
        glm::mat4 GetWorldTransform() const { return m_Entity.GetWorldTransform(); }
        glm::mat4 RecomputeWorldTransform() { return m_Entity.RecomputeWorldTransform(); }

        // Non-virtual ABI-safe animation event helpers (preserves vtable layout and KITE_SCRIPT_ABI_VERSION)
        template<typename TBuffer = AnimationEventBufferComponent>
        bool HasAnimationEvents() const {
            return m_Entity.HasComponent<TBuffer>() && !m_Entity.GetComponent<TBuffer>().Events.empty();
        }

        template<typename TBuffer = AnimationEventBufferComponent>
        const TBuffer* GetAnimationEvents() const {
            return m_Entity.HasComponent<TBuffer>() ? &m_Entity.GetComponent<TBuffer>() : nullptr;
        }

        // Unified Actor State, Layer & GameplayTag Helpers
        void SetEnabled(bool enabled) { m_Entity.SetEnabled(enabled); }
        bool IsEnabledSelf() const { return m_Entity.IsEnabledSelf(); }
        bool IsEnabledInHierarchy() const { return m_Entity.IsEnabledInHierarchy(); }
        void SetVisible(bool visible) { m_Entity.SetVisible(visible); }
        bool IsVisibleSelf() const { return m_Entity.IsVisibleSelf(); }
        bool IsVisibleInHierarchy() const { return m_Entity.IsVisibleInHierarchy(); }
        void SetHiddenInGame(bool hiddenInGame) { m_Entity.SetHiddenInGame(hiddenInGame); }
        bool IsHiddenInGame() const { return m_Entity.IsHiddenInGame(); }
        void SetEditorOnly(bool editorOnly) { m_Entity.SetEditorOnly(editorOnly); }
        bool IsEditorOnly() const { return m_Entity.IsEditorOnly(); }
        void SetLayer(u8 layer) { m_Entity.SetLayer(layer); }
        u8 GetLayer() const { return m_Entity.GetLayer(); }
        bool AddGameplayTag(const std::string& tag) { return m_Entity.AddGameplayTag(tag); }
        bool RemoveGameplayTag(std::string_view tag) { return m_Entity.RemoveGameplayTag(tag); }
        bool HasGameplayTag(std::string_view tag, bool includeSubtags = false) const { return m_Entity.HasGameplayTag(tag, includeSubtags); }
        std::vector<Entity> FindEntitiesByGameplayTag(std::string_view tag, bool includeSubtags = false) const;
        std::vector<Entity> FindEntitiesInLayer(u8 layer) const;

        // Owner-Scoped Gameplay Event Bus & Possession Helpers
        u64 SubscribeEvent(std::string eventName, SceneEventBus::CallbackFn callback);
        bool UnsubscribeEvent(u64 subscriptionId);
        void PublishEvent(SceneEvent event);
        void PossessPawn(Entity pawn);
        void UnpossessPawn();
        Entity GetPossessedPawn() const;

        // Non-virtual ABI-safe VFX Gameplay Control & Socket Spawning (M20-04.3, keeps KITE_SCRIPT_ABI_VERSION == 5)
        ScriptVFXHandle SpawnVFXAtWorld(const std::string& assetPath,
                                        const glm::vec3& worldPos,
                                        const glm::quat& worldRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                                        bool autoPlay = true);
        ScriptVFXHandle SpawnVFXAtSocket(Entity socketEntity,
                                         const std::string& assetPath,
                                         bool autoPlay = true);
        ScriptVFXHandle GetEntityVFXHandle(Entity targetEntity = {}) const;
        bool IsVFXHandleValid(ScriptVFXHandle handle) const;
        void PlayVFX(ScriptVFXHandle handle);
        void PauseVFX(ScriptVFXHandle handle);
        void ResumeVFX(ScriptVFXHandle handle);
        void StopVFXEmitting(ScriptVFXHandle handle);
        void StopVFXAndClear(ScriptVFXHandle handle);
        void RestartVFX(ScriptVFXHandle handle);
        void EmitVFXBurst(ScriptVFXHandle handle,
                          uint32_t count,
                          const glm::vec3& worldPos,
                          const glm::quat& worldRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        void NotifyVFXTeleportCut(ScriptVFXHandle handle);
        bool SetVFXFloat(ScriptVFXHandle handle, const std::string& paramId, float value);
        bool SetVFXBool(ScriptVFXHandle handle, const std::string& paramId, bool value);
        bool SetVFXInt(ScriptVFXHandle handle, const std::string& paramId, int32_t value);
        bool SetVFXVec3(ScriptVFXHandle handle, const std::string& paramId, const glm::vec3& value);
        bool SetVFXColor(ScriptVFXHandle handle, const std::string& paramId, const glm::vec4& value);

        // Gameplay SDK Helpers (deferred mutations, sibling scripts, prefab spawning)
        SceneCommandBuffer& GetCommandBuffer();
        PhysicsScene* GetPhysicsScene() const;
        void DestroySelf();
        Entity InstantiatePrefab(const std::filesystem::path& filepath,
                                 const glm::vec3& spawnPosition = glm::vec3(0.0f));
        std::vector<ScriptableEntity*> GetAllScripts() const;

        template<typename T>
        T* GetScript() const {
            for (ScriptableEntity* script : GetAllScripts()) {
                if (auto* cast = dynamic_cast<T*>(script)) {
                    return cast;
                }
            }
            return nullptr;
        }

        // Scoped Canvas2D UI Bridge & Host Runtime Control
        UIDataContext* GetUIDataContext() const;

        template<typename T>
        void SetUI(std::string_view key, T&& value) {
            if (auto* ctx = GetUIDataContext()) {
                ctx->Set(key, std::forward<T>(value));
            }
        }

        void RegisterUIAction(std::string_view actionName, std::function<void()> callback);
        void UnregisterUIActions();
        void RequestPause(bool paused);
        bool IsPaused() const;
        void RequestQuit();
        float GetUnscaledDeltaTime() const;
        float GetTimeScale() const;
        void SetTimeScale(float timeScale);
        void RequestSceneLoad(const std::filesystem::path& scenePath);

        // Non-virtual ABI v5 navigation helpers (preserves vtable layout and KITE_SCRIPT_ABI_VERSION)
        KITE_API Navigation::NavPathResult FindNavPath(
            const glm::vec3& start,
            const glm::vec3& end,
            uint32_t agentTypeId = 0,
            const Navigation::NavQueryFilter& filter = {},
            const glm::vec3& halfExtents = { 2.0f, 4.0f, 2.0f }) const;
        KITE_API Navigation::NavRaycastHit RaycastNavMesh(
            const glm::vec3& start,
            const glm::vec3& end,
            uint32_t agentTypeId = 0,
            const Navigation::NavQueryFilter& filter = {},
            const glm::vec3& halfExtents = { 2.0f, 4.0f, 2.0f }) const;
        KITE_API Navigation::NavPointSample SampleNavMeshPoint(
            const glm::vec3& point,
            uint32_t agentTypeId = 0,
            const Navigation::NavQueryFilter& filter = {},
            const glm::vec3& halfExtents = { 2.0f, 4.0f, 2.0f }) const;
        KITE_API bool SetNavDestination(const glm::vec3& target);
        KITE_API bool StopNavAgent();
        KITE_API Navigation::NavCrowdAgentState GetNavAgentState() const;

        // Non-virtual ABI v5 environment helper (preserves vtable layout and KITE_SCRIPT_ABI_VERSION)
        KITE_API WindSample SampleWind(const glm::vec3& worldPos, uint32_t layerMask = 0xFFFFFFFFu) const;

        // Non-virtual ABI v5 world-authoring queries (preserves vtable layout and KITE_SCRIPT_ABI_VERSION)
        KITE_API TerrainSurfaceSample SampleTerrainSurface(float worldX, float worldZ) const;
        KITE_API SplineQuerySample SampleSplineAtDistance(Entity splineEntity, float distance) const;
        KITE_API SplineQuerySample ClosestPointOnSpline(Entity splineEntity, const glm::vec3& worldPos) const;
        KITE_API float GetSplineLength(Entity splineEntity = Entity{}) const;
        KITE_API SplineQuerySample SampleSplineAtParam(Entity splineEntity, float t01) const;
        KITE_API uint32_t GetSplinePointCount(Entity splineEntity = Entity{}) const;
        KITE_API SplineControlPointQuery GetSplineControlPoint(Entity splineEntity, uint32_t index) const;
        KITE_API float SampleSplineAttribute(Entity splineEntity, uint32_t attrIndex, float distance, float defaultValue = 0.0f) const;
        KITE_API bool ClearSplinePoints(Entity splineEntity = Entity{}) const;
        KITE_API bool AddSplinePoint(Entity splineEntity, const glm::vec3& localPos, float width = -1.0f, float rollDeg = 0.0f) const;
        KITE_API bool SetSplinePoint(Entity splineEntity, uint32_t index, const glm::vec3& localPos, float width = -1.0f, float rollDeg = 0.0f) const;
        KITE_API bool RebuildSpline(Entity splineEntity = Entity{}) const;
        [[nodiscard]] KITE_API FoliageFellResult FellFoliageInstance(const glm::vec3& worldPos, float searchRadius = 2.0f) const;
        [[nodiscard]] KITE_API WaterSurfaceSample SampleWaterSurface(double worldX, double worldZ) const;
        [[nodiscard]] KITE_API WaterSurfaceSample SampleWaterSurface(const glm::vec3& worldPos) const;

        // Non-virtual ABI v5 DynamicMaterialInstance & MaterialParameterCollection helpers
        KITE_API bool CreateDynamicMaterialInstance(uint32_t slot = 0u);
        KITE_API bool SetMaterialScalar(std::string_view name, float value, uint32_t slot = 0u);
        KITE_API bool SetMaterialVector(std::string_view name, const glm::vec4& value, uint32_t slot = 0u);
        KITE_API bool SetMaterialTexture(std::string_view name, std::string_view vfsPath, uint32_t slot = 0u);
        KITE_API bool SetMaterialCollectionScalar(std::string_view collectionPath, std::string_view name, float value) const;
        KITE_API bool SetMaterialCollectionVector(std::string_view collectionPath, std::string_view name, const glm::vec4& value) const;

        virtual void OnCreate() {}
        virtual void OnEnable() {}
        virtual void OnDisable() {}
        virtual void OnUpdate(Timestep ts) {}
        virtual void OnFixedUpdate(Timestep ts) {}
        virtual void OnLateUpdate(Timestep ts) {}
        virtual void OnCollisionEnter(const CollisionInfo& collision) { (void)collision; }
        virtual void OnCollisionStay(const CollisionInfo& collision) { (void)collision; }
        virtual void OnCollisionExit(const CollisionInfo& collision) { (void)collision; }
        virtual void OnTriggerEnter(Entity other) { (void)other; }
        virtual void OnTriggerStay(Entity other) { (void)other; }
        virtual void OnTriggerExit(Entity other) { (void)other; }
        virtual void OnDestroy() {}

    private:
        Entity m_Entity;
        UUID m_SlotID{ 0 };
        friend class Scene;
        friend class SceneScriptBridge;
    };

}
