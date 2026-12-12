#include <Kite/Scene.hpp>
#include <Kite/WorldPartitionDocument.hpp>
#include <Kite/WorldStream.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/SceneSpatialGrid.hpp>
#include <Kite/SceneSignificance.hpp>
#include <Kite/SceneScheduler.hpp>
#include <Kite/SceneInterpolation.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/JointComponents.hpp>
#include <Kite/RagdollComponent.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/AudioComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/BuiltinMesh.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/Input.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/SceneNavigationBridge.hpp>
#include <Kite/WindComponents.hpp>
#include <Kite/WindField.hpp>
#include <Kite/MaterialParameterCollection.hpp>
#include <Kite/Navigation/NavigationWorld.hpp>
#include <Kite/Navigation/NavMeshBaker.hpp>
#include <Kite/SceneJointBridge.hpp>
#include <Kite/SceneRagdollBridge.hpp>
#include <Kite/PhysicsRagdoll.hpp>
#include <Kite/SceneAudioBridge.hpp>
#include <Kite/SceneScriptBridge.hpp>
#include <Kite/SceneCharacterBridge.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/SceneAnimationSystem.hpp>
#include <Kite/CameraDirector.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/SceneCommandBuffer.hpp>
#include <Kite/SimulationClock.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
#include <Kite/Log.hpp>
#include <algorithm>
#include <chrono>

namespace Kite {
    namespace {
        struct PhaseTimer {
            using Clock = std::chrono::steady_clock;
            SimulationPhaseTiming* Timing;
            Clock::time_point Start;

            explicit PhaseTimer(SimulationPhaseTiming* timing)
                : Timing(timing), Start(timing ? Clock::now() : Clock::time_point{}) {}

