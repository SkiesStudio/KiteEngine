#include <Kite/SceneData.hpp>
#include <Kite/WorldPartitionDocument.hpp>
#include <Kite/Entity.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/ParallelECS.hpp>
#include <Kite/SceneCommandBuffer.hpp>
#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/matrix_decompose.hpp>
#include <algorithm>
#include <map>
#include <Kite/Log.hpp>

namespace Kite {
    namespace {
        struct TransformPropagationState {
            entt::sparse_set Dirty;
            entt::sparse_set PublishedChanges;
            TransformPropagationMetrics Metrics;
            ParallelECS::TransformChangeBuffers Changes;
            uint32_t SuppressHierarchyDirtyDepth = 0;
            bool HierarchyDirty = true;
            bool ReconciliationEnabled = false;

            static void OnTopologyChanged(entt::registry& registry, entt::entity) {
                auto& propagation = registry.ctx().get<TransformPropagationState>();
                if (propagation.SuppressHierarchyDirtyDepth == 0) {
                    propagation.HierarchyDirty = true;
                }
            }

            static void OnLocalChanged(entt::registry& registry, entt::entity entity) {
                auto& dirty = registry.ctx().get<TransformPropagationState>().Dirty;
                if (!dirty.contains(entity)) dirty.push(entity);
            }

            static void OnTransformConstructed(entt::registry& registry, entt::entity entity) {
                OnLocalChanged(registry, entity);
            }

            static void OnTransformDestroyed(entt::registry& registry, entt::entity entity) {
                auto& propagation = registry.ctx().get<TransformPropagationState>();
                propagation.Dirty.remove(entity);
                propagation.PublishedChanges.remove(entity);
                if (propagation.SuppressHierarchyDirtyDepth == 0 &&
                    registry.all_of<HierarchyComponent>(entity)) {
                    propagation.HierarchyDirty = true;
                }
            }
        };

        struct ScopedSuppressHierarchyDirty {
            TransformPropagationState& State;
            explicit ScopedSuppressHierarchyDirty(entt::registry& registry)
                : State(registry.ctx().get<TransformPropagationState>()) {
                ++State.SuppressHierarchyDirtyDepth;
            }
            ~ScopedSuppressHierarchyDirty() {
                if (State.SuppressHierarchyDirtyDepth > 0) --State.SuppressHierarchyDirtyDepth;
            }
        };
    }

    namespace Detail {
        std::vector<SceneData*>& LiveScenes();
        std::map<std::string, SceneExtensionRegistry::Factory>& ExtensionFactories();
        std::uint64_t NextSceneInstance();
    }

    SceneData::SceneData() {
        m_Registry.ctx().emplace<EntityUUIDIndex>();
        m_Registry.on_construct<IDComponent>().connect<&SceneData::IndexEntityID>();
        m_Registry.on_destroy<IDComponent>().connect<&SceneData::UnindexEntityID>();
        m_Registry.ctx().emplace<TransformPropagationState>();
        m_Registry.on_construct<TransformComponent>().connect<&TransformPropagationState::OnTransformConstructed>();
        m_Registry.on_destroy<TransformComponent>().connect<&TransformPropagationState::OnTransformDestroyed>();
        m_Registry.on_update<TransformComponent>().connect<&TransformPropagationState::OnLocalChanged>();
        m_Registry.on_construct<HierarchyComponent>().connect<&TransformPropagationState::OnTopologyChanged>();
        m_Registry.on_destroy<HierarchyComponent>().connect<&TransformPropagationState::OnTopologyChanged>();
        m_Registry.on_update<HierarchyComponent>().connect<&TransformPropagationState::OnTopologyChanged>();
        m_CommandBuffer = std::make_unique<SceneCommandBuffer>();
        m_InstanceId = Detail::NextSceneInstance();
        for (const auto& [key, factory] : Detail::ExtensionFactories()) m_Extensions.emplace(key, factory(*this));
        Detail::LiveScenes().push_back(this);
    }

    SceneData::~SceneData() {
        Clear();
        m_Extensions.clear();
        std::erase(Detail::LiveScenes(), this);
    }

    Entity SceneData::CreateEntity(const std::string& name) {
        return CreateEntityWithUUID(UUID(), name);
    }

    Entity SceneData::CreateEntityWithUUID(UUID uuid, const std::string& name) {
        if (!CanMutate() || m_Registry.ctx().get<EntityUUIDIndex>().contains(uuid)) return {};
        Entity entity = { m_Registry.create(), this };
        entity.AddComponent<IDComponent>(uuid);
        entity.AddComponent<TagComponent>(name.empty() ? "Entity" : name);
        entity.AddComponent<TransformComponent>();
        {
            ScopedSuppressHierarchyDirty suppress(m_Registry);
            entity.AddComponent<HierarchyComponent>();
        }
        entity.AddComponent<EntityStateComponent>();
        entity.AddComponent<LayerComponent>();
        ++m_SceneGeneration;
        return entity;
    }

