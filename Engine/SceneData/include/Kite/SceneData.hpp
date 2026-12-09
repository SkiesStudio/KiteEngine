#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/UUID.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/SceneExtension.hpp>
#include <Kite/WorldPartition.hpp>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <memory>
#include <string>
#include <vector>
#include <unordered_map>
#include <atomic>
#include <filesystem>
#include <functional>
#include <thread>
#include <unordered_set>

namespace Kite {

    class Entity;
    class SceneCommandBuffer;
    class Scene;
    class PhysicsScene;
    struct SceneLifetime {
        std::atomic<uint64_t> Epoch{1};
    };

    struct TransformPropagationMetrics {
        uint64_t HierarchyRebuilds = 0;
        uint64_t AuditPasses = 0;
        uint64_t VisitedTransforms = 0;
    };

    class SceneData {
    public:
        KITE_API SceneData();
        KITE_API virtual ~SceneData();

        // Entity lifecycle (pure data operations - no physics scene required)
        KITE_API Entity CreateEntity(const std::string& name = "Entity");
        KITE_API Entity CreateEntityWithUUID(UUID uuid, const std::string& name = "Entity");
        KITE_API virtual void DestroyEntity(Entity entity);
        KITE_API virtual Entity DuplicateEntity(Entity entity);
        KITE_API virtual void Clear();
        KITE_API virtual void DestroyEntityWithPhysics(Entity entity, PhysicsScene* physicsScene);
        KITE_API virtual Entity InstantiatePrefab(const std::filesystem::path& filepath, const glm::vec3& spawnPosition = glm::vec3(0.0f));
        virtual Scene* GetRuntimeScene() { return nullptr; }
        virtual const Scene* GetRuntimeScene() const { return nullptr; }
        virtual std::shared_ptr<void>* GetPresentationPoseCacheSlot() const { return nullptr; }
        virtual bool IsRuntimeSimulationActive() const { return false; }
        KITE_API virtual bool CanMutate() const;
        virtual void BeforeComponentRemove(entt::entity, entt::id_type) {}
        virtual void AfterComponentAdd(entt::entity, entt::id_type) {}
        virtual void OnCommandsApplied() {}
        std::shared_ptr<SceneLifetime> GetLifetime() const { return m_Lifetime; }
        class IterationScope {
        public:
            explicit IterationScope(SceneData& scene) : m_Scene(scene) { ++m_Scene.m_IterationDepth; }
            ~IterationScope() { --m_Scene.m_IterationDepth; }
        private:
            SceneData& m_Scene;
        };

        KITE_API Entity GetEntityByUUID(UUID uuid);
        KITE_API entt::entity FindEntityHandleByUUID(UUID uuid) const;

        // Registry queries
        entt::registry& GetRegistry() { return m_Registry; }
        const entt::registry& GetRegistry() const { return m_Registry; }

        // Hierarchical world transform calculation (propagating parent transforms - EJ-10)
        KITE_API glm::mat4 GetWorldTransform(entt::entity entityID) const;
        KITE_API glm::mat4 RecomputeWorldTransform(entt::entity entityID);
        KITE_API void MarkTransformDirty(entt::entity entityID);
        KITE_API void MarkTransformsDirtyBatch(const entt::entity* entities, uint32_t count);
        KITE_API void MarkHierarchyDirty();
        KITE_API bool SetLocalTransform(entt::entity entityID, const glm::vec3& translation,
            const glm::quat& rotation, const glm::vec3& scale);
        KITE_API void SetTransformReconciliationEnabled(bool enabled);
        KITE_API TransformPropagationMetrics GetTransformPropagationMetrics() const;
        KITE_API void UpdateWorldTransforms();
        KITE_API void UpdateWorldTransformsParallel(u32 minBatchSize = 64);
        // Apply owner-thread pose changes before each node is propagated to its children.
        KITE_API void UpdateWorldTransformsWithLocalEdits(
            const std::function<void(entt::entity, const glm::mat4&)>& editLocal);
        uint64_t GetTransformRevision() const { return m_TransformRevision; }
        uint64_t GetEffectiveTransformRevision() const { return m_EffectiveTransformRevision; }
        const WorldOriginFrame& GetWorldOriginFrame() const noexcept { return m_WorldOrigin; }
        KITE_API void SetWorldOrigin(const glm::dvec3& originD) noexcept;