            ~PhaseTimer() {
                if (!Timing) return;
                ++Timing->Invocations;
                Timing->TotalNanoseconds += static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - Start).count());
            }
        };
    }

    Scene::Scene()
        : SceneData(),
          m_VFXSystem(std::make_unique<SceneVFXSystem>()),
          m_SpatialGrid(std::make_unique<SceneSpatialGrid>()),
          m_Significance(std::make_unique<SceneSignificance>(*this)),
          m_Scheduler(std::make_unique<SceneScheduler>(*this)),
          m_TransformHistory(std::make_unique<SceneTransformHistory>()),
          m_NavigationWorld(std::make_unique<Navigation::NavigationWorld>()),
          m_WindField(std::make_unique<WindField>()) {
        ScenePhysicsBridge::InitializeBodyIndex(*this);
        EnableWorldTransformChangeTracking();
        m_Registry.on_construct<TransformComponent>().connect<&Scene::QueueSpatialEntity>(*this);
        m_Registry.on_construct<IDComponent>().connect<&Scene::QueueSpatialEntity>(*this);
        m_Registry.on_update<IDComponent>().connect<&Scene::QueueSpatialEntity>(*this);
        m_Registry.on_destroy<TransformComponent>().connect<&Scene::RemoveSpatialEntity>(*this);
        m_Registry.on_destroy<IDComponent>().connect<&Scene::RemoveSpatialEntity>(*this);
        m_Registry.on_construct<MeshInstance3D>().connect<&Scene::QueueSpatialEntity>(*this);
        m_Registry.on_update<MeshInstance3D>().connect<&Scene::QueueSpatialEntity>(*this);
        m_Registry.on_destroy<MeshInstance3D>().connect<&Scene::QueueSpatialEntity>(*this);
        m_Registry.on_construct<SkeletalMeshComponent>().connect<&Scene::QueueSpatialEntity>(*this);
        m_Registry.on_update<SkeletalMeshComponent>().connect<&Scene::QueueSpatialEntity>(*this);
        m_Registry.on_destroy<SkeletalMeshComponent>().connect<&Scene::QueueSpatialEntity>(*this);
        ScriptHotReloadManager::Get().RegisterScene(this);
        RegisterRuntimeComponentCodecs();
        MaterialCache::SetUUIDPathResolver([](UUID id) { return AssetManager::GetAssetPath(id); });
        MaterialCache::SetPathUUIDResolver([](const std::filesystem::path& p) { return AssetManager::GetAssetUUID(p); });
    }

    Scene::~Scene() {
        Clear();
        m_Registry.on_construct<TransformComponent>().disconnect<&Scene::QueueSpatialEntity>(*this);
        m_Registry.on_construct<IDComponent>().disconnect<&Scene::QueueSpatialEntity>(*this);
        m_Registry.on_update<IDComponent>().disconnect<&Scene::QueueSpatialEntity>(*this);
        m_Registry.on_destroy<TransformComponent>().disconnect<&Scene::RemoveSpatialEntity>(*this);
        m_Registry.on_destroy<IDComponent>().disconnect<&Scene::RemoveSpatialEntity>(*this);
        m_Registry.on_construct<MeshInstance3D>().disconnect<&Scene::QueueSpatialEntity>(*this);
        m_Registry.on_update<MeshInstance3D>().disconnect<&Scene::QueueSpatialEntity>(*this);
        m_Registry.on_destroy<MeshInstance3D>().disconnect<&Scene::QueueSpatialEntity>(*this);
        m_Registry.on_construct<SkeletalMeshComponent>().disconnect<&Scene::QueueSpatialEntity>(*this);
        m_Registry.on_update<SkeletalMeshComponent>().disconnect<&Scene::QueueSpatialEntity>(*this);
        m_Registry.on_destroy<SkeletalMeshComponent>().disconnect<&Scene::QueueSpatialEntity>(*this);
        m_Extensions.clear();
        ScriptHotReloadManager::Get().UnregisterScene(this);
    }

    Entity Scene::InstantiatePrefab(const std::filesystem::path& filepath,
                                    PhysicsScene* physicsScene,
                                    const glm::vec3& spawnPosition,
                                    const SceneSerializerContext* context) {
        return PrefabSerializer::Deserialize(filepath, this, physicsScene, spawnPosition, context);
    }

    Entity Scene::InstantiatePrefab(const std::filesystem::path& filepath, const glm::vec3& spawnPosition) {
        return InstantiatePrefab(filepath, m_RuntimePhysicsScene, spawnPosition, m_SerializerContext);
    }

    void Scene::DestroyEntity(Entity entity) {
        DestroyEntity(entity, m_RuntimePhysicsScene);
    }

    void Scene::DestroyEntity(Entity entity, PhysicsScene* physicsScene) {
        if (!CanMutate() || !entity || entity.GetSceneData() != this || !m_Destroying.insert(entity).second) return;

        entt::entity entityID = (entt::entity)entity;
        PhysicsScene* pScene = physicsScene ? physicsScene : m_RuntimePhysicsScene;

        // 1. Recursive child destruction with physics scene
        if (entity.HasComponent<HierarchyComponent>()) {
            auto childrenCopy = entity.GetComponent<HierarchyComponent>().Children;
            for (auto childID : childrenCopy) {
                if (m_Registry.valid(childID) && m_Registry.all_of<HierarchyComponent>(childID) && m_Registry.get<HierarchyComponent>(childID).Parent == entityID) {
                    DestroyEntity(Entity{ childID, this }, pScene);
                }
            }
        }

        entt::entity parentBeforeDestroy = entt::null;
        if (entity.HasComponent<HierarchyComponent>()) {
            parentBeforeDestroy = entity.GetComponent<HierarchyComponent>().Parent;
        }
        const bool hadChildCollider = !m_Registry.all_of<RigidBody3D>(entityID) &&
            (m_Registry.all_of<CollisionShape3D>(entityID) || m_Registry.all_of<CompoundCollider3D>(entityID));

        // 2. Concrete subsystem teardown
        DestroyExtensions(entity);
        SceneNavigationBridge::TeardownEntity(*this, entityID);
        SceneJointBridge::TeardownEntityJoints(*this, entityID, pScene);
        SceneRagdollBridge::TeardownEntityRagdoll(*this, entityID);
        ScenePhysicsBridge::TeardownEntityPhysics(*this, entityID, pScene);
        SceneAudioBridge::TeardownEntityAudio(*this, entityID);
        SceneCharacterBridge::TeardownEntityCharacter(*this, entityID);
        SceneScriptBridge::TeardownEntityScript(*this, entityID);

        // 3. Delegate to generic SceneData data destruction
        DestroyEntityData(entity, false);
        if (pScene && hadChildCollider && parentBeforeDestroy != entt::null && m_Registry.valid(parentBeforeDestroy)) {
            const entt::entity owner = ScenePhysicsBridge::FindOwningRigidBodyEntity(*this, parentBeforeDestroy);
            if (owner != entt::null && !m_Destroying.contains(owner)) {
                ScenePhysicsBridge::RebuildBodyForEntity(*this, owner, pScene);
            }
        }
        m_Destroying.erase(entityID);
    }

    Entity Scene::DuplicateEntity(Entity entity) {
        return DuplicateEntity(entity, m_RuntimePhysicsScene);
    }

    Entity Scene::DuplicateEntity(Entity entity, PhysicsScene* physicsScene) {
        if (!CanMutate() || !entity || entity.GetSceneData() != this) return {};
        std::vector<Entity> sources;
        std::unordered_set<entt::entity> visited;
        std::function<bool(Entity)> collect = [&](Entity current) {
            if (!current || !visited.insert(current).second || !CanCopyExtensions(current)) return false;
            sources.push_back(current);
            if (current.HasComponent<HierarchyComponent>()) {
                const auto children = current.GetComponent<HierarchyComponent>().Children;
                for (auto child : children) {
                    if (!m_Registry.valid(child)) continue;
                    if (!collect(Entity{child, this})) return false;
                }
            }
            return true;
        };
        if (!collect(entity)) return {};
        ExtensionTransaction transaction(*this);
        std::vector<Entity> created;
        std::unordered_map<UUID, entt::entity> entities;
        std::unordered_map<std::uint64_t, std::uint64_t> remap;
        const auto rollback = [&] { for (auto clone : created) if (clone) DestroyEntity(clone, physicsScene ? physicsScene : m_RuntimePhysicsScene); };
        try {
            // Allocate the entire destination subtree before any codec runs.
            // Every clone receives the same complete authored UUID mapping.
            for (auto source : sources) {
                auto clone = CreateEntity(source.GetName() + " (Copy)");
                if (!clone) { rollback(); return {}; }
                created.push_back(clone); entities.emplace(source.GetUUID(), clone);
                remap.emplace(static_cast<std::uint64_t>(source.GetUUID()), static_cast<std::uint64_t>(clone.GetUUID()));
            }
            for (std::size_t i = 0; i < sources.size(); ++i) {
                const ComponentCopyContext context{m_Registry, created[i], m_Registry, sources[i], entities};
                ComponentCodecRegistry::Get().CopyAllComponents(context);
                created[i].GetComponent<TagComponent>().Tag = sources[i].GetName() + " (Copy)";
                if (!CopyExtensions(created[i], sources[i], remap)) { rollback(); return {}; }
            }
            for (std::size_t i = 0; i < sources.size(); ++i) {
                if (!sources[i].HasComponent<HierarchyComponent>()) continue;
                const auto hierarchy = sources[i].GetComponent<HierarchyComponent>();
                Entity parent;
                if (m_Registry.valid(hierarchy.Parent) && m_Registry.all_of<IDComponent>(hierarchy.Parent)) {
                    const auto mapped = entities.find(m_Registry.get<IDComponent>(hierarchy.Parent).ID);
                    parent = Entity{mapped == entities.end() ? hierarchy.Parent : mapped->second, this};
                }
                created[i].SetParent(parent, false);
                auto& cloneHierarchy = created[i].GetComponent<HierarchyComponent>();
                cloneHierarchy.InheritTransform = hierarchy.InheritTransform;
                cloneHierarchy.InheritScale = hierarchy.InheritScale;
            }
            PropagateEntityState(created.front().GetUUID());
            auto* physics = physicsScene ? physicsScene : m_RuntimePhysicsScene;
            if (physics) {
                for (auto clone : created) ScenePhysicsBridge::CreateBodyForEntity(*this, clone, physics);
                for (auto clone : created) SceneJointBridge::SyncEntityJoints(*this, clone, physics);
                for (auto clone : created) SceneRagdollBridge::SyncEntityRagdoll(*this, clone, physics);
            }
            if (!transaction.Commit()) { rollback(); StopAfterExtensionFailure(); return {}; }
            ++m_SceneGeneration; ++m_TransformRevision; ++m_EffectiveTransformRevision;
            return created.front();
        } catch (...) { rollback(); return {}; }
    }

    void Scene::Clear() {
        if (!CanMutate()) return;
        WorldStream::Detach(*this);
        ClearExtensions();
        m_RuntimeActive = false;
        if (m_RuntimePhysicsScene) {
            SceneJointBridge::TeardownAllJoints(*this, m_RuntimePhysicsScene, false);
            SceneRagdollBridge::TeardownAllRagdolls(*this, false);
            for (auto entity : m_Registry.view<RigidBody3D>()) ScenePhysicsBridge::TeardownEntityPhysics(*this, entity, m_RuntimePhysicsScene);
        }
        SceneScriptBridge::OnRuntimeStop(*this);
        SceneAudioBridge::OnRuntimeStop(*this);
        SceneCharacterBridge::OnRuntimeStop(*this);
        SceneNavigationBridge::OnRuntimeStop(*this);
        if (m_VFXSystem) m_VFXSystem->Clear();
        if (m_WindField) m_WindField->Reset();
        m_RuntimePhysicsScene = nullptr;
        m_RuntimeControl = {};
        m_EventBus.Clear();
        ResetFixedTickSession();
        m_PresentationPoseCache.reset();
        m_PresentationCameraHint = {};
        m_CameraDirector.Reset();

        ClearData();
        m_SpatialGrid->Clear();
        m_PendingSpatialEntities.clear();
        m_TickMovedEntities.clear();
        m_DormantEntities.clear();
        m_PendingPhysicsAttachRetry.clear();
        m_PendingPhysicsEntities.clear();
        m_PendingPhysicsRebuildEntities.clear();
        m_PendingJointEntities.clear();
        if (m_TransformHistory) m_TransformHistory->Clear();
        if (m_Significance) m_Significance->ResetSession();
    }

    Navigation::NavigationWorld* Scene::GetNavigationWorld() {
        return m_NavigationWorld.get();
    }

    const Navigation::NavigationWorld* Scene::GetNavigationWorld() const {
        return m_NavigationWorld.get();
    }

    WindField& Scene::GetWindField() {
        return *m_WindField;
    }

    const WindField& Scene::GetWindField() const {
        return *m_WindField;
    }

    double Scene::GetDeterministicSimTimeSeconds() const noexcept {
        return m_ActiveFixedTick
            ? (m_CommittedSimTime + static_cast<double>(m_LastFixedDt))
            : m_CommittedSimTime;
    }

    double Scene::GetInterpolatedWindSimTimeSeconds() const noexcept {
        return m_CommittedSimTime +
               static_cast<double>(m_PresentationAlpha) * static_cast<double>(m_LastFixedDt);
    }

    void Scene::CancelActiveNavMeshBake() {
        m_NavBakeOwner.Invalidate();
        if (m_NavBakeJob.IsValid()) {
            m_NavBakeJob.Cancel();
            if (JobSystem::IsInitialized() && JobSystem::IsValidSchedulerContext()) {
                m_NavBakeJob.Wait();
            }
            m_NavBakeJob.Detach();
        }
        m_NavBakeRunning = false;
    }

    std::shared_ptr<Navigation::NavBakeProgress> Scene::GetActiveNavBakeProgress() const {
        return m_ActiveNavBakeProgress;
    }

    bool Scene::IsNavMeshBakeInProgress() const {
        return m_NavBakeRunning && m_ActiveNavBakeProgress &&
               !m_ActiveNavBakeProgress->Finished.load(std::memory_order_acquire);
    }

    void Scene::QueueSpatialEntity(entt::registry&, entt::entity entity) {
        if (!m_PendingSpatialEntities.contains(entity)) m_PendingSpatialEntities.push(entity);
    }

    void Scene::RemoveSpatialEntity(entt::registry&, entt::entity entity) {
        m_PendingSpatialEntities.remove(entity);
        m_TickMovedEntities.remove(entity);
        m_DormantEntities.remove(entity);
        m_PendingPhysicsAttachRetry.remove(entity);
        if (m_TransformHistory) m_TransformHistory->Remove(entity);
        if (m_Significance) m_Significance->ForgetEntity(entity);
        m_SpatialGrid->Remove(entity);
    }

    bool Scene::TryGetEntityLocalBounds(entt::entity entity, glm::vec3& localMin, glm::vec3& localMax) const {
        if (!m_Registry.valid(entity)) return false;
        bool hasLocalBounds = false;

        if (m_LocalBoundsProvider && m_LocalBoundsProvider(*this, entity, localMin, localMax)) {
            hasLocalBounds = true;
        } else if (const auto* mc = m_Registry.try_get<MeshInstance3D>(entity)) {
            if (mc->RHIMeshAsset && mc->RHIMeshAsset->IsValid()) {
                localMin = mc->RHIMeshAsset->GetBoundingMin();
                localMax = mc->RHIMeshAsset->GetBoundingMax();
                hasLocalBounds = true;
            } else if (mc->Source) {
                if (!mc->Source->Vertices.empty()) {
                    glm::vec3 mn(std::numeric_limits<float>::max());
                    glm::vec3 mx(-std::numeric_limits<float>::max());
                    for (const glm::vec3& v : mc->Source->Vertices) {
                        mn = glm::min(mn, v);
                        mx = glm::max(mx, v);
                    }
                    localMin = mn;
                    localMax = mx;
                    hasLocalBounds = true;
                } else if (glm::all(glm::greaterThan(mc->Source->HalfExtent, glm::vec3(0.0f)))) {
                    localMin = -mc->Source->HalfExtent;
                    localMax = mc->Source->HalfExtent;
                    hasLocalBounds = true;
                }
            } else if (const auto builtin = ParseBuiltinMesh(mc->AssetPath); builtin.has_value()) {
                switch (*builtin) {
                    case BuiltinMeshId::Cube:
                        localMin = glm::vec3(-0.5f, -0.5f, -0.5f);
                        localMax = glm::vec3( 0.5f,  0.5f,  0.5f);
                        hasLocalBounds = true;
                        break;
                    case BuiltinMeshId::Sphere:
                    case BuiltinMeshId::Cylinder:
                    case BuiltinMeshId::Cone:
                        localMin = glm::vec3(-1.0f, -1.0f, -1.0f);
                        localMax = glm::vec3( 1.0f,  1.0f,  1.0f);
                        hasLocalBounds = true;
                        break;
                    case BuiltinMeshId::Plane:
                        localMin = glm::vec3(-0.5f, -0.001f, -0.5f);
                        localMax = glm::vec3( 0.5f,  0.001f,  0.5f);
                        hasLocalBounds = true;
                        break;
                    default:
                        break;
                }
            }
        } else if (const auto* sk = m_Registry.try_get<SkeletalMeshComponent>(entity); sk && sk->Mesh) {
            const glm::vec3 skMin = sk->Mesh->GetBoundsMin();
            const glm::vec3 skMax = sk->Mesh->GetBoundsMax();
            if (glm::all(glm::lessThanEqual(skMin, skMax))) {
                localMin = skMin;
                localMax = skMax;
                hasLocalBounds = true;
            }
        }

        auto isFiniteVec = [](const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        };
        return hasLocalBounds && isFiniteVec(localMin) && isFiniteVec(localMax) &&
               glm::all(glm::lessThanEqual(localMin, localMax));
    }

    SpatialBounds Scene::ComputeEntityWorldBounds(entt::entity entity) const {
        if (!m_Registry.valid(entity) || !m_Registry.all_of<TransformComponent>(entity)) {
            return {};
        }
        const auto& transform = m_Registry.get<TransformComponent>(entity);
        const glm::mat4& worldMat = transform.WorldMatrix;
        const glm::vec3 position = glm::vec3(worldMat[3]);

        glm::vec3 localMin(0.0f);
        glm::vec3 localMax(0.0f);
        auto isFiniteVec = [](const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        };
        if (!TryGetEntityLocalBounds(entity, localMin, localMax)) return { position, position };

        const glm::vec3 localCenter = 0.5f * (localMin + localMax);
        const glm::vec3 localExtent = 0.5f * (localMax - localMin);
        const glm::vec3 worldCenter = glm::vec3(worldMat * glm::vec4(localCenter, 1.0f));
        const glm::vec3 worldExtent =
            glm::abs(glm::vec3(worldMat[0])) * localExtent.x +
            glm::abs(glm::vec3(worldMat[1])) * localExtent.y +
            glm::abs(glm::vec3(worldMat[2])) * localExtent.z;
        const SpatialBounds bounds{ worldCenter - worldExtent, worldCenter + worldExtent };
        if (!isFiniteVec(bounds.Min) || !isFiniteVec(bounds.Max)) {
            return { position, position };
        }
        return bounds;
    }

    void Scene::RefreshSpatialGrid() {
        const auto publish = [&](entt::entity entity) {
            if (!m_Registry.valid(entity) || !m_Registry.all_of<TransformComponent, IDComponent>(entity)) return;
            const auto& [transform, identity] = m_Registry.get<TransformComponent, IDComponent>(entity);
            const auto position = glm::vec3(transform.WorldMatrix[3]);
            m_SpatialGrid->Upsert({entity, identity.ID, position, ComputeEntityWorldBounds(entity)});
            if (m_Significance) m_Significance->MarkEntityChanged(entity);
            if (m_ActiveFixedTick && !m_TickMovedEntities.contains(entity)) m_TickMovedEntities.push(entity);
        };
        for (auto entity : m_PendingSpatialEntities) publish(entity);
        m_PendingSpatialEntities.clear();
        ConsumeWorldTransformChanges(publish);
    }

    bool Scene::SetSimulationScaleSettings(const SimulationScaleSettings& settings) {
        return m_Significance && m_Significance->SetSettings(settings);
    }

    void Scene::ApplySimulationDecision(entt::entity entity, const SimulationDecision& decision, uint64_t tick) {
        if (!m_Registry.valid(entity)) {
            m_DormantEntities.remove(entity);
            return;
        }
        const bool wasDormant = m_DormantEntities.contains(entity);
        const bool dormant = (decision.Tier == SimulationTier::Dormant) &&
            m_Registry.all_of<SimulationPolicyComponent>(entity) &&
            m_Registry.get<SimulationPolicyComponent>(entity).AllowDormancy;
        if (dormant) {
            if (!wasDormant) m_DormantEntities.push(entity);
        } else {
            m_DormantEntities.remove(entity);
        }
        if (dormant != wasDormant) {
            SceneScriptBridge::OnEntityDormancyChanged(*this, entity, dormant);
            SceneNavigationBridge::OnEntityDormancyChanged(*this, entity, dormant);
            SceneCharacterBridge::OnEntityDormancyChanged(*this, entity, dormant);
            if (m_TransformHistory) {
                m_TransformHistory->NotifyEntityDiscontinuity(entity);
            }
            if (auto* ac = m_Registry.try_get<AnimatorComponent>(entity)) {
                ++ac->ContinuityEpoch;
                if (!dormant) {
                    // Waking from dormancy: snap presentation history on the wake tick.
                    ac->HasPresentationHistory = false;
                    ac->LastPoseEvalTick = 0;
                }
            }
            if (m_RuntimePhysicsScene && m_Registry.all_of<RagdollComponent>(entity)) {
                SceneRagdollBridge::SyncEntityState(*this, entity, m_RuntimePhysicsScene);
            }
        }
        if (m_RuntimePhysicsScene &&
            m_Registry.all_of<SimulationPolicyComponent, RigidBody3D>(entity) &&
            m_Registry.get<SimulationPolicyComponent>(entity).AllowPhysicsDetachment) {
            const auto& rb = m_Registry.get<RigidBody3D>(entity);
            const bool shouldAttach = !dormant && IsEntityActive(m_Registry, entity, m_RuntimeActive);
            const bool needsSync = (dormant != wasDormant) ||
                (!rb.RuntimeBodyID.IsInvalid() && m_RuntimePhysicsScene->IsBodyAlive(rb.RuntimeBodyID) &&
                 m_RuntimePhysicsScene->IsBodyInSimulation(rb.RuntimeBodyID) != shouldAttach);
            if (needsSync) {
                ScenePhysicsBridge::SyncEntityState(*this, entity, m_RuntimePhysicsScene);
                if (shouldAttach && !rb.RuntimeBodyID.IsInvalid() &&
                    m_RuntimePhysicsScene->IsBodyAlive(rb.RuntimeBodyID) &&
                    !m_RuntimePhysicsScene->IsBodyInSimulation(rb.RuntimeBodyID)) {
                    if (!m_PendingPhysicsAttachRetry.contains(entity)) m_PendingPhysicsAttachRetry.push(entity);
                } else {
                    m_PendingPhysicsAttachRetry.remove(entity);
                }
            } else {
                m_PendingPhysicsAttachRetry.remove(entity);
            }
        } else {
            m_PendingPhysicsAttachRetry.remove(entity);
        }
        if (m_Scheduler && m_Registry.all_of<IDComponent>(entity)) {
            m_Scheduler->OnEntityDecisionChanged(m_Registry.get<IDComponent>(entity).ID, decision, tick);
        }
    }

    SimulationDecision Scene::GetSimulationDecision(entt::entity entity) const {
        return m_Significance ? m_Significance->GetCommittedDecision(entity) : SimulationDecision{};
    }

    SimulationSignificanceStats Scene::GetSimulationSignificanceStats() const {
        return m_Significance ? m_Significance->GetStats() : SimulationSignificanceStats{};
    }

    void Scene::RequestSimulationWake(entt::entity entity) {
        if (!m_Registry.valid(entity) || !m_Significance) return;
        m_Significance->RequestWake(entity);
    }

    bool Scene::IsSimulationDormant(entt::entity entity) const {
        return m_DormantEntities.contains(entity);
    }

    bool Scene::QueuePhysicsLinearImpulse(entt::entity entity, const glm::vec3& impulse, bool wakeDormant) {
        if (!m_RuntimePhysicsScene || !m_Registry.valid(entity) || !m_Registry.all_of<RigidBody3D>(entity))
            return false;
        if (!std::isfinite(impulse.x) || !std::isfinite(impulse.y) || !std::isfinite(impulse.z))
            return false;
        const auto& rb = m_Registry.get<RigidBody3D>(entity);
        if (rb.RuntimeBodyID.IsInvalid() || !m_RuntimePhysicsScene->IsBodyAlive(rb.RuntimeBodyID))
            return false;
        if (wakeDormant && IsSimulationDormant(entity)) {
            RequestSimulationWake(entity);
        }
        m_RuntimePhysicsScene->QueueLinearImpulse(rb.RuntimeBodyID, impulse);
        return true;
    }

    PhysicsSyncStats Scene::GetPhysicsSyncStats() const {
        return ScenePhysicsBridge::GetLastSyncStats(*this);
    }

    void Scene::NotifyTransformDiscontinuity(entt::entity entity) {
        if (m_TransformHistory) m_TransformHistory->NotifyEntityDiscontinuity(entity);
        if (m_Registry.valid(entity)) {
            if (auto* animator = m_Registry.try_get<AnimatorComponent>(entity)) {
                animator->NotifyTeleportDiscontinuity();
            }
        }
    }

    bool Scene::SamplePresentationWorldTransform(entt::entity entity,
                                                 float alpha,
                                                 glm::mat4& outWorld,
                                                 glm::mat4* outPrevWorld,
                                                 bool* outHasPair) const {
        if (!m_TransformHistory || !m_Registry.valid(entity)) {
            if (outHasPair) *outHasPair = false;
            return false;
        }
        return m_TransformHistory->SampleWorldTransform(
            entity, m_LastCommittedTickId, m_DiscontinuityEpoch, alpha, outWorld, outPrevWorld, outHasPair);
    }

    size_t Scene::GetTransformHistoryCount() const {
        return m_TransformHistory ? m_TransformHistory->GetTrackedEntityCount() : 0;
    }

    Entity Scene::FindEntityByBodyID(PhysicsBodyHandle handle) {
        return ScenePhysicsBridge::FindEntityByBodyID(*this, handle);
    }

    Entity Scene::FindEntityByBodyID(BodyID bodyID) {
        return ScenePhysicsBridge::FindEntityByBodyID(*this, bodyID);
    }

    void Scene::RestorePhysicsBodies(PhysicsScene* physicsScene) {
        ScenePhysicsBridge::RestoreBodies(*this, physicsScene ? physicsScene : m_RuntimePhysicsScene);
    }

    void Scene::SynchronizePhysicsTransforms(PhysicsScene* physicsScene) {
        ScenePhysicsBridge::SynchronizeTransforms(*this, physicsScene ? physicsScene : m_RuntimePhysicsScene);
    }

    std::shared_ptr<Scene> Scene::Copy(std::shared_ptr<Scene> other) {
        if (!other || !other->CanMutate()) return nullptr;
        for (auto entity : other->m_Registry.view<IDComponent>()) if (!other->CanCopyExtensions(Entity{entity, other.get()})) return nullptr;

        std::shared_ptr<Scene> newScene = std::make_shared<Scene>();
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

        newScene->m_UIDataContext.CopyValuesOnly(other->m_UIDataContext);
        newScene->m_IsPreviewScene = other->m_IsPreviewScene;
        newScene->PropagateEntityState();
        newScene->UpdateWorldTransforms();
        newScene->RefreshSpatialGrid();
        return newScene;
    }

    bool Scene::GetPrimaryDirectionalLight(DirectionalLightComponent& outLight) const {
        auto view = m_Registry.view<DirectionalLightComponent>();
        for (auto entity : view) {
            if (!IsEntityVisible(m_Registry, entity, m_RuntimeActive)) continue;
            outLight = view.get<DirectionalLightComponent>(entity);
            return true;
        }
        return false;
    }

    bool Scene::GetPrimarySkybox(SkyboxComponent& outSkybox) const {
        auto view = m_Registry.view<SkyboxComponent>();
        for (auto entity : view) {
            if (!IsEntityVisible(m_Registry, entity, m_RuntimeActive)) continue;
            outSkybox = view.get<SkyboxComponent>(entity);
            return true;
        }
        return false;
    }

    Entity Scene::GetPrimaryCameraEntity() {
        auto view = m_Registry.view<CameraComponent>();
        entt::entity bestEntity = entt::null;
        int bestPriority = std::numeric_limits<int>::min();
        bool bestPrimary = false;
        uint64_t bestUUID = std::numeric_limits<uint64_t>::max();
        for (auto entityID : view) {
            if (!IsEntityActive(m_Registry, entityID, m_RuntimeActive)) continue;
            const auto& cam = view.get<CameraComponent>(entityID);
            if (!cam.TargetTextureId.empty()) continue;
            const uint64_t uuid = m_Registry.all_of<IDComponent>(entityID)
                ? static_cast<uint64_t>(m_Registry.get<IDComponent>(entityID).ID)
                : static_cast<uint64_t>(static_cast<uint32_t>(entityID));
            bool better = false;
            if (bestEntity == entt::null) {
                better = true;
            } else if (cam.Priority != bestPriority) {
                better = (cam.Priority > bestPriority);
            } else if (cam.Primary != bestPrimary) {
                better = cam.Primary;
            } else {
                better = (uuid < bestUUID);
            }
            if (better) {
                bestEntity = entityID;
                bestPrimary = cam.Primary;
                bestPriority = cam.Priority;
                bestUUID = uuid;
            }
        }
        return bestEntity != entt::null ? Entity{ bestEntity, this } : Entity{};
    }

    void Scene::OnRuntimeStart(PhysicsScene* physicsScene) {
        if (!CanMutate()) return;
        std::vector<std::string> extensionErrors;
        if (!ExtensionsReady(extensionErrors)) { m_SimulationFaulted = true; return; }
        m_SimulationFaulted = false;
        ++m_SessionGeneration;
        ResetFixedTickSession();
        InvalidateFixedTickContinuity();
        m_DormantEntities.clear();
        m_PendingPhysicsAttachRetry.clear();
        m_PendingPhysicsEntities.clear();
        m_PendingPhysicsRebuildEntities.clear();
        m_PendingJointEntities.clear();
        m_PresentationPoseCache.reset();
        m_PresentationCameraHint = {};
        if (m_Significance) m_Significance->ResetSession();
        PropagateEntityState();
        UpdateWorldTransforms();
        CameraRigSystem::ResetState(*this);
        m_CameraDirector.Reset();
        m_RuntimeActive = true;
        m_RuntimePhysicsScene = physicsScene;
        if (physicsScene) {
            std::vector<entt::entity> rigidBodyEntities;
            auto rbView = m_Registry.view<RigidBody3D>();
            rigidBodyEntities.reserve(rbView.size());
            for (auto entity : rbView) {
                rigidBodyEntities.push_back(entity);
            }
            std::sort(rigidBodyEntities.begin(), rigidBodyEntities.end(), [&](entt::entity a, entt::entity b) {
                const u64 ua = m_Registry.all_of<IDComponent>(a) ? static_cast<u64>(m_Registry.get<IDComponent>(a).ID) : 0ull;
                const u64 ub = m_Registry.all_of<IDComponent>(b) ? static_cast<u64>(m_Registry.get<IDComponent>(b).ID) : 0ull;
                if (ua != ub) return ua < ub;
                return entt::to_entity(a) < entt::to_entity(b);
            });
            for (auto entity : rigidBodyEntities) {
                ScenePhysicsBridge::CreateBodyForEntity(*this, entity, physicsScene);
                ScenePhysicsBridge::SyncEntityState(*this, entity, physicsScene);
            }
            SceneJointBridge::InitializeSceneJoints(*this, physicsScene, true);
            SceneRagdollBridge::InitializeSceneRagdolls(*this, physicsScene, true);
            physicsScene->OptimizeBroadPhase();
        }
        // Auto-possess valid pawns configured on PlayerControllerComponent
        for (auto entityID : m_Registry.view<PlayerControllerComponent>()) {
            auto& pcc = m_Registry.get<PlayerControllerComponent>(entityID);
            if (pcc.AutoPossessOnStart && static_cast<u64>(pcc.PossessedPawnUUID) != 0) {
                Entity pawn = GetEntityByUUID(pcc.PossessedPawnUUID);
                if (pawn) {
                    PossessPawn(Entity{ entityID, this }, pawn);
                }
            }
        }
        SceneScriptBridge::OnRuntimeStart(*this);
        SceneCharacterBridge::OnRuntimeStart(*this, physicsScene);
        SceneAudioBridge::OnRuntimeStart(*this);
        SceneNavigationBridge::OnRuntimeStart(*this);
        if (m_WindField) m_WindField->SyncFromScene(*this);
        if (!StartExtensions()) {
            OnRuntimeStop(physicsScene); m_SimulationFaulted = true;
            KITE_ERROR("Scene runtime stopped: native extension initialization failed"); return;
        }
        if (physicsScene) {
            physicsScene->FlushBroadPhaseIfDirty();
        }
        OnCommandsApplied();
        UpdateWorldTransforms();
        RefreshSpatialGrid();
    }

    void Scene::ExecuteFrameScriptPhase(Timestep dt) {
        if (!CanMutate() || m_SimulationFaulted) return;
        KITE_PROFILE_SCOPE_CAT("Scene::FrameScripts", "Simulation");
        const PhaseTimer timer(GetPhaseTiming(SimulationPhase::FrameScripts));
        RecordPhase(SimulationPhase::FrameScripts);
        SceneScriptBridge::OnUpdate(*this, dt);
        m_EventBus.Drain(4);
        RunExtensionPhase(ExtensionPhase::Frame, dt.GetSeconds());
    }

    void Scene::ExecuteFixedControlsPhase(Timestep fixedDt, PhysicsScene* physicsScene) {
        if (!CanMutate() || m_SimulationFaulted) return;
        KITE_PROFILE_SCOPE_CAT("Scene::FixedControls", "Simulation");
        const PhaseTimer timer(GetPhaseTiming(SimulationPhase::FixedControls));
        m_ExtensionFixedDelta = fixedDt.GetSeconds();
        RecordPhase(SimulationPhase::FixedControls);
        auto* ps = physicsScene ? physicsScene : m_RuntimePhysicsScene;
        GetCommandBuffer().Execute(*this);
        if (auto* world = WorldStream::Get(*this)) world->FixedTick();
        UpdateWorldTransformsParallel(64);
        RefreshSpatialGrid();
        if (m_Significance && m_ActiveFixedTick) {
            const uint64_t tickIndex = m_ActiveFixedTick->TickIndex;
            m_Significance->BeginTick(*m_SpatialGrid, tickIndex, m_RuntimeActive);
            m_Significance->CommitTick([this, tickIndex](entt::entity entity, const SimulationDecision& decision) {
                ApplySimulationDecision(entity, decision, tickIndex);
            });
        }
        if (ps && !m_PendingPhysicsAttachRetry.empty()) {
            std::vector<entt::entity> retries(m_PendingPhysicsAttachRetry.begin(), m_PendingPhysicsAttachRetry.end());
            for (const entt::entity entity : retries) {
                if (!m_Registry.valid(entity) || m_DormantEntities.contains(entity) ||
                    !IsEntityActive(m_Registry, entity, m_RuntimeActive) ||
                    !m_Registry.all_of<RigidBody3D>(entity)) {
                    m_PendingPhysicsAttachRetry.remove(entity);
                    continue;
                }
                const auto& rb = m_Registry.get<RigidBody3D>(entity);
                if (rb.RuntimeBodyID.IsInvalid() || !ps->IsBodyAlive(rb.RuntimeBodyID)) {
                    m_PendingPhysicsAttachRetry.remove(entity);
                    continue;
                }
                if (!ps->IsBodyInSimulation(rb.RuntimeBodyID)) {
                    ScenePhysicsBridge::SyncEntityState(*this, entity, ps);
                }
                if (ps->IsBodyInSimulation(rb.RuntimeBodyID)) {
                    m_PendingPhysicsAttachRetry.remove(entity);
                }
            }
        }
        if (m_Scheduler && m_ActiveFixedTick) m_Scheduler->Dispatch(m_ActiveFixedTick->TickIndex);
        UpdatePlayerControllers();
        SceneScriptBridge::OnFixedUpdate(*this, fixedDt);
        if (m_WindField) m_WindField->SyncFromScene(*this);
        SceneNavigationBridge::SyncDynamicObstacles(*this, fixedDt.GetSeconds());
        SceneNavigationBridge::UpdateCrowdAndAgents(*this, fixedDt.GetSeconds());
        ScenePhysicsBridge::SyncKinematicBodies(*this, ps, fixedDt.GetSeconds());
        SceneCharacterBridge::OnFixedUpdate(*this, fixedDt, ps);
        SceneAnimationSystem::PreparePrePhysicsTargetPoses(*this, fixedDt);
        if (ps) SceneRagdollBridge::DrivePrePhysicsPoses(*this, ps, fixedDt.GetSeconds());
        RunExtensionPhase(ExtensionPhase::FixedControls, fixedDt.GetSeconds());
        ScenePhysicsBridge::ApplyWindForces(*this, ps);
        ScenePhysicsBridge::SyncKinematicBodies(*this, ps, fixedDt.GetSeconds());
        if (ps) SceneJointBridge::SyncJointsBeforeStep(*this, ps);
    }

    void Scene::ExecutePhysicsPhase(Timestep fixedDt, PhysicsScene* physicsScene) {
        if (!CanMutate() || m_SimulationFaulted) return;
        KITE_PROFILE_SCOPE_CAT("Scene::Physics", "Physics");
        const PhaseTimer timer(GetPhaseTiming(SimulationPhase::Physics));
        RecordPhase(SimulationPhase::Physics);
        auto* ps = physicsScene ? physicsScene : m_RuntimePhysicsScene;
        if (ps) {
            ps->Step(fixedDt.GetSeconds());
        }
    }

    void Scene::ExecutePostStepSyncPhase(PhysicsScene* physicsScene) {
        if (!CanMutate() || m_SimulationFaulted) return;
        KITE_PROFILE_SCOPE_CAT("Scene::PostStepSync", "Simulation");
        const PhaseTimer timer(GetPhaseTiming(SimulationPhase::PostStepSync));
        RecordPhase(SimulationPhase::PostStepSync);
        auto* ps = physicsScene ? physicsScene : m_RuntimePhysicsScene;
        if (ps) ScenePhysicsBridge::SynchronizeTransforms(*this, ps);
        else UpdateWorldTransformsParallel(64);
        if (ps) SceneRagdollBridge::WriteBackRagdollPoses(*this, ps);
        SceneCharacterBridge::OnPostStepSync(*this, ps);
        SceneNavigationBridge::SyncAgentsFromPhysics(*this);
        ScenePhysicsBridge::DispatchContactEvents(*this, ps);
        if (ps) SceneJointBridge::EvaluateBreakageAndSync(*this, ps, m_ExtensionFixedDelta);
        m_EventBus.Drain(4);
        RunExtensionPhase(ExtensionPhase::PostPhysics, m_ExtensionFixedDelta);
        GetCommandBuffer().Execute(*this);
    }

    void Scene::ExecuteAnimationVFXPhase(Timestep fixedDt, PhysicsScene* physicsScene) {
        if (!CanMutate() || m_SimulationFaulted) return;
        KITE_PROFILE_SCOPE_CAT("Scene::AnimationVFX", "Simulation");
        const PhaseTimer timer(GetPhaseTiming(SimulationPhase::AnimationVFX));
        RecordPhase(SimulationPhase::AnimationVFX);
        auto* ps = physicsScene ? physicsScene : m_RuntimePhysicsScene;
        SceneCharacterBridge::UpdateAnimationAndVFX(*this, fixedDt, ps);
        m_EventBus.Drain(4);
        RunExtensionPhase(ExtensionPhase::Animation, fixedDt.GetSeconds());
        UpdateWorldTransformsParallel(64);
    }

    void Scene::ExecuteLatePresentationPhase(Timestep dt, PhysicsScene* physicsScene) {
        if (!CanMutate() || m_SimulationFaulted) return;
        KITE_PROFILE_SCOPE_CAT("Scene::LatePresentation", "Simulation");
        const PhaseTimer timer(GetPhaseTiming(SimulationPhase::LatePresentation));
        RecordPhase(SimulationPhase::LatePresentation);
        auto* ps = physicsScene ? physicsScene : m_RuntimePhysicsScene;
        SceneScriptBridge::OnLateUpdate(*this, dt);
        m_EventBus.Drain(4);
        if (!RunExtensionPhase(ExtensionPhase::Late, dt.GetSeconds())) return;
        UpdateWorldTransformsParallel(64);
        CameraRigSystem::Update(*this, dt.GetSeconds(), ps);
        UpdateWorldTransformsParallel(64);
        m_CameraDirector.Evaluate(*this, dt.GetSeconds());
        SceneAudioBridge::OnUpdate(*this, dt, ps);
    }

    void Scene::ExecuteFixedTick(Timestep fixedDt, PhysicsScene* physicsScene) {
        ExecuteFixedTickInternal(fixedDt, physicsScene, true);
    }

    void Scene::ExecuteFixedTickInternal(Timestep fixedDt, PhysicsScene* physicsScene, bool stepPhysics) {
        const float dt = fixedDt.GetSeconds();
        if (!CanMutate() || m_SimulationFaulted || m_ActiveFixedTick || !std::isfinite(dt) || dt <= 0.0f) return;
        if (m_PreviousFixedDt != 0.0f && m_PreviousFixedDt != dt) InvalidateFixedTickContinuity();
        m_PreviousFixedDt = dt;
        m_LastFixedDt = dt;
        m_ActiveFixedTick = FixedTickContext{++m_SimulationTickCounter, fixedDt,
            m_SessionGeneration, m_DiscontinuityEpoch};
        struct CloseTick {
            std::optional<FixedTickContext>& Active;
            ~CloseTick() { Active.reset(); }
        } close{m_ActiveFixedTick};

        ExecuteFixedControlsPhase(fixedDt, physicsScene);
        if (stepPhysics) ExecutePhysicsPhase(fixedDt, physicsScene);
        ExecutePostStepSyncPhase(physicsScene);
        ExecuteAnimationVFXPhase(fixedDt, physicsScene);
        if (m_ActiveFixedTick && !m_SimulationFaulted) {
            RefreshSpatialGrid();
            if (m_TransformHistory && !m_TickMovedEntities.empty()) {
                for (const entt::entity entity : m_TickMovedEntities) {
                    if (!m_Registry.valid(entity) || !m_Registry.all_of<TransformComponent>(entity)) continue;
                    const entt::entity parent = m_Registry.all_of<HierarchyComponent>(entity)
                        ? m_Registry.get<HierarchyComponent>(entity).Parent
                        : entt::null;
                    m_TransformHistory->RecordCommittedTransform(
                        entity,
                        m_Registry.get<TransformComponent>(entity).WorldMatrix,
                        parent,
                        m_ActiveFixedTick->TickIndex,
                        m_DiscontinuityEpoch);
                }
                m_TickMovedEntities.clear();
            }
            m_LastCommittedTickId = m_ActiveFixedTick->TickIndex;
            ++m_CommittedTickCount;
            m_CommittedSimTime += static_cast<double>(dt);
        }
    }

    void Scene::ResetFixedTickSession() {
        m_ActiveFixedTick.reset();
        m_LastCommittedTickId = 0;
        m_CommittedTickCount = 0;
        m_SimulationTickCounter = 0;
        m_PreviousFixedDt = 0.0f;
        m_CommittedSimTime = 0.0;
        m_ObservedClock = nullptr;
        m_ObservedClockEpoch = 0;
        m_TickMovedEntities.clear();
        m_PresentationPoseCache.reset();
        if (m_TransformHistory) m_TransformHistory->Clear();
        if (m_Scheduler) m_Scheduler->Reset();
    }

    void Scene::InvalidateFixedTickContinuity() {
        ++m_DiscontinuityEpoch;
        m_PreviousFixedDt = 0.0f;
        m_PresentationAlpha = 1.0f;
        m_PresentationPoseCache.reset();
        for (auto [entity, controller] : m_Registry.view<CharacterControllerComponent>().each()) {
            controller.PurgePendingRootMotion();
        }
        for (auto [entity, animator] : m_Registry.view<AnimatorComponent>().each()) {
            animator.NotifyContinuityCut();
        }
    }

    void Scene::ObserveSimulationClock(const SimulationClock& clock) {
        const auto epoch = clock.GetDiscontinuityEpoch();
        if (m_ObservedClock && (m_ObservedClock != &clock || m_ObservedClockEpoch != epoch)) {
            InvalidateFixedTickContinuity();
        }
        m_ObservedClock = &clock;
        m_ObservedClockEpoch = epoch;
    }
    bool Scene::RunExtensionPhase(ExtensionPhase phase, float dt) {
        if (UpdateExtensions(phase, dt)) return true;
        std::vector<std::string> errors; ExtensionsReady(errors);
        for (const auto& error : errors) KITE_ERROR("Scene runtime stopped: {0}", error);
        OnRuntimeStop(m_RuntimePhysicsScene); m_SimulationFaulted = true; return false;
    }

    static void PublishSimulationProfilerTelemetry(const Scene& scene, const PhysicsScene* ps) {
        {
            const auto& reg = scene.GetRegistry();
            uint64_t ecsBytes = 0ull;
            for (auto&& [id, pool] : reg.storage()) {
                (void)id;
                ecsBytes += static_cast<uint64_t>(pool.size()) * 64ull;
            }
            ecsBytes += static_cast<uint64_t>(scene.GetTransformHistoryCount()) * sizeof(glm::mat4) * 2ull;
            MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::SceneECS, ecsBytes);
        }