    void SceneData::Clear() {
        if (!CanMutate()) return;
        ClearExtensions();
        ClearData();
    }
    void SceneData::ClearData() {
        if (!CanMutate()) return;
        m_InstanceId = Detail::NextSceneInstance();
        m_Lifetime->Epoch.fetch_add(1);
        if (m_CommandBuffer) {
            m_CommandBuffer->Clear();
        }
        m_SceneGeneration++;
        m_TransformRevision++;
        m_EffectiveTransformRevision++;

        m_Registry.ctx().erase<WorldPartitionDocument>();
        m_Registry.clear();
        auto& propagation = m_Registry.ctx().get<TransformPropagationState>();
        propagation.Dirty.clear();
        propagation.PublishedChanges.clear();
        for (auto& changeBuffer : propagation.Changes) changeBuffer.clear();
        propagation.HierarchyDirty = false;
    }

    Entity SceneData::GetEntityByUUID(UUID uuid) {
        const auto entity = FindEntityHandleByUUID(uuid);
        return entity == entt::null ? Entity{} : Entity{entity, this};
    }

    entt::entity SceneData::FindEntityHandleByUUID(UUID uuid) const {
        const auto& index = m_Registry.ctx().get<EntityUUIDIndex>();
        const auto it = index.find(uuid);
        return it == index.end() ? entt::null : it->second;
    }

    void SceneData::IndexEntityID(entt::registry& registry, entt::entity entity) {
        registry.ctx().get<EntityUUIDIndex>().try_emplace(registry.get<IDComponent>(entity).ID, entity);
    }

    void SceneData::UnindexEntityID(entt::registry& registry, entt::entity entity) {
        auto& index = registry.ctx().get<EntityUUIDIndex>();
        const auto it = index.find(registry.get<IDComponent>(entity).ID);
        if (it != index.end() && it->second == entity) index.erase(it);
    }

    bool SceneData::RestoreEntityUUID(entt::registry& registry, entt::entity entity, UUID uuid) {
        auto* identity = registry.try_get<IDComponent>(entity);
        if (identity && identity->ID == uuid) return true;
        if (auto* index = registry.ctx().find<EntityUUIDIndex>()) {
            // A same-scene snapshot applied to a clone keeps the clone's identity.
            if (index->contains(uuid)) return identity != nullptr;
            if (identity) {
                index->emplace(uuid, entity);
                UnindexEntityID(registry, entity);
            }
        }
        if (identity) registry.patch<IDComponent>(entity, [uuid](auto& value) { value.ID = uuid; });
        else registry.emplace<IDComponent>(entity, uuid);
        return true;
    }

    Entity SceneData::InstantiatePrefab(const std::filesystem::path& filepath, const glm::vec3& spawnPosition) {
        (void)filepath;
        (void)spawnPosition;
        return {};
    }

    void SceneData::DestroyEntity(Entity entity) {
        if (!CanMutate() || !entity || entity.GetSceneData() != this || !m_Destroying.insert(entity).second) return;

        entt::entity entityID = (entt::entity)entity;

        // 1. Recursive child destruction: make a safe copy of children list before recursion
        if (m_Registry.all_of<HierarchyComponent>(entityID)) {
            auto childrenCopy = m_Registry.get<HierarchyComponent>(entityID).Children;
            for (auto childID : childrenCopy) {
                if (m_Registry.valid(childID) && m_Registry.all_of<HierarchyComponent>(childID) && m_Registry.get<HierarchyComponent>(childID).Parent == entityID) {
                    DestroyEntity(Entity{ childID, this });
                }
            }
        }

        DestroyEntityData(entity);
        m_Destroying.erase(entityID);
    }

    void SceneData::DestroyEntityData(Entity entity, bool notifyExtensions) {
        const auto entityID = static_cast<entt::entity>(entity);
        if (notifyExtensions) DestroyExtensions(entity);

        // 2. Unlink from parent's children vector if parent exists
        bool leafAfterUnlink = true;
        if (m_Registry.all_of<HierarchyComponent>(entityID)) {
            const auto& hc = m_Registry.get<HierarchyComponent>(entityID);
            entt::entity parentID = hc.Parent;
            if (parentID != entt::null && m_Registry.valid(parentID)) {
                if (m_Registry.all_of<HierarchyComponent>(parentID)) {
                    auto& parentHC = m_Registry.get<HierarchyComponent>(parentID);
                    auto it = std::find(parentHC.Children.begin(), parentHC.Children.end(), entityID);
                    if (it != parentHC.Children.end()) {
                        parentHC.Children.erase(it);
                    }
                }
            }
            for (auto childID : hc.Children) {
                if (m_Registry.valid(childID)) {
                    leafAfterUnlink = false;
                    break;
                }
            }
        }

        if (leafAfterUnlink) {
            ScopedSuppressHierarchyDirty suppress(m_Registry);
            m_Registry.destroy(entityID);
        } else {
            m_Registry.destroy(entityID);
        }
        m_SceneGeneration++;
        m_TransformRevision++;
        m_EffectiveTransformRevision++;
    }