        // Reparenting API with cycle check and World Position Stays logic
        KITE_API void SetParent(Entity child, Entity parent, bool keepWorldPosition = true);

        // Unified Entity State, Layer & GameplayTag mutations and queries
        KITE_API void PropagateEntityState(UUID rootId = UUID(0));
        KITE_API void SetEntityEnabled(Entity entity, bool enabled);
        KITE_API void SetEntityVisible(Entity entity, bool visible);
        KITE_API void SetEntityHiddenInGame(Entity entity, bool hiddenInGame);
        KITE_API void SetEntityEditorOnly(Entity entity, bool editorOnly);
        KITE_API void SetEntityLayer(Entity entity, u8 layer);
        KITE_API u8 GetEntityLayer(Entity entity) const;
        KITE_API bool IsEntityActiveInHierarchy(Entity entity) const;
        KITE_API bool IsEntityVisibleInHierarchy(Entity entity) const;
        KITE_API std::vector<Entity> FindEntitiesByGameplayTag(std::string_view tag, bool includeSubtags = false);
        KITE_API std::vector<Entity> FindEntitiesInLayer(u8 layer);

    protected:
        KITE_API virtual void OnEntityEffectiveStateChanged(Entity entity);
        KITE_API virtual void OnEntityLayerChanged(Entity entity, u8 newLayer);
        virtual void OnEntityHierarchyChanged(entt::entity entity) { (void)entity; }
        virtual void OnEntityReparented(entt::entity child, entt::entity previousParent, entt::entity newParent) {
            (void)previousParent;
            (void)newParent;
            OnEntityHierarchyChanged(child);
        }

    public:

        // Scene Command Buffer & Mutation Boundaries (EJ-09)
        KITE_API SceneCommandBuffer& GetCommandBuffer();
        KITE_API void ExecuteCommandBuffer();
        u32 GetSceneGeneration() const { return m_SceneGeneration; }

        // Deep copy entire generic scene data with UUID remapping
        KITE_API static std::shared_ptr<SceneData> Copy(const std::shared_ptr<SceneData>& other);

        // Passive extension storage API (unknown/plugin sections preserved across serialization/duplication)
        KITE_API void StorePassiveSection(Entity entity, const std::string& sectionName, const std::vector<std::string>& lines);
        KITE_API const std::vector<UnknownComponentSection>* GetPassiveSections(Entity entity) const;
        KITE_API bool HasPassiveSections(Entity entity) const;
        void SetPassiveOnlyDocument(bool passiveOnly) noexcept { m_PassiveOnlyDocument = passiveOnly; }
        bool IsPassiveOnlyDocument() const noexcept { return m_PassiveOnlyDocument; }