#if KITE_ENABLE_PROFILER
        if (!ProfilerSession::IsEnabledFast()) {
            return;
        }
        auto& prof = ProfilerSession::Get();
        const uint64_t frameIdx = prof.GetCurrentFrameIndex();
        const auto& timings = scene.GetPhaseTimings();
        std::array<ProfilerSimulationPhaseCumulative, std::tuple_size_v<SimulationPhaseTimings>> cumulative{};
        for (size_t i = 0; i < timings.size(); ++i) {
            cumulative[i].Name = SimulationPhaseToString(static_cast<SimulationPhase>(i));
            cumulative[i].Invocations = timings[i].Invocations;
            cumulative[i].TotalNanoseconds = timings[i].TotalNanoseconds;
        }
        prof.IngestSimulationPhases(frameIdx, cumulative.data(), cumulative.size());

        if (ps) {
            const auto& pt = ps->GetLastStepTelemetry();
            const auto& settings = ps->GetSettings();
            const auto tempStats = ps->GetTempAllocatorStats();
            ProfilerPhysicsTelemetrySnapshot snap{};
            snap.LastUpdateErrorFlags = pt.LastUpdateErrorFlags;
            snap.TotalSteps = pt.TotalSteps;
            snap.ManifoldCacheFullCount = pt.ManifoldCacheFullCount;
            snap.BodyPairCacheFullCount = pt.BodyPairCacheFullCount;
            snap.ContactConstraintsFullCount = pt.ContactConstraintsFullCount;
            snap.CookedShapeRestores = pt.CookedShapeRestores;
            snap.LastStepTimeMs = pt.LastStepTimeMs;
            snap.LastActiveBodies = pt.LastActiveBodies;
            snap.LastTotalBodies = pt.LastTotalBodies;
            snap.BodyCapacity = settings.MaxBodies;
            snap.MaxBodyPairs = settings.MaxBodyPairs;
            snap.MaxContactConstraints = settings.MaxContactConstraints;
            snap.ActiveBroadPhaseQueries = ps->GetActiveBroadPhaseQueryCount();
            snap.TempAllocatorCurrentBytes = tempStats.CurrentBytes;
            snap.TempAllocatorPeakBytes = tempStats.PeakBytes;
            snap.TempAllocatorMallocFallbackCount = tempStats.MallocFallbackCount;
            snap.Valid = true;
            prof.AttachPhysicsTelemetry(frameIdx, snap);
        }