    Entity SceneData::DuplicateEntity(Entity entity) {
        if (!CanMutate() || !entity || entity.GetSceneData() != this || !CanCopyExtensions(entity)) return {};

        std::string name = "Entity";
        if (entity.HasComponent<TagComponent>()) {
            name = entity.GetComponent<TagComponent>().Tag + " (Copy)";
        }

        Entity newEntity = CreateEntity(name);
        entt::entity srcID = (entt::entity)entity;
        entt::entity dstID = (entt::entity)newEntity;

        std::unordered_map<UUID, entt::entity> uuidMap;
        uuidMap[entity.GetUUID()] = dstID;

        ComponentCopyContext ctx{
            m_Registry,
            dstID,
            m_Registry,
            srcID,
            uuidMap
        };

        // Deep copy components via ComponentCodecRegistry
        ComponentCodecRegistry::Get().CopyAllComponents(ctx);
        newEntity.GetComponent<TagComponent>().Tag = name;
        if (!CopyExtensions(newEntity, entity, {{static_cast<std::uint64_t>(entity.GetUUID()), static_cast<std::uint64_t>(newEntity.GetUUID())}})) {
            DestroyEntity(newEntity); return {};
        }

        // Preserve parent link if entity is parented
        if (entity.HasComponent<HierarchyComponent>()) {
            const auto& srcHC = entity.GetComponent<HierarchyComponent>();
            if (srcHC.Parent != entt::null && m_Registry.valid(srcHC.Parent)) {
                Entity parentEntity{ srcHC.Parent, this };
                newEntity.SetParent(parentEntity, false);
                auto& dstHC = newEntity.GetComponent<HierarchyComponent>();
                dstHC.InheritTransform = srcHC.InheritTransform;
                dstHC.InheritScale = srcHC.InheritScale;
            }
        }

        m_SceneGeneration++;
        m_TransformRevision++;
        m_EffectiveTransformRevision++;
        PropagateEntityState(newEntity.GetUUID());
        return newEntity;
    }

    glm::mat4 SceneData::GetWorldTransform(entt::entity entityID) const {
        if (!m_Registry.valid(entityID)) return glm::mat4(1.0f);
        if (!m_Registry.all_of<TransformComponent>(entityID)) return glm::mat4(1.0f);

        return m_Registry.get<TransformComponent>(entityID).WorldMatrix;
    }

    glm::mat4 SceneData::RecomputeWorldTransform(entt::entity entityID) {
        if (!CanMutate()) return GetWorldTransform(entityID);
        // A single-entity query/reparent must not evaluate and enqueue the whole
        // scene. Publish only its ancestor path; phase boundaries publish the
        // complete forest after a batch of authored edits.
        std::vector<entt::entity> path;
        std::unordered_set<entt::entity> visited;
        auto current = entityID;
        while (m_Registry.valid(current) && m_Registry.all_of<TransformComponent>(current)) {
            path.push_back(current);
            visited.insert(current);
            if (!m_Registry.all_of<HierarchyComponent>(current)) break;
            auto& hierarchy = m_Registry.get<HierarchyComponent>(current);
            const auto parent = hierarchy.Parent;
            if (parent == entt::null) break;
            if (!m_Registry.valid(parent) || !m_Registry.all_of<TransformComponent>(parent) || visited.count(parent)) {
                hierarchy.Parent = entt::null;
                MarkHierarchyDirty();
                break;
            }
            current = parent;
        }
        glm::mat4 world(1.0f);
        glm::dvec3 worldPosD(0.0);
        bool anyMatrixChanged = false;
        for (auto it = path.rbegin(); it != path.rend(); ++it) {
            if (m_Registry.all_of<HierarchyComponent>(*it)) {
                const auto& hc = m_Registry.get<HierarchyComponent>(*it);
                if (!hc.InheritTransform) {
                    worldPosD = glm::dvec3(0.0);
                }
                world = InheritedParentTransform(world, hc);
            }
            auto& transform = m_Registry.get<TransformComponent>(*it);
            const glm::dvec3 localPosD = transform.GetLocalTranslationD();
            if (transform.UseDoubleTranslation && transform.Translation != glm::vec3(transform.TranslationD)) {
                transform.TranslationD = localPosD;
                transform.UseDoubleTranslation = false;
            } else if (!transform.UseDoubleTranslation) {
                transform.TranslationD = localPosD;
            }
            const glm::mat4 nextLocal = transform.GetLocalTransform();
            glm::mat4 nextWorld = world * nextLocal;
            const glm::dvec3 nextWorldPosD = worldPosD + glm::dvec3(glm::dmat3(world) * localPosD);
            nextWorld[3] = glm::vec4(glm::vec3(nextWorldPosD), 1.0f);
            if (!(nextLocal == transform.LocalMatrix &&
                  nextWorld == transform.WorldMatrix &&
                  nextWorldPosD == transform.WorldTranslationD)) {
                transform.LocalMatrix = nextLocal;
                transform.WorldMatrix = nextWorld;
                transform.WorldTranslationD = nextWorldPosD;
                ++transform.TransformEpoch;
                auto& propagation = m_Registry.ctx().get<TransformPropagationState>();
                if (!propagation.Changes.empty() && !propagation.PublishedChanges.contains(*it)) {
                    propagation.PublishedChanges.push(*it);
                }
                MarkTransformDirty(*it);
                anyMatrixChanged = true;
            }
            world = transform.WorldMatrix;
            worldPosD = transform.WorldTranslationD;
        }
        if (!path.empty()) {
            ++m_TransformRevision;
            if (anyMatrixChanged) ++m_EffectiveTransformRevision;
        }
        return GetWorldTransform(entityID);
    }

