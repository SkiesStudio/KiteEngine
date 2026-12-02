#pragma once
#include <Kite/Types.hpp>
#include <Kite/UUID.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/SceneExtension.hpp>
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
        SceneData();
        virtual ~SceneData();

        // Entity lifecycle (pure data operations - no physics scene required)
        Entity CreateEntity(const std::string& name = "Entity");
        Entity CreateEntityWithUUID(UUID uuid, const std::string& name = "Entity");
        virtual void DestroyEntity(Entity entity);
        virtual Entity DuplicateEntity(Entity entity);
        virtual void Clear();
        virtual void DestroyEntityWithPhysics(Entity entity, PhysicsScene* physicsScene);
        virtual Entity InstantiatePrefab(const std::filesystem::path& filepath, const glm::vec3& spawnPosition = glm::vec3(0.0f));
        virtual Scene* GetRuntimeScene() { return nullptr; }
        virtual const Scene* GetRuntimeScene() const { return nullptr; }
        virtual std::shared_ptr<void>* GetPresentationPoseCacheSlot() const { return nullptr; }
        virtual bool IsRuntimeSimulationActive() const { return false; }
        virtual bool CanMutate() const;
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

        Entity GetEntityByUUID(UUID uuid);
        entt::entity FindEntityHandleByUUID(UUID uuid) const;

        // Registry queries
        entt::registry& GetRegistry() { return m_Registry; }
        const entt::registry& GetRegistry() const { return m_Registry; }

        // Hierarchical world transform calculation (propagating parent transforms - EJ-10)
        glm::mat4 GetWorldTransform(entt::entity entityID) const;
        glm::mat4 RecomputeWorldTransform(entt::entity entityID);
        void MarkTransformDirty(entt::entity entityID);
        void MarkHierarchyDirty();
        bool SetLocalTransform(entt::entity entityID, const glm::vec3& translation,
            const glm::quat& rotation, const glm::vec3& scale);
        void SetTransformReconciliationEnabled(bool enabled);
        TransformPropagationMetrics GetTransformPropagationMetrics() const;
        void UpdateWorldTransforms();
        void UpdateWorldTransformsParallel(u32 minBatchSize = 64);
        // Apply owner-thread pose changes before each node is propagated to its children.
        void UpdateWorldTransformsWithLocalEdits(
            const std::function<void(entt::entity, const glm::mat4&)>& editLocal);
        uint64_t GetTransformRevision() const { return m_TransformRevision; }
        uint64_t GetEffectiveTransformRevision() const { return m_EffectiveTransformRevision; }

        // Reparenting API with cycle check and World Position Stays logic
        void SetParent(Entity child, Entity parent, bool keepWorldPosition = true);

        // Unified Entity State, Layer & GameplayTag mutations and queries
        void PropagateEntityState(UUID rootId = UUID(0));
        void SetEntityEnabled(Entity entity, bool enabled);
        void SetEntityVisible(Entity entity, bool visible);
        void SetEntityHiddenInGame(Entity entity, bool hiddenInGame);
        void SetEntityEditorOnly(Entity entity, bool editorOnly);
        void SetEntityLayer(Entity entity, u8 layer);
        u8 GetEntityLayer(Entity entity) const;
        bool IsEntityActiveInHierarchy(Entity entity) const;
        bool IsEntityVisibleInHierarchy(Entity entity) const;
        std::vector<Entity> FindEntitiesByGameplayTag(std::string_view tag, bool includeSubtags = false);
        std::vector<Entity> FindEntitiesInLayer(u8 layer);

    protected:
        virtual void OnEntityEffectiveStateChanged(Entity entity);
        virtual void OnEntityLayerChanged(Entity entity, u8 newLayer);
        virtual void OnEntityHierarchyChanged(entt::entity entity) { (void)entity; }
        virtual void OnEntityReparented(entt::entity child, entt::entity previousParent, entt::entity newParent) {
            (void)previousParent;
            (void)newParent;
            OnEntityHierarchyChanged(child);
        }

    public:

        // Scene Command Buffer & Mutation Boundaries (EJ-09)
        SceneCommandBuffer& GetCommandBuffer();
        void ExecuteCommandBuffer();
        u32 GetSceneGeneration() const { return m_SceneGeneration; }

        // Deep copy entire generic scene data with UUID remapping
        static std::shared_ptr<SceneData> Copy(const std::shared_ptr<SceneData>& other);

        // Passive extension storage API (unknown/plugin sections preserved across serialization/duplication)
        void StorePassiveSection(Entity entity, const std::string& sectionName, const std::vector<std::string>& lines);
        const std::vector<UnknownComponentSection>* GetPassiveSections(Entity entity) const;
        bool HasPassiveSections(Entity entity) const;

        std::uint64_t GetInstanceId() const { return m_InstanceId; }
        static SceneData* FindInstance(std::uint64_t id);
        bool IsOwnerThread() const { return std::this_thread::get_id() == m_OwnerThread; }
        std::shared_ptr<SceneExtension> GetExtension(const std::string& key) const;
        bool SerializeExtensions(Entity entity, std::ostream& output) const;
        bool DeserializeExtension(Entity entity, const std::string& section, const std::vector<std::string>& lines);
        bool ExtensionsReady(std::vector<std::string>& errors) const;
        bool CanCopyExtensions(Entity entity) const;
        bool CopyExtensions(Entity destination, Entity source, const std::unordered_map<std::uint64_t, std::uint64_t>& remap);
        bool StartExtensions();
        void StopExtensions();
        void ClearExtensions();
        void DestroyExtensions(Entity entity);
        bool UpdateExtensions(ExtensionPhase phase, float dt);
        std::vector<ExtensionDebugLine> ExtractExtensionDebug() const;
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
        void DestroyEntityData(Entity entity, bool notifyExtensions = true);
        void ClearData();
        void EnableWorldTransformChangeTracking();
        void ConsumeWorldTransformChanges(const std::function<void(entt::entity)>& consume);

        entt::registry m_Registry;
        std::unique_ptr<SceneCommandBuffer> m_CommandBuffer;
        u32 m_SceneGeneration = 1;
        uint64_t m_TransformRevision = 1;
        uint64_t m_EffectiveTransformRevision = 1;
        std::shared_ptr<SceneLifetime> m_Lifetime = std::make_shared<SceneLifetime>();
        std::thread::id m_OwnerThread = std::this_thread::get_id();
        uint32_t m_IterationDepth = 0;
        std::unordered_set<entt::entity> m_Destroying;
        std::uint64_t m_InstanceId = 0;
        std::unordered_map<std::string, std::shared_ptr<SceneExtension>> m_Extensions;

        friend class Entity;
        friend class SceneExtensionRegistry;
        friend class PrefabSerializer;
        friend class PrefabComposer;
        friend class SceneComponentCodec;
        using EntityUUIDIndex = std::unordered_map<UUID, entt::entity>;
        static void IndexEntityID(entt::registry& registry, entt::entity entity);
        static void UnindexEntityID(entt::registry& registry, entt::entity entity);
        static bool RestoreEntityUUID(entt::registry& registry, entt::entity entity, UUID uuid);
        void PropagateWorldTransforms(u32 minBatchSize,
            const std::function<void(entt::entity, const glm::mat4&)>& editLocal);
        void BeginExtensionTransaction();
        bool EndExtensionTransaction(bool commit);
    };

}