        std::uint64_t GetInstanceId() const { return m_InstanceId; }
        KITE_API static SceneData* FindInstance(std::uint64_t id);
        bool IsOwnerThread() const { return std::this_thread::get_id() == m_OwnerThread; }
        KITE_API std::shared_ptr<SceneExtension> GetExtension(const std::string& key) const;
        KITE_API bool SerializeExtensions(Entity entity, std::ostream& output) const;
        KITE_API bool DeserializeExtension(Entity entity, const std::string& section, const std::vector<std::string>& lines);
        KITE_API bool ExtensionsReady(std::vector<std::string>& errors) const;
        KITE_API bool CanCopyExtensions(Entity entity) const;
        KITE_API bool CopyExtensions(Entity destination, Entity source, const std::unordered_map<std::uint64_t, std::uint64_t>& remap);
        KITE_API bool StartExtensions();
        KITE_API void StopExtensions();
        KITE_API void ClearExtensions();
        KITE_API void DestroyExtensions(Entity entity);
        KITE_API bool UpdateExtensions(ExtensionPhase phase, float dt);
        KITE_API std::vector<ExtensionDebugLine> ExtractExtensionDebug() const;
        KITE_API std::vector<ExtensionProceduralMesh> ExtractExtensionProceduralMeshes() const;
        KITE_API std::vector<ExtensionProceduralTexture> ExtractExtensionProceduralTextures() const;
        KITE_API std::vector<ExtensionInstancedBatch> ExtractExtensionInstancedBatches() const;
        KITE_API std::vector<ExtensionFoliageBendStamp> ExtractExtensionFoliageBendStamps() const;
        KITE_API std::vector<ExtensionVirtualGeometryTile> ExtractExtensionVirtualGeometryTiles() const;
        KITE_API std::vector<ExtensionVirtualSplatPage> ExtractExtensionVirtualSplatPages() const;
        KITE_API std::vector<ExtensionWaterBody> ExtractExtensionWaterBodies() const;
        KITE_API std::vector<ExtensionWaterWakeStamp> ExtractExtensionWaterWakeStamps() const;
        KITE_API std::vector<ExtensionTerrainClipmap> ExtractExtensionTerrainClipmaps() const;
        KITE_API std::vector<ExtensionTerrainDeformStamp> ExtractExtensionTerrainDeformStamps() const;
        class ExtensionTransaction {
        public:
            explicit ExtensionTransaction(SceneData& scene) : Scene(scene) { scene.BeginExtensionTransaction(); }
            ~ExtensionTransaction() { if (!Finished) Scene.EndExtensionTransaction(false); }
            ExtensionTransaction(const ExtensionTransaction&) = delete;
            ExtensionTransaction& operator=(const ExtensionTransaction&) = delete;
            bool Commit() { Finished = true; return Scene.EndExtensionTransaction(true); }
        private:
            SceneData& Scene;
            bool Finished = false;
        };

    protected:
        KITE_API void DestroyEntityData(Entity entity, bool notifyExtensions = true);
        KITE_API void ClearData();
        KITE_API void EnableWorldTransformChangeTracking();
        KITE_API void ConsumeWorldTransformChanges(const std::function<void(entt::entity)>& consume);

        entt::registry m_Registry;
        std::unique_ptr<SceneCommandBuffer> m_CommandBuffer;
        u32 m_SceneGeneration = 1;
        uint64_t m_TransformRevision = 1;
        uint64_t m_EffectiveTransformRevision = 1;
        WorldOriginFrame m_WorldOrigin{};
        std::shared_ptr<SceneLifetime> m_Lifetime = std::make_shared<SceneLifetime>();
        std::thread::id m_OwnerThread = std::this_thread::get_id();
        uint32_t m_IterationDepth = 0;
        std::unordered_set<entt::entity> m_Destroying;
        std::uint64_t m_InstanceId = 0;
        std::unordered_map<std::string, std::shared_ptr<SceneExtension>> m_Extensions;
        bool m_PassiveOnlyDocument = false;

        friend class Entity;
        friend class SceneExtensionRegistry;
        friend class PrefabSerializer;
        friend class PrefabComposer;
        friend class SceneComponentCodec;
        using EntityUUIDIndex = std::unordered_map<UUID, entt::entity>;
        KITE_API static void IndexEntityID(entt::registry& registry, entt::entity entity);
        KITE_API static void UnindexEntityID(entt::registry& registry, entt::entity entity);
        KITE_API static bool RestoreEntityUUID(entt::registry& registry, entt::entity entity, UUID uuid);
        KITE_API void PropagateWorldTransforms(u32 minBatchSize,
            const std::function<void(entt::entity, const glm::mat4&)>& editLocal);
        KITE_API void BeginExtensionTransaction();
        KITE_API bool EndExtensionTransaction(bool commit);
    };

}