    void SceneData::UpdateWorldTransforms() {
        UpdateWorldTransformsParallel(64);
    }

    void SceneData::UpdateWorldTransformsParallel(u32 minBatchSize) {
        PropagateWorldTransforms(minBatchSize, {});
    }

    void SceneData::UpdateWorldTransformsWithLocalEdits(
        const std::function<void(entt::entity, const glm::mat4&)>& editLocal) {
        PropagateWorldTransforms(64, editLocal);
    }

    void SceneData::MarkTransformDirty(entt::entity entityID) {
        if (!IsOwnerThread() || !m_Registry.valid(entityID) || !m_Registry.all_of<TransformComponent>(entityID)) return;
        TransformPropagationState::OnLocalChanged(m_Registry, entityID);
    }

    void SceneData::MarkTransformsDirtyBatch(const entt::entity* entities, uint32_t count) {
        if (!IsOwnerThread() || !entities || count == 0u) return;
        auto& dirty = m_Registry.ctx().get<TransformPropagationState>().Dirty;
        const auto& transformPool = m_Registry.storage<TransformComponent>();
        for (uint32_t i = 0u; i < count; ++i) {
            const entt::entity e = entities[i];
            if (transformPool.contains(e) && !dirty.contains(e)) {
                dirty.push(e);
            }
        }
    }

    void SceneData::MarkHierarchyDirty() {
        if (IsOwnerThread()) {
            auto& propagation = m_Registry.ctx().get<TransformPropagationState>();
            if (propagation.SuppressHierarchyDirtyDepth == 0) propagation.HierarchyDirty = true;
        }
    }

    void SceneData::SetWorldOrigin(const glm::dvec3& originD) noexcept {
        if (m_WorldOrigin.OriginD != originD) {
            m_WorldOrigin.OriginD = originD;
            ++m_WorldOrigin.Generation;
        }
    }

    bool SceneData::SetLocalTransform(entt::entity entityID, const glm::vec3& translation,
        const glm::quat& rotation, const glm::vec3& scale) {
        if (!IsOwnerThread() || !m_Registry.valid(entityID)) return false;
        auto* transform = m_Registry.try_get<TransformComponent>(entityID);
        if (!transform) return false;
        if (!transform->UseDoubleTranslation &&
            transform->Translation == translation && transform->Rotation == rotation && transform->Scale == scale) {
            return true;
        }
        transform->Translation = translation;
        transform->TranslationD = glm::dvec3(translation);
        transform->UseDoubleTranslation = false;
        transform->Rotation = rotation;
        transform->Scale = scale;
        MarkTransformDirty(entityID);
        return true;
    }

    void SceneData::SetTransformReconciliationEnabled(bool enabled) {
        if (IsOwnerThread()) m_Registry.ctx().get<TransformPropagationState>().ReconciliationEnabled = enabled;
    }

    TransformPropagationMetrics SceneData::GetTransformPropagationMetrics() const {
        return m_Registry.ctx().get<TransformPropagationState>().Metrics;
    }

    void SceneData::EnableWorldTransformChangeTracking() {
        auto& changes = m_Registry.ctx().get<TransformPropagationState>().Changes;
        if (changes.empty()) changes.resize(1);
    }

    void SceneData::ConsumeWorldTransformChanges(const std::function<void(entt::entity)>& consume) {
        auto& published = m_Registry.ctx().get<TransformPropagationState>().PublishedChanges;
        for (auto entity : published) consume(entity);
        published.clear();
    }