#else
        (void)ps;
#endif
    }

    void Scene::StepSimulation(Timestep dt, PhysicsScene* physicsScene) {
        if (!CanMutate()) return;
        if (physicsScene) m_RuntimePhysicsScene = physicsScene;
        auto* ps = m_RuntimePhysicsScene;

        ExecuteFrameScriptPhase(dt);
        ExecuteFixedTick(dt, ps);
        ExecuteLatePresentationPhase(dt, ps);
        PublishSimulationProfilerTelemetry(*this, ps);
    }

    void Scene::OnUpdateRuntime(Timestep ts, PhysicsScene* physicsScene) {
        if (!CanMutate()) return;
        if (physicsScene) m_RuntimePhysicsScene = physicsScene;
        auto* ps = m_RuntimePhysicsScene;

        ExecuteFrameScriptPhase(ts);
        ExecuteFixedTickInternal(ts, ps, false);
        ExecuteLatePresentationPhase(ts, ps);
        PublishSimulationProfilerTelemetry(*this, ps);
    }

    void Scene::OnRuntimeStop(PhysicsScene* physicsScene) {
        if (!CanMutate()) return;
        WorldStream::Detach(*this);
        PhysicsScene* activePhysics = physicsScene ? physicsScene : m_RuntimePhysicsScene;
        StopExtensions();
        m_RuntimeActive = false;
        ResetFixedTickSession();
        m_DormantEntities.clear();
        m_PendingPhysicsAttachRetry.clear();
        m_PendingPhysicsEntities.clear();
        m_PendingPhysicsRebuildEntities.clear();
        m_PendingJointEntities.clear();
        m_PendingPhysicsEntities.clear();
        m_PendingPhysicsRebuildEntities.clear();
        m_PresentationPoseCache.reset();
        m_PresentationCameraHint = {};
        if (m_Significance) m_Significance->ResetSession();
        SceneAudioBridge::OnRuntimeStop(*this);
        SceneCharacterBridge::OnRuntimeStop(*this);
        SceneNavigationBridge::OnRuntimeStop(*this);
        SceneScriptBridge::OnRuntimeStop(*this);
        if (m_WindField) {
            m_WindField->ClearAllWeatherOverrides();
            m_WindField->SyncFromScene(*this);
        }
        MaterialParameterCollectionRegistry::Get().ResetOverridesToDefaults();
        if (activePhysics) {
            SceneJointBridge::TeardownAllJoints(*this, activePhysics, true);
            SceneRagdollBridge::TeardownAllRagdolls(*this, false);
            for (auto entity : m_Registry.view<RigidBody3D>()) {
                ScenePhysicsBridge::TeardownEntityPhysics(*this, entity, activePhysics);
            }
            activePhysics->GetContactCollector().Clear();
            activePhysics->OptimizeBroadPhase();
        }
        m_EventBus.Clear();
        CameraRigSystem::ResetState(*this);
        m_CameraDirector.Reset();
        m_RuntimePhysicsScene = nullptr;
    }

    void Scene::PossessPawn(Entity controller, Entity pawn) {
        if (!CanMutate() || !controller || controller.GetSceneData() != this) return;
        auto& pcc = controller.HasComponent<PlayerControllerComponent>()
            ? controller.GetComponent<PlayerControllerComponent>()
            : controller.AddComponent<PlayerControllerComponent>();
        if (static_cast<u64>(pcc.PossessedPawnUUID) != 0 && pawn && pcc.PossessedPawnUUID != pawn.GetUUID()) {
            UnpossessPawn(controller);
        }
        if (!pawn || pawn.GetSceneData() != this) {
            pcc.PossessedPawnUUID = UUID(0);
            return;
        }
        pcc.PossessedPawnUUID = pawn.GetUUID();
        if (!pawn.HasComponent<PawnControlInputComponent>()) {
            pawn.AddComponent<PawnControlInputComponent>();
        } else {
            pawn.GetComponent<PawnControlInputComponent>().ResetTransient();
        }
    }

    void Scene::UnpossessPawn(Entity controller) {
        if (!CanMutate() || !controller || controller.GetSceneData() != this) return;
        if (!controller.HasComponent<PlayerControllerComponent>()) return;
        auto& pcc = controller.GetComponent<PlayerControllerComponent>();
        if (static_cast<u64>(pcc.PossessedPawnUUID) != 0) {
            Entity pawn = GetEntityByUUID(pcc.PossessedPawnUUID);
            if (pawn && pawn.HasComponent<PawnControlInputComponent>()) {
                pawn.GetComponent<PawnControlInputComponent>().ResetTransient();
            }
        }
        pcc.PossessedPawnUUID = UUID(0);
    }

    Entity Scene::GetPossessedPawn(Entity controller) const {
        if (!controller || controller.GetSceneData() != this || !controller.HasComponent<PlayerControllerComponent>()) {
            return {};
        }
        const auto& pcc = controller.GetComponent<PlayerControllerComponent>();
        if (static_cast<u64>(pcc.PossessedPawnUUID) == 0) return {};
        return const_cast<Scene*>(this)->GetEntityByUUID(pcc.PossessedPawnUUID);
    }

    void Scene::UpdatePlayerControllers() {
        auto view = m_Registry.view<PlayerControllerComponent>();
        for (auto entityID : view) {
            if (!IsEntityActive(m_Registry, entityID, m_RuntimeActive)) continue;
            auto& pcc = view.get<PlayerControllerComponent>(entityID);
            if (!pcc.ConsumeInput || static_cast<u64>(pcc.PossessedPawnUUID) == 0) continue;

            Entity pawn = GetEntityByUUID(pcc.PossessedPawnUUID);
            if (!pawn || !IsEntityActive(m_Registry, static_cast<entt::entity>(pawn), m_RuntimeActive)) continue;

            const auto [moveX, moveY] = Input::GetAxis2D("Move", pcc.PlayerIndex);
            const auto [lookX, lookY] = Input::GetAxis2D("Look", pcc.PlayerIndex);
            pcc.ControlEulerDeg.y += lookX * pcc.LookSensitivity;
            pcc.ControlEulerDeg.x = std::clamp(pcc.ControlEulerDeg.x - lookY * pcc.LookSensitivity,
                                               pcc.MinPitchDeg, pcc.MaxPitchDeg);

            auto& pawnInput = pawn.HasComponent<PawnControlInputComponent>()
                ? pawn.GetComponent<PawnControlInputComponent>()
                : pawn.AddComponent<PawnControlInputComponent>();
            pawnInput.MoveAxis = glm::vec2(moveX, moveY);
            pawnInput.LookDelta = glm::vec2(lookX, lookY);
            pawnInput.ControlEulerDeg = pcc.ControlEulerDeg;
            pawnInput.SprintHeld = Input::IsActionPressed("Sprint", pcc.PlayerIndex);
            if (Input::IsActionJustPressed("Jump", pcc.PlayerIndex)) {
                pawnInput.JumpRequested = true;
            }
            pawnInput.ActionMask = 0;
            if (pawnInput.JumpRequested) pawnInput.ActionMask |= 1u << 0;
            if (pawnInput.SprintHeld) pawnInput.ActionMask |= 1u << 1;
            if (Input::IsActionPressed("Fire", pcc.PlayerIndex)) pawnInput.ActionMask |= 1u << 2;
            if (Input::IsActionJustPressed("Interact", pcc.PlayerIndex)) pawnInput.ActionMask |= 1u << 3;
        }
    }

    void Scene::OnPreScriptReload() {
        if (!CanMutate()) return;
        GetCommandBuffer().Clear();
        SceneScriptBridge::OnPreScriptReload(*this);
        GetCommandBuffer().Clear();
    }

    void Scene::OnPostScriptReload(bool isRuntimeActive) {
        if (!CanMutate()) return;
        SceneScriptBridge::OnPostScriptReload(*this, isRuntimeActive);
        m_SimulationFaulted = false;
    }

    namespace {
        bool IsJointComponentTypeId(entt::id_type type) {
            return type == entt::type_hash<FixedJoint3D>::value() ||
                   type == entt::type_hash<HingeJoint3D>::value() ||
                   type == entt::type_hash<SliderJoint3D>::value() ||
                   type == entt::type_hash<DistanceJoint3D>::value() ||
                   type == entt::type_hash<ConeTwistJoint3D>::value() ||
                   type == entt::type_hash<SixDOFJoint3D>::value();
        }
    }

    void Scene::BeforeComponentRemove(entt::entity entity, entt::id_type type) {
        ++m_SceneGeneration;
        if (type == entt::type_hash<ScriptStackComponent>::value()) SceneScriptBridge::TeardownEntityScript(*this, entity);
        if (IsJointComponentTypeId(type)) {
            SceneJointBridge::TeardownJointComponent(*this, entity, m_RuntimePhysicsScene, type);
        }
        if (type == entt::type_hash<RigidBody3D>::value()) {
            SceneJointBridge::TeardownEntityJoints(*this, entity, m_RuntimePhysicsScene);
            ScenePhysicsBridge::TeardownEntityPhysics(*this, entity, m_RuntimePhysicsScene);
        } else if (type == entt::type_hash<CollisionShape3D>::value() ||
                   type == entt::type_hash<CompoundCollider3D>::value()) {
            const entt::entity owner = ScenePhysicsBridge::FindOwningRigidBodyEntity(*this, entity);
            if (owner == entity) {
                SceneJointBridge::TeardownEntityJoints(*this, entity, m_RuntimePhysicsScene);
                ScenePhysicsBridge::TeardownEntityPhysics(*this, entity, m_RuntimePhysicsScene);
            }
            if (m_RuntimePhysicsScene && owner != entt::null) {
                m_PendingPhysicsRebuildEntities.insert(owner);
            }
        }
        if (type == entt::type_hash<CharacterControllerComponent>::value())
            SceneCharacterBridge::TeardownEntityCharacter(*this, entity);
        if (type == entt::type_hash<RagdollComponent>::value())
            SceneRagdollBridge::TeardownEntityRagdoll(*this, entity);
        if (type == entt::type_hash<VFXComponent>::value() || type == entt::type_hash<CharacterVFXComponent>::value()) {
            if (m_VFXSystem) m_VFXSystem->TeardownEntity(*this, entity);
        }
        if (type == entt::type_hash<AnimatorComponent>::value())
            SceneCharacterBridge::NotifyAnimatorRemoved(*this, entity);
        if (type == entt::type_hash<AudioSourceComponent>::value() || type == entt::type_hash<PhysicsImpactAudioComponent>::value())
            SceneAudioBridge::TeardownEntityAudio(*this, entity);
    }

    void Scene::AfterComponentAdd(entt::entity entity, entt::id_type type) {
        ++m_SceneGeneration;
        if (!m_RuntimePhysicsScene) return;
        if (IsJointComponentTypeId(type)) {
            m_PendingJointEntities.insert(entity);
        } else if (type == entt::type_hash<RigidBody3D>::value()) {
            m_PendingPhysicsEntities.insert(entity);
        } else if (type == entt::type_hash<RagdollComponent>::value()) {
            m_PendingJointEntities.insert(entity);
        } else if (type == entt::type_hash<CollisionShape3D>::value() ||
                   type == entt::type_hash<CompoundCollider3D>::value()) {
            const entt::entity owner = ScenePhysicsBridge::FindOwningRigidBodyEntity(*this, entity);
            if (owner != entt::null) {
                if (owner != entity ||
                    (m_Registry.all_of<RigidBody3D>(owner) && !m_Registry.get<RigidBody3D>(owner).RuntimeBodyID.IsInvalid())) {
                    m_PendingPhysicsRebuildEntities.insert(owner);
                } else {
                    m_PendingPhysicsEntities.insert(owner);
                }
            }
        }
    }

    void Scene::OnCommandsApplied() {
        auto rebuilds = std::move(m_PendingPhysicsRebuildEntities);
        m_PendingPhysicsRebuildEntities.clear();
        auto pending = std::move(m_PendingPhysicsEntities);
        m_PendingPhysicsEntities.clear();
        auto pendingJoints = std::move(m_PendingJointEntities);
        m_PendingJointEntities.clear();
        for (auto entity : rebuilds) {
            pending.erase(entity);
            ScenePhysicsBridge::RebuildBodyForEntity(*this, entity, m_RuntimePhysicsScene);
            pendingJoints.insert(entity);
        }
        for (auto entity : pending) {
            ScenePhysicsBridge::CreateBodyForEntity(*this, entity, m_RuntimePhysicsScene);
            pendingJoints.insert(entity);
        }
        if (m_RuntimePhysicsScene) {
            for (auto entity : pendingJoints) {
                SceneJointBridge::SyncEntityJoints(*this, entity, m_RuntimePhysicsScene);
                SceneRagdollBridge::SyncEntityRagdoll(*this, entity, m_RuntimePhysicsScene);
            }
        }
    }

    void Scene::OnEntityEffectiveStateChanged(Entity entity) {
        if (!entity || entity.GetSceneData() != this) return;
        const entt::entity handle = static_cast<entt::entity>(entity);
        if (m_Significance) m_Significance->MarkEntityChanged(handle);
        if (!IsEntityActive(m_Registry, handle, m_RuntimeActive)) {
            m_DormantEntities.remove(handle);
            if (m_Scheduler && m_Registry.all_of<IDComponent>(handle)) {
                SimulationDecision inactiveDecision;
                inactiveDecision.Reason = SimulationTierReason::Inactive;
                inactiveDecision.IntervalTicks = 0;
                const uint64_t tick = m_ActiveFixedTick ? m_ActiveFixedTick->TickIndex : m_LastCommittedTickId;
                m_Scheduler->OnEntityDecisionChanged(m_Registry.get<IDComponent>(handle).ID, inactiveDecision, tick);
            }
        }
        ScenePhysicsBridge::SyncEntityState(*this, handle, m_RuntimePhysicsScene);
        if (m_RuntimePhysicsScene && !m_Registry.all_of<RigidBody3D>(handle) &&
            (m_Registry.all_of<CollisionShape3D>(handle) || m_Registry.all_of<CompoundCollider3D>(handle))) {
            const entt::entity owner = ScenePhysicsBridge::FindOwningRigidBodyEntity(*this, handle);
            if (owner != entt::null && !m_Destroying.contains(owner)) {
                ScenePhysicsBridge::RebuildBodyForEntity(*this, owner, m_RuntimePhysicsScene);
            }
        }
        SceneCharacterBridge::SyncEntityState(*this, handle);
        SceneRagdollBridge::SyncEntityState(*this, handle, m_RuntimePhysicsScene);
        SceneAudioBridge::SyncEntityState(*this, handle);
        SceneScriptBridge::SyncEntityState(*this, handle);
    }

    void Scene::OnEntityLayerChanged(Entity entity, u8 newLayer) {
        if (!entity || entity.GetSceneData() != this) return;
        const entt::entity handle = static_cast<entt::entity>(entity);
        ScenePhysicsBridge::SyncEntityLayer(*this, handle, m_RuntimePhysicsScene, newLayer);
        SceneCharacterBridge::SyncEntityLayer(*this, handle, newLayer);
        if (auto* rag = m_Registry.try_get<RagdollComponent>(handle)) {
            rag->LayerIndex = newLayer & 31u;
            if (rag->RuntimeRagdoll) {
                rag->RuntimeRagdoll->SetLayerIndex(rag->LayerIndex);
            }
        }
    }

    void Scene::OnEntityHierarchyChanged(entt::entity entity) {
        if (m_TransformHistory) m_TransformHistory->NotifyEntityDiscontinuity(entity);
        if (m_RuntimePhysicsScene && m_Registry.valid(entity) && !m_Registry.all_of<RigidBody3D>(entity)) {
            const entt::entity owner = ScenePhysicsBridge::FindOwningRigidBodyEntity(*this, entity);
            if (owner != entt::null && owner != entity && !m_Destroying.contains(owner)) {
                ScenePhysicsBridge::RebuildBodyForEntity(*this, owner, m_RuntimePhysicsScene);
            }
        }
    }

    void Scene::OnEntityReparented(entt::entity child, entt::entity previousParent, entt::entity newParent) {
        (void)newParent;
        if (m_TransformHistory) m_TransformHistory->NotifyEntityDiscontinuity(child);
        if (!m_RuntimePhysicsScene || !m_Registry.valid(child) || m_Registry.all_of<RigidBody3D>(child)) {
            return;
        }
        if (previousParent != entt::null && m_Registry.valid(previousParent)) {
            const entt::entity prevOwner = ScenePhysicsBridge::FindOwningRigidBodyEntity(*this, previousParent);
            if (prevOwner != entt::null && !m_Destroying.contains(prevOwner)) {
                ScenePhysicsBridge::RebuildBodyForEntity(*this, prevOwner, m_RuntimePhysicsScene);
            }
        }
        const entt::entity newOwner = ScenePhysicsBridge::FindOwningRigidBodyEntity(*this, child);
        if (newOwner != entt::null && newOwner != child && !m_Destroying.contains(newOwner)) {
            ScenePhysicsBridge::RebuildBodyForEntity(*this, newOwner, m_RuntimePhysicsScene);
        }
    }

}