    void SceneData::PropagateWorldTransforms(u32 minBatchSize,
        const std::function<void(entt::entity, const glm::mat4&)>& editLocal) {
        if (!CanMutate()) return;
        auto& propagation = m_Registry.ctx().get<TransformPropagationState>();
        auto* changes = propagation.Changes.empty() ? nullptr : &propagation.Changes;
        const size_t requiredSlots = std::max<size_t>(1u, static_cast<size_t>(JobSystem::GetSchedulerThreadCapacity()));
        if (changes && changes->size() < requiredSlots) {
            changes->resize(requiredSlots);
        }
        bool anyChanged;
        if (propagation.HierarchyDirty || propagation.ReconciliationEnabled) {
            if (propagation.ReconciliationEnabled) ++propagation.Metrics.AuditPasses;
            ++propagation.Metrics.HierarchyRebuilds;
            propagation.Metrics.VisitedTransforms += m_Registry.view<TransformComponent>().size();
            anyChanged = ParallelECS::UpdateWorldTransforms(m_Registry, minBatchSize, editLocal, changes);
            propagation.HierarchyDirty = false;
        } else {
            anyChanged = ParallelECS::UpdateDirtyWorldTransforms(m_Registry, propagation.Dirty, minBatchSize,
                propagation.Metrics.VisitedTransforms, editLocal, changes);
        }
        propagation.Dirty.clear();
        if (changes) {
            for (auto& buffer : *changes) {
                for (auto entity : buffer) {
                    if (!propagation.PublishedChanges.contains(entity)) propagation.PublishedChanges.push(entity);
                }
                buffer.clear();
            }
        }
        ++m_TransformRevision;
        if (anyChanged) ++m_EffectiveTransformRevision;
    }

    void SceneData::SetParent(Entity child, Entity parent, bool keepWorldPosition) {
        if (!CanMutate() || !child || child.GetSceneData() != this) return;

        entt::entity childID = (entt::entity)child;
        entt::entity parentID = parent ? (entt::entity)parent : entt::null;

        if (childID == parentID) return;

        // Prevent cross-scene parenting
        if (parent && parent.GetSceneData() != this) return;

        // Prevent parenting to a descendant (cycle detection)
        if (parent && parent.IsChildOf(child)) return;

        if (!m_Registry.all_of<HierarchyComponent>(childID)) {
            ScopedSuppressHierarchyDirty suppress(m_Registry);
            m_Registry.emplace<HierarchyComponent>(childID);
        }

        // Keep World Position Stays: cache current world transform before modifying hierarchy
        glm::mat4 currentWorld = glm::mat4(1.0f);
        if (keepWorldPosition) {
            currentWorld = RecomputeWorldTransform(childID);
        }
        auto& childHC = m_Registry.get<HierarchyComponent>(childID);

        // Unlink from old parent if any
        entt::entity oldParentID = entt::null;
        if (childHC.Parent != entt::null && m_Registry.valid(childHC.Parent)) {
            oldParentID = childHC.Parent;
            if (m_Registry.all_of<HierarchyComponent>(childHC.Parent)) {
                auto& oldParentHC = m_Registry.get<HierarchyComponent>(childHC.Parent);
                auto it = std::find(oldParentHC.Children.begin(), oldParentHC.Children.end(), childID);
                if (it != oldParentHC.Children.end()) {
                    oldParentHC.Children.erase(it);
                }
            }
        }

        const bool parentChanged = (childHC.Parent != parentID);
        if (parentChanged) {
            MarkTransformDirty(childID);
            ++m_SceneGeneration;
            ++m_EffectiveTransformRevision;
        }
        childHC.Parent = parentID;

        // Link into new parent's children vector
        if (parentID != entt::null && m_Registry.valid(parentID)) {
            if (!m_Registry.all_of<HierarchyComponent>(parentID)) {
                ScopedSuppressHierarchyDirty suppress(m_Registry);
                m_Registry.emplace<HierarchyComponent>(parentID);
            }
            auto& newParentHC = m_Registry.get<HierarchyComponent>(parentID);
            if (std::find(newParentHC.Children.begin(), newParentHC.Children.end(), childID) == newParentHC.Children.end()) {
                newParentHC.Children.push_back(childID);
            }
        }

        // Apply World Position Stays: compute new local transform from currentWorld and parent's world
        if (keepWorldPosition && m_Registry.all_of<TransformComponent>(childID)) {
            auto& childTC = m_Registry.get<TransformComponent>(childID);
            if (parentID != entt::null && m_Registry.valid(parentID)) {
                glm::mat4 parentWorld = RecomputeWorldTransform(parentID);
                glm::mat4 invParentWorld = glm::inverse(InheritedParentTransform(parentWorld, m_Registry.get<HierarchyComponent>(childID)));
                glm::mat4 newLocal = invParentWorld * currentWorld;

                glm::vec3 skew;
                glm::vec4 perspective;
                glm::decompose(newLocal, childTC.Scale, childTC.Rotation, childTC.Translation, skew, perspective);
            } else {
                glm::vec3 skew;
                glm::vec4 perspective;
                glm::decompose(currentWorld, childTC.Scale, childTC.Rotation, childTC.Translation, skew, perspective);
            }
            childTC.LocalMatrix = childTC.GetTransform();
        }

        RecomputeWorldTransform(childID);
        if (parentChanged) OnEntityReparented(childID, oldParentID, parentID);
        if (m_Registry.valid(childID) && m_Registry.all_of<IDComponent>(childID)) {
            PropagateEntityState(m_Registry.get<IDComponent>(childID).ID);
        }
    }

    SceneCommandBuffer& SceneData::GetCommandBuffer() {
        if (!m_CommandBuffer) {
            m_CommandBuffer = std::make_unique<SceneCommandBuffer>();
        }
        return *m_CommandBuffer;
    }

    void SceneData::ExecuteCommandBuffer() {
        if (!CanMutate()) return;
        if (m_CommandBuffer) {
            m_CommandBuffer->Execute(*this);
        }
    }

    std::shared_ptr<SceneData> SceneData::Copy(const std::shared_ptr<SceneData>& other) {
        if (!other || !other->CanMutate()) return nullptr;
        for (auto entity : other->m_Registry.view<IDComponent>()) if (!other->CanCopyExtensions(Entity{entity, other.get()})) return nullptr;

        std::shared_ptr<SceneData> newScene = std::make_shared<SceneData>();
        if (const auto* world = WorldPartitionDocument::Get(*other); world && !world->Apply(*newScene))
            return nullptr;

        // Map old UUID to new Entity handle
        std::unordered_map<UUID, entt::entity> entMap;

        // Pass 1: Clone all entities preserving exact UUID and Tag
        auto idView = other->m_Registry.view<IDComponent>();
        for (auto srcEntityID : idView) {
            UUID uuid = other->m_Registry.get<IDComponent>(srcEntityID).ID;
            std::string name = "Entity";
            if (other->m_Registry.all_of<TagComponent>(srcEntityID)) {
                name = other->m_Registry.get<TagComponent>(srcEntityID).Tag;
            }

            Entity dstEntity = newScene->CreateEntityWithUUID(uuid, name);
            entMap[uuid] = (entt::entity)dstEntity;
        }

        // Pass 2: Deep copy all components via ComponentCodecRegistry
        std::unordered_map<std::uint64_t, std::uint64_t> extensionRemap;
        for (const auto& [uuid, entity] : entMap) extensionRemap.emplace(static_cast<std::uint64_t>(uuid), static_cast<std::uint64_t>(uuid));
        for (auto srcEntityID : idView) {
            UUID uuid = other->m_Registry.get<IDComponent>(srcEntityID).ID;
            entt::entity dstEntityID = entMap[uuid];

            ComponentCopyContext ctx{
                newScene->m_Registry,
                dstEntityID,
                other->m_Registry,
                srcEntityID,
                entMap
            };

            ComponentCodecRegistry::Get().CopyAllComponents(ctx);
            if (!newScene->CopyExtensions(Entity{dstEntityID, newScene.get()}, Entity{srcEntityID, other.get()}, extensionRemap)) return nullptr;
        }

        // Pass 3: Remap Hierarchy Relationships using UUID mapping
        for (auto srcEntityID : idView) {
            UUID uuid = other->m_Registry.get<IDComponent>(srcEntityID).ID;
            Entity dstEntity{ entMap[uuid], newScene.get() };

            if (other->m_Registry.all_of<HierarchyComponent>(srcEntityID)) {
                const auto& srcHc = other->m_Registry.get<HierarchyComponent>(srcEntityID);
                if (srcHc.Parent != entt::null && other->m_Registry.valid(srcHc.Parent)) {
                    UUID parentUUID = other->m_Registry.get<IDComponent>(srcHc.Parent).ID;
                    auto it = entMap.find(parentUUID);
                    if (it != entMap.end()) {
                        dstEntity.SetParent(Entity{ it->second, newScene.get() }, false);
                        if (dstEntity.HasComponent<HierarchyComponent>()) {
                            dstEntity.GetComponent<HierarchyComponent>().InheritTransform = srcHc.InheritTransform;
                            dstEntity.GetComponent<HierarchyComponent>().InheritScale = srcHc.InheritScale;
                        }
                    }
                }
            }
        }

        newScene->PropagateEntityState();
        newScene->UpdateWorldTransforms();
        return newScene;
    }

    void SceneData::PropagateEntityState(UUID rootId) {
        std::unordered_set<entt::entity> visited;
        auto propagateNode = [&](auto& self, entt::entity id, bool parentEnabled, bool parentVisible) -> void {
            if (id == entt::null || !m_Registry.valid(id) || !visited.insert(id).second) return;

            bool effectiveEnabled = parentEnabled;
            bool effectiveVisible = parentVisible;
            if (m_Registry.all_of<EntityStateComponent>(id)) {
                auto& state = m_Registry.get<EntityStateComponent>(id);
                const bool prevEnabled = state.EnabledInHierarchy;
                const bool prevVisible = state.VisibleInHierarchy;
                state.EnabledInHierarchy = parentEnabled && state.EnabledSelf;
                state.VisibleInHierarchy = parentVisible && state.VisibleSelf;
                effectiveEnabled = state.EnabledInHierarchy;
                effectiveVisible = state.VisibleInHierarchy;
                if (prevEnabled != state.EnabledInHierarchy || prevVisible != state.VisibleInHierarchy) {
                    OnEntityEffectiveStateChanged(Entity{ id, this });
                }
            }

            if (m_Registry.all_of<HierarchyComponent>(id)) {
                const auto childrenCopy = m_Registry.get<HierarchyComponent>(id).Children;
                for (entt::entity childID : childrenCopy) {
                    self(self, childID, effectiveEnabled, effectiveVisible);
                }
            }
        };

        if (rootId == UUID(0)) {
            std::vector<entt::entity> roots;
            auto view = m_Registry.view<IDComponent>();
            for (auto entityID : view) {
                bool isRoot = true;
                if (m_Registry.all_of<HierarchyComponent>(entityID)) {
                    const entt::entity p = m_Registry.get<HierarchyComponent>(entityID).Parent;
                    if (p != entt::null && m_Registry.valid(p)) isRoot = false;
                }
                if (isRoot) roots.push_back(entityID);
            }
            for (entt::entity r : roots) {
                propagateNode(propagateNode, r, true, true);
            }
            return;
        }

        Entity rootEntity = GetEntityByUUID(rootId);
        if (!rootEntity) return;
        const entt::entity rootHandle = static_cast<entt::entity>(rootEntity);
        bool parentEnabled = true;
        bool parentVisible = true;
        if (m_Registry.all_of<HierarchyComponent>(rootHandle)) {
            const entt::entity parentID = m_Registry.get<HierarchyComponent>(rootHandle).Parent;
            if (parentID != entt::null && m_Registry.valid(parentID) && m_Registry.all_of<EntityStateComponent>(parentID)) {
                const auto& pState = m_Registry.get<EntityStateComponent>(parentID);
                parentEnabled = pState.EnabledInHierarchy;
                parentVisible = pState.VisibleInHierarchy;
            }
        }
        propagateNode(propagateNode, rootHandle, parentEnabled, parentVisible);
    }

    void SceneData::SetEntityEnabled(Entity entity, bool enabled) {
        if (!CanMutate() || !entity || entity.GetSceneData() != this) return;
        auto& state = entity.HasComponent<EntityStateComponent>()
            ? entity.GetComponent<EntityStateComponent>()
            : entity.AddComponent<EntityStateComponent>();
        if (state.EnabledSelf == enabled) return;
        state.EnabledSelf = enabled;
        ++m_SceneGeneration;
        PropagateEntityState(entity.GetUUID());
    }

    void SceneData::SetEntityVisible(Entity entity, bool visible) {
        if (!CanMutate() || !entity || entity.GetSceneData() != this) return;
        auto& state = entity.HasComponent<EntityStateComponent>()
            ? entity.GetComponent<EntityStateComponent>()
            : entity.AddComponent<EntityStateComponent>();
        if (state.VisibleSelf == visible) return;
        state.VisibleSelf = visible;
        ++m_SceneGeneration;
        PropagateEntityState(entity.GetUUID());
    }

    void SceneData::SetEntityHiddenInGame(Entity entity, bool hiddenInGame) {
        if (!CanMutate() || !entity || entity.GetSceneData() != this) return;
        auto& state = entity.HasComponent<EntityStateComponent>()
            ? entity.GetComponent<EntityStateComponent>()
            : entity.AddComponent<EntityStateComponent>();
        if (state.HiddenInGame == hiddenInGame) return;
        state.HiddenInGame = hiddenInGame;
        ++m_SceneGeneration;
        OnEntityEffectiveStateChanged(entity);
    }

    void SceneData::SetEntityEditorOnly(Entity entity, bool editorOnly) {
        if (!CanMutate() || !entity || entity.GetSceneData() != this) return;
        auto& state = entity.HasComponent<EntityStateComponent>()
            ? entity.GetComponent<EntityStateComponent>()
            : entity.AddComponent<EntityStateComponent>();
        if (state.EditorOnly == editorOnly) return;
        state.EditorOnly = editorOnly;
        ++m_SceneGeneration;
        OnEntityEffectiveStateChanged(entity);
    }

    void SceneData::SetEntityLayer(Entity entity, u8 layer) {
        if (!CanMutate() || !entity || entity.GetSceneData() != this) return;
        const u8 clamped = LayerComponent::ClampLayer(layer);
        auto& lc = entity.HasComponent<LayerComponent>()
            ? entity.GetComponent<LayerComponent>()
            : entity.AddComponent<LayerComponent>();
        if (lc.Layer == clamped) return;
        lc.Layer = clamped;
        ++m_SceneGeneration;
        OnEntityLayerChanged(entity, clamped);
    }

    u8 SceneData::GetEntityLayer(Entity entity) const {
        if (!entity || entity.GetSceneData() != this || !entity.HasComponent<LayerComponent>()) return 0;
        return LayerComponent::ClampLayer(entity.GetComponent<LayerComponent>().Layer);
    }

    bool SceneData::IsEntityActiveInHierarchy(Entity entity) const {
        if (!entity || entity.GetSceneData() != this) return false;
        if (!entity.HasComponent<EntityStateComponent>()) return true;
        return entity.GetComponent<EntityStateComponent>().EnabledInHierarchy;
    }

    bool SceneData::IsEntityVisibleInHierarchy(Entity entity) const {
        if (!entity || entity.GetSceneData() != this) return false;
        if (!entity.HasComponent<EntityStateComponent>()) return true;
        const auto& state = entity.GetComponent<EntityStateComponent>();
        return state.EnabledInHierarchy && state.VisibleInHierarchy;
    }

    std::vector<Entity> SceneData::FindEntitiesByGameplayTag(std::string_view tag, bool includeSubtags) {
        std::vector<Entity> matches;
        if (tag.empty()) return matches;
        auto view = m_Registry.view<GameplayTagComponent>();
        for (auto entityID : view) {
            const auto& gtc = view.get<GameplayTagComponent>(entityID);
            if (includeSubtags ? gtc.HasTagPrefix(tag) : gtc.HasTag(tag)) {
                matches.emplace_back(entityID, this);
            }
        }
        return matches;
    }

    std::vector<Entity> SceneData::FindEntitiesInLayer(u8 layer) {
        std::vector<Entity> matches;
        const u8 clamped = LayerComponent::ClampLayer(layer);
        auto view = m_Registry.view<IDComponent>();
        for (auto entityID : view) {
            const u8 entityLayer = m_Registry.all_of<LayerComponent>(entityID)
                ? LayerComponent::ClampLayer(m_Registry.get<LayerComponent>(entityID).Layer)
                : 0;
            if (entityLayer == clamped) {
                matches.emplace_back(entityID, this);
            }
        }
        return matches;
    }

    void SceneData::OnEntityEffectiveStateChanged(Entity entity) { (void)entity; }
    void SceneData::OnEntityLayerChanged(Entity entity, u8 newLayer) { (void)entity; (void)newLayer; }

    void SceneData::StorePassiveSection(Entity entity, const std::string& sectionName, const std::vector<std::string>& lines) {
        if (!CanMutate() || !entity || entity.GetSceneData() != this) return;
        if (!m_PassiveOnlyDocument && DeserializeExtension(entity, sectionName, lines)) return;

        auto& pec = entity.HasComponent<PassiveExtensionComponent>()
            ? entity.GetComponent<PassiveExtensionComponent>()
            : entity.AddComponent<PassiveExtensionComponent>();

        pec.Sections.push_back({ sectionName, lines });
    }

    const std::vector<UnknownComponentSection>* SceneData::GetPassiveSections(Entity entity) const {
        if (!entity || entity.GetSceneData() != this) return nullptr;
        if (!m_Registry.all_of<PassiveExtensionComponent>((entt::entity)entity)) return nullptr;

        return &m_Registry.get<PassiveExtensionComponent>((entt::entity)entity).Sections;
    }

    bool SceneData::HasPassiveSections(Entity entity) const {
        if (!entity || !m_Registry.valid(entity)) return false;
        if (!m_Registry.all_of<PassiveExtensionComponent>((entt::entity)entity)) return false;

        return !m_Registry.get<PassiveExtensionComponent>((entt::entity)entity).Sections.empty();
    }

    bool SceneData::CanMutate() const {
        if (std::this_thread::get_id() == m_OwnerThread && JobSystem::GetActiveTaskDepth() == 0 && m_IterationDepth == 0) return true;
        KITE_CORE_ERROR("Scene mutation rejected outside an owner-thread boundary; record a scene command instead");
        return false;
    }

    void SceneData::DestroyEntityWithPhysics(Entity entity, PhysicsScene*) {
        DestroyEntity(entity);
    }

}
