#include "SceneVFXSystemInternal.hpp"

namespace Kite {
    using namespace VFXDetail;

    void VFXRuntimeEmitterStack::SetDefinition(const EmitterDefinition& def) {
        Id = def.Id;
        Name = def.Name;
        Enabled = def.Enabled;
        TriggerOnly = def.TriggerOnly;
        RequestedRoute = def.RequestedRoute;
        OutputKind = def.OutputKind;
        MeshRef = def.MeshRef;
        SortLayer = def.SortLayer;
        SortOrder = def.SortOrder;
        LocalTransform = def.LocalTransform;
        Config = def.Config;
        if (!def.ShapeMeshRef.empty() && Config.Shape.MeshPath.empty()) {
            Config.Shape.MeshPath = def.ShapeMeshRef;
        }
        if (def.MaterialAssetUUID != 0 && Config.MaterialAsset == 0) {
            Config.MaterialAsset = def.MaterialAssetUUID;
        }
        Resources = def.Resources;
        VisualGraph = def.VisualGraph;
    }

    EmitterDefinition VFXRuntimeEmitterStack::GetDefinition() const {
        EmitterDefinition def;
        def.Id = Id;
        def.Name = Name;
        def.Enabled = Enabled;
        def.TriggerOnly = TriggerOnly;
        def.RequestedRoute = RequestedRoute;
        def.OutputKind = OutputKind;
        def.MeshRef = MeshRef;
        def.SortLayer = SortLayer;
        def.SortOrder = SortOrder;
        def.LocalTransform = LocalTransform;
        def.Config = Config;
        def.Config.Collision.WorldRaycast = nullptr;
        def.Resources = Resources;
        def.ShapeMeshRef = Config.Shape.MeshPath;
        def.MaterialAssetUUID = Config.MaterialAsset;
        def.VisualGraph = VisualGraph;
        return def;
    }

    void VFXRuntimeEmitterStack::Initialize(uint32_t baseSeed) {
        if (Config.Shape.Type == ParticleEmitterShapeType::MeshSurface &&
            !Config.Shape.MeshPath.empty() && !Config.Shape.MeshSampler) {
            Config.Shape.MeshSampler = std::make_shared<ParticleMeshSampler>();
            Config.Shape.MeshSampler->LoadFromVFS(Config.Shape.MeshPath);
        }
        if (!System) {
            System = std::make_shared<ParticleSystem>(Config);
        } else {
            System->SetConfig(Config);
        }
        RibbonBuilder.Reset();
        BeamBuilder.Reset();
        ObservedTeleportCount = System->GetTeleportCutCount();
        System->SetSeed(HashEmitterSeed(baseSeed, Id));
        System->SetDeterministicIdentity(baseSeed, VFXHashPRNG::HashString32(Id.empty() ? Name : Id));
        System->SetEmitting(Enabled && !TriggerOnly && Config.PlayOnAwake);
    }

    EmitterTransform VFXRuntimeEmitterStack::GetWorldTransform(const glm::vec3& pos,
                                                               const glm::quat& rot,
                                                               const glm::vec3& scale) const {
        return {
            pos + rot * (LocalTransform.Translation * scale),
            rot * LocalTransform.Rotation,
            scale * LocalTransform.Scale
        };
    }


    VFXInstanceHandle SceneVFXSystem::AllocateSlot(entt::entity owner,
                                                   const ParticleEffectDefinition& def,
                                                   std::shared_ptr<const VFXAssetRecord> sharedRecord,
                                                   uint32_t seedOverride,
                                                   bool startPlaying,
                                                   bool isCharacterEffect,
                                                   const VFXParameterOverrides& paramOverrides,
                                                   const VFXMaterialOverrides& materialOverrides,
                                                   PhysicsScene* physicsScene) {
        uint32_t slot = 0;
        if (!m_FreeSlots.empty()) {
            slot = m_FreeSlots.back();
            m_FreeSlots.pop_back();
        } else {
            slot = static_cast<uint32_t>(m_Instances.size());
            m_Instances.emplace_back();
        }

        const uint32_t gen = std::max(1u, m_NextGeneration++);
        if (m_NextGeneration == 0) m_NextGeneration = 1;

        auto& inst = m_Instances[slot];
        inst = VFXRuntimeInstance{};
        inst.Handle = {slot, gen};
        inst.OwnerEntity = owner;
        inst.SharedRecord = std::move(sharedRecord);
        inst.AuthoredDefinition = inst.SharedRecord ? ParticleEffectDefinition{} : def;
        inst.ActiveParameterOverrides = paramOverrides;
        inst.ActiveMaterialOverrides = materialOverrides;

        const ParticleEffectDefinition& baseDef = inst.SharedRecord ? inst.SharedRecord->Definition : inst.AuthoredDefinition;
        VFXBlackboard::Resolve(baseDef, inst.ActiveParameterOverrides, inst.ResolvedBlackboard, &inst.OverrideDiagnostics);
        VFXBlackboard::ApplyToDefinition(baseDef, inst.ResolvedBlackboard, inst.EffectiveDefinition);

        inst.Seed = (seedOverride != 0) ? seedOverride : inst.EffectiveDefinition.Seed;
        inst.Playing = startPlaying;
        inst.IsCharacterEffect = isCharacterEffect;
        inst.OffscreenPolicy = inst.EffectiveDefinition.OffscreenPolicy;
        if (!inst.EffectiveDefinition.Emitters.empty()) {
            inst.RequestedRoute = inst.EffectiveDefinition.Emitters.front().RequestedRoute;
        }
        inst.EffectiveRoute = VFXExecutionRoute::CPU;

        inst.Emitters.reserve(inst.EffectiveDefinition.Emitters.size());
        for (const auto& ed : inst.EffectiveDefinition.Emitters) {
            VFXRuntimeEmitterStack stack;
            stack.Id = ed.Id;
            stack.Name = ed.Name;
            stack.Enabled = ed.Enabled;
            stack.Visible = true;
            stack.TriggerOnly = ed.TriggerOnly;
            stack.RequestedRoute = ed.RequestedRoute;
            stack.OutputKind = ed.OutputKind;
            stack.MeshRef = ed.MeshRef;
            stack.SortLayer = ed.SortLayer;
            stack.SortOrder = ed.SortOrder;
            stack.LocalTransform = ed.LocalTransform;
            stack.Config = ed.Config;
            if (!ed.ShapeMeshRef.empty() && stack.Config.Shape.MeshPath.empty()) {
                stack.Config.Shape.MeshPath = ed.ShapeMeshRef;
            }
            if (ed.MaterialAssetUUID != 0 && stack.Config.MaterialAsset == 0) {
                stack.Config.MaterialAsset = ed.MaterialAssetUUID;
            }
            stack.Resources = ed.Resources;
            stack.VisualGraph = ed.VisualGraph;
            inst.Emitters.push_back(std::move(stack));
        }

        ApplyMaterialOverrides(inst.Emitters, inst.ActiveMaterialOverrides);

        for (size_t idx = 0; idx < inst.Emitters.size(); ++idx) {
            auto& stack = inst.Emitters[idx];
            stack.Initialize(inst.Seed);
            if (stack.System) {
                stack.System->SetEmitterIndex(static_cast<uint32_t>(idx));
                stack.System->SetEmitting(inst.Playing && stack.Enabled && !stack.TriggerOnly &&
                                          stack.Config.PlayOnAwake);
            }
            ResetGpuStackState(stack);
        }

        ResolveInstanceRoutes(inst, m_GpuSimulationAvailable, m_AllowAutoGpuRoute, m_AutoGpuMinMaxParticles);
        inst.PhysicsBindingsDirty = true;
        BindPhysicsSceneToInstance(inst, physicsScene);
        UpdateInstanceWorldBounds(inst);
        inst.Transport.NotifyExternalReset(inst.Playing ? VFXPlaybackState::Playing : VFXPlaybackState::Stopped);
        if (inst.Playing) {
            PrewarmInstance(inst, physicsScene);
        }
        return inst.Handle;
    }

    bool SceneVFXSystem::ApplyOverridesInPlace(VFXRuntimeInstance& inst,
                                               const VFXParameterOverrides& paramOverrides,
                                               const VFXMaterialOverrides& materialOverrides,
                                               std::vector<VFXDiagnostic>* outDiagnostics) {
        const ParticleEffectDefinition& baseDef = inst.SharedRecord ? inst.SharedRecord->Definition : inst.AuthoredDefinition;
        inst.ActiveParameterOverrides = paramOverrides;
        inst.ActiveMaterialOverrides = materialOverrides;
        inst.OverrideDiagnostics.clear();

        VFXBlackboard::Resolve(baseDef, inst.ActiveParameterOverrides, inst.ResolvedBlackboard, &inst.OverrideDiagnostics);
        VFXBlackboard::ApplyToDefinition(baseDef, inst.ResolvedBlackboard, inst.EffectiveDefinition);

        if (outDiagnostics && !inst.OverrideDiagnostics.empty()) {
            outDiagnostics->insert(outDiagnostics->end(), inst.OverrideDiagnostics.begin(), inst.OverrideDiagnostics.end());
        }

        for (size_t i = 0; i < inst.Emitters.size() && i < inst.EffectiveDefinition.Emitters.size(); ++i) {
            auto& stack = inst.Emitters[i];
            const auto& ed = inst.EffectiveDefinition.Emitters[i];
            const auto prevRaycast = stack.Config.Collision.WorldRaycast;
            stack.RequestedRoute = ed.RequestedRoute;
            stack.OutputKind = ed.OutputKind;
            stack.Config = ed.Config;
            stack.Config.Collision.WorldRaycast = prevRaycast;
            stack.Resources = ed.Resources;
            stack.VisualGraph = ed.VisualGraph;
            if (!ed.ShapeMeshRef.empty() && stack.Config.Shape.MeshPath.empty()) {
                stack.Config.Shape.MeshPath = ed.ShapeMeshRef;
            }
            if (ed.MaterialAssetUUID != 0 && stack.Config.MaterialAsset == 0) {
                stack.Config.MaterialAsset = ed.MaterialAssetUUID;
            }
        }
        ApplyMaterialOverrides(inst.Emitters, inst.ActiveMaterialOverrides);
        if (!inst.EffectiveDefinition.Emitters.empty()) {
            inst.RequestedRoute = inst.EffectiveDefinition.Emitters.front().RequestedRoute;
        }
        ResolveInstanceRoutes(inst, m_GpuSimulationAvailable, m_AllowAutoGpuRoute, m_AutoGpuMinMaxParticles);
        inst.PhysicsBindingsDirty = true;
        for (auto& stack : inst.Emitters) {
            if (stack.System) {
                stack.System->SetConfig(stack.Config);
                stack.System->SetEmitting(inst.Playing && stack.Enabled && !stack.TriggerOnly &&
                                          stack.Config.PlayOnAwake);
            }
        }
        return inst.OverrideDiagnostics.empty();
    }

    void SceneVFXSystem::DestroySlot(VFXInstanceHandle handle) {
        if (!handle.IsValid()) return;
        if ((handle.Slot & kTransientSlotMask) != 0u) {
            ReleaseTransientEffect(handle);
            return;
        }
        if (handle.Slot >= m_Instances.size()) return;
        auto& inst = m_Instances[handle.Slot];
        if (inst.Handle != handle) return;
        m_HistoricalDroppedSpawns += inst.Stats.DroppedSpawns;
        m_HistoricalDroppedEvents += inst.Stats.DroppedEvents;
        for (const auto& stack : inst.Emitters) {
            if (stack.System) {
                m_HistoricalDroppedSpawns += stack.System->GetDroppedSpawnCount();
                m_HistoricalDroppedEvents += stack.System->GetDroppedEventCount();
            }
        }
        inst = VFXRuntimeInstance{};
        m_FreeSlots.push_back(handle.Slot);
    }

    void SceneVFXSystem::BindPhysicsSceneToInstance(VFXRuntimeInstance& inst,
                                                    PhysicsScene* physicsScene,
                                                    const SceneData* scene) {
        if (scene != nullptr && inst.OwnerEntity != entt::null) {
            const auto& registry = scene->GetRegistry();
            if (registry.valid(inst.OwnerEntity)) {
                inst.OwnerIgnoreBodyRawIDs.clear();
                auto appendUniqueBodyRaw = [&](uint32_t raw, bool isInvalid) {
                    if (isInvalid) return;
                    if (std::find(inst.OwnerIgnoreBodyRawIDs.begin(), inst.OwnerIgnoreBodyRawIDs.end(), raw) ==
                        inst.OwnerIgnoreBodyRawIDs.end()) {
                        inst.OwnerIgnoreBodyRawIDs.push_back(raw);
                    }
                };
                auto collectEntityBodies = [&](entt::entity e) {
                    if (!registry.valid(e)) return;
                    if (const auto* rb = registry.try_get<RigidBody3D>(e)) {
                        appendUniqueBodyRaw(rb->RuntimeBodyID.GetIndexAndSequenceNumber(), rb->RuntimeBodyID.IsInvalid());
                    }
                    if (const auto* ccc = registry.try_get<CharacterControllerComponent>(e); ccc && ccc->RuntimeController) {
                        const BodyID inner = ccc->RuntimeController->GetInnerBodyID();
                        appendUniqueBodyRaw(inner.GetIndexAndSequenceNumber(), inner.IsInvalid());
                    }
                };
                collectEntityBodies(inst.OwnerEntity);
                if (const auto* bsc = registry.try_get<BoneSocketComponent>(inst.OwnerEntity);
                    bsc && static_cast<uint64_t>(bsc->TargetEntityUUID) != 0) {
                    collectEntityBodies(scene->FindEntityHandleByUUID(bsc->TargetEntityUUID));
                }
            }
        }

        uint64_t ignoreHash = 14695981039346656037ull;
        for (uint32_t raw : inst.OwnerIgnoreBodyRawIDs) {
            ignoreHash ^= static_cast<uint64_t>(raw);
            ignoreHash *= 1099511628211ull;
        }
        if (!inst.PhysicsBindingsDirty &&
            inst.BoundPhysicsScene == physicsScene &&
            inst.BoundIgnoreBodiesHash == ignoreHash) {
            return;
        }

        inst.RuntimeDiagnostics.clear();
        std::vector<BodyID> ignoreBodies;
        ignoreBodies.reserve(inst.OwnerIgnoreBodyRawIDs.size());
        for (uint32_t raw : inst.OwnerIgnoreBodyRawIDs) {
            ignoreBodies.emplace_back(raw);
        }

        for (auto& stack : inst.Emitters) {
            if (stack.Config.Collision.CollisionMode != ParticleCollisionMode::ScenePhysics) {
                continue;
            }
            ParticleRaycastFn callback;
            if (physicsScene) {
                const uint32_t layerMask32 =
                    static_cast<uint32_t>(stack.Config.Collision.CollisionLayerMask & 0xFFFFFFFFull);
                const bool ignoreTriggers = stack.Config.Collision.IgnoreTriggers;
                const bool ignoreOwner = stack.Config.Collision.IgnoreOwnerBody;
                const bool useSphereCast = stack.Config.Collision.UseSphereCast;
                const float sphereRadius = std::max(0.01f, stack.Config.Collision.ParticleRadius);
                const std::vector<BodyID> capturedIgnoreBodies = ignoreOwner ? ignoreBodies : std::vector<BodyID>{};
                const BodyID primaryIgnore =
                    capturedIgnoreBodies.empty() ? BodyID() : capturedIgnoreBodies[0];

                callback = [physicsScene,
                            layerMask32,
                            ignoreTriggers,
                            useSphereCast,
                            sphereRadius,
                            capturedIgnoreBodies,
                            primaryIgnore](const glm::vec3& origin,
                                           const glm::vec3& direction,
                                           float distance,
                                           glm::vec3& point,
                                           glm::vec3& normal) {
                    RayCastHit hit;
                    const bool hasHit = (useSphereCast && sphereRadius > 1e-4f)
                        ? physicsScene->SphereCast(origin, sphereRadius, direction, distance, hit, layerMask32,
                                                   ignoreTriggers, primaryIgnore, capturedIgnoreBodies)
                        : physicsScene->CastRay(origin, direction, distance, hit, layerMask32, ignoreTriggers,
                                                primaryIgnore, capturedIgnoreBodies);
                    if (!hasHit) {
                        return false;
                    }
                    point = hit.Position;
                    normal = hit.Normal;
                    return true;
                };
            } else if (stack.Enabled && stack.Config.Collision.Enabled) {
                inst.RuntimeDiagnostics.push_back({
                    VFXDiagnosticSeverity::Warning,
                    "PHYSICS_SCENE_UNAVAILABLE",
                    stack.Id,
                    "ScenePhysics collision enabled on emitter '" + stack.Id +
                        "', but PhysicsScene is unavailable; degrading safely to no collision."
                });
            }

            stack.Config.Collision.WorldRaycast = callback;
            if (stack.System) {
                stack.System->GetConfig().Collision.WorldRaycast = callback;
            }
        }
        inst.BoundPhysicsScene = physicsScene;
        inst.BoundIgnoreBodiesHash = ignoreHash;
        inst.PhysicsBindingsDirty = false;
    }

    VFXInstanceHandle SceneVFXSystem::EnsureInstance(SceneData& scene, entt::entity entity, PhysicsScene* physicsScene) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entity) || !registry.all_of<VFXComponent>(entity)) return {};
        auto& comp = registry.get<VFXComponent>(entity);

        if (auto* existing = GetInstance(comp.RuntimeHandle); existing && existing->OwnerEntity == entity) {
            BindPhysicsSceneToInstance(*existing, physicsScene);
            return comp.RuntimeHandle;
        }

        return RebuildInstance(scene, entity, physicsScene);
    }

    VFXInstanceHandle SceneVFXSystem::RebuildInstance(SceneData& scene, entt::entity entity, PhysicsScene* physicsScene) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entity) || !registry.all_of<VFXComponent>(entity)) return {};
        auto& comp = registry.get<VFXComponent>(entity);

        if (comp.RuntimeHandle.IsValid()) {
            DestroySlot(comp.RuntimeHandle);
            comp.RuntimeHandle = {};
        }

        std::shared_ptr<const VFXAssetRecord> record;
        const ParticleEffectDefinition* defToUse = nullptr;

        if (comp.BindingMode == VFXBindingMode::Reference) {
            std::vector<VFXDiagnostic> diags;
            record = GetResourceCache().Acquire(comp.EffectAsset, comp.AssetPath, &diags);
            if (!record) {
                comp.MissingAssetError = true;
                comp.LastDiagnostic = diags.empty()
                    ? "Failed to load referenced VFX asset"
                    : diags.front().Message;
                comp.RuntimePlaying = false;
                return {};
            }
            comp.MissingAssetError = false;
            comp.LastDiagnostic.clear();
            if (static_cast<uint64_t>(comp.EffectAsset) == 0 && static_cast<uint64_t>(record->AssetUUID) != 0) {
                comp.EffectAsset = record->AssetUUID;
            }
            defToUse = &record->Definition;
        } else {
            comp.MissingAssetError = false;
            comp.LastDiagnostic.clear();
            defToUse = &comp.InlineDefinition;
        }

        const bool playing = comp.Active && comp.AutoPlay;
        comp.RuntimePlaying = playing;
        comp.RuntimeHandle = AllocateSlot(entity,
                                          *defToUse,
                                          record,
                                          comp.SeedOverride,
                                          playing,
                                          false,
                                          comp.ParameterOverrides,
                                          comp.MaterialOverrides,
                                          physicsScene);
        if (auto* inst = GetInstance(comp.RuntimeHandle)) {
            inst->MaxRenderDistance = comp.MaxRenderDistance;
            inst->Priority = comp.Priority;
            inst->OffscreenPolicy = (comp.OffscreenPolicy != VFXOffscreenPolicy::PauseAndHold)
                ? comp.OffscreenPolicy
                : inst->EffectiveDefinition.OffscreenPolicy;
            if (!inst->OverrideDiagnostics.empty()) {
                comp.LastDiagnostic = inst->OverrideDiagnostics.front().Message;
            }
        }
        return comp.RuntimeHandle;
    }

    VFXInstanceHandle SceneVFXSystem::CreateStandaloneDefinitionInstance(entt::entity owner,
                                                                         UUID assetUUID,
                                                                         const std::string& assetPath,
                                                                         const ParticleEffectDefinition& fallbackDef,
                                                                         PhysicsScene* physicsScene) {
        std::shared_ptr<const VFXAssetRecord> record;
        const ParticleEffectDefinition* def = &fallbackDef;
        if (static_cast<uint64_t>(assetUUID) != 0 || !assetPath.empty()) {
            record = GetResourceCache().Acquire(assetUUID, assetPath, nullptr);
            if (record) {
                def = &record->Definition;
            }
        }
        return AllocateSlot(owner, *def, record, 0, true, true, {}, {}, physicsScene);
    }

    void SceneVFXSystem::EnsureCharacterInstances(SceneData& scene, entt::entity entity, PhysicsScene* physicsScene) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entity) || !registry.all_of<CharacterVFXComponent>(entity)) return;
        auto& cvfx = registry.get<CharacterVFXComponent>(entity);

        if (!GetInstance(cvfx.FootstepHandle)) {
            const auto def = CharacterVFX::BuildDefaultFootstepEffect(cvfx.Config);
            cvfx.FootstepHandle = CreateStandaloneDefinitionInstance(
                entity, cvfx.Config.FootstepEffectAsset, cvfx.Config.FootstepEffectPath, def, physicsScene);
        }
        if (!GetInstance(cvfx.LandingHandle)) {
            const auto def = CharacterVFX::BuildDefaultLandingEffect(cvfx.Config);
            cvfx.LandingHandle = CreateStandaloneDefinitionInstance(
                entity, cvfx.Config.LandingEffectAsset, cvfx.Config.LandingEffectPath, def, physicsScene);
        }
    }

    VFXRuntimeInstance* SceneVFXSystem::GetInstance(VFXInstanceHandle handle) {
        if (!handle.IsValid()) return nullptr;
        if ((handle.Slot & kTransientSlotMask) != 0u) {
            const uint32_t rawSlot = handle.Slot & ~kTransientSlotMask;
            if (rawSlot >= m_TransientInstances.size()) return nullptr;
            auto& inst = m_TransientInstances[rawSlot];
            return (inst.Handle == handle) ? &inst : nullptr;
        }
        if (handle.Slot >= m_Instances.size()) return nullptr;
        auto& inst = m_Instances[handle.Slot];
        return (inst.Handle == handle) ? &inst : nullptr;
    }

    const VFXRuntimeInstance* SceneVFXSystem::GetInstance(VFXInstanceHandle handle) const {
        if (!handle.IsValid()) return nullptr;
        if ((handle.Slot & kTransientSlotMask) != 0u) {
            const uint32_t rawSlot = handle.Slot & ~kTransientSlotMask;
            if (rawSlot >= m_TransientInstances.size()) return nullptr;
            const auto& inst = m_TransientInstances[rawSlot];
            return (inst.Handle == handle) ? &inst : nullptr;
        }
        if (handle.Slot >= m_Instances.size()) return nullptr;
        const auto& inst = m_Instances[handle.Slot];
        return (inst.Handle == handle) ? &inst : nullptr;
    }

    VFXRuntimeInstance* SceneVFXSystem::GetEntityInstance(SceneData& scene, entt::entity entity) {
        const auto& registry = scene.GetRegistry();
        if (!registry.valid(entity) || !registry.all_of<VFXComponent>(entity)) return nullptr;
        return GetInstance(registry.get<VFXComponent>(entity).RuntimeHandle);
    }

    const VFXRuntimeInstance* SceneVFXSystem::GetEntityInstance(const SceneData& scene, entt::entity entity) const {
        const auto& registry = scene.GetRegistry();
        if (!registry.valid(entity) || !registry.all_of<VFXComponent>(entity)) return nullptr;
        return GetInstance(registry.get<VFXComponent>(entity).RuntimeHandle);
    }


    void SceneVFXSystem::SetBudget(const VFXSceneBudget& budget) {
        m_Budget = budget;
        m_MaxSceneCollisionQueriesPerTick = budget.MaxCollisionQueriesPerTick;
        m_TransientPool.SetMaxActiveInstances(budget.MaxActiveInstances);
        m_TransientPool.SetMaxIdlePerAsset(budget.MaxPooledIdlePerAsset);
    }

    VFXInstanceHandle SceneVFXSystem::SpawnTransientEffect(const ParticleEffectDefinition& def,
                                                             std::shared_ptr<const VFXAssetRecord> sharedRecord,
                                                             const glm::vec3& worldPos,
                                                             const glm::quat& worldRot,
                                                             const glm::vec3& worldScale,
                                                             int32_t priority,
                                                             uint32_t seedOverride,
                                                             PhysicsScene* physicsScene,
                                                             uint64_t assetKeyOverride) {
        uint64_t assetKey = assetKeyOverride;
        if (assetKey == 0ull) {
            assetKey = sharedRecord ? static_cast<uint64_t>(sharedRecord->AssetUUID) : def.ComputeSemanticHash();
        }
        if (assetKey == 0ull) {
            assetKey = 1ull;
        }

        const bool hasObs = m_HasManualObserver && m_ManualObserver.Valid;
        const glm::vec3 obsPos = hasObs ? m_ManualObserver.CameraPosition : glm::vec3(0.0f);

        VFXInstanceHandle rawHandle{};
        bool reusedSlot = false;
        VFXInstanceHandle evictedRaw{};
        m_TransientPool.SetMaxActiveInstances(m_Budget.MaxActiveInstances);
        m_TransientPool.SetMaxIdlePerAsset(m_Budget.MaxPooledIdlePerAsset);
        if (!m_TransientPool.Acquire(assetKey, priority, worldPos, obsPos, hasObs,
                                     rawHandle, reusedSlot, &evictedRaw, true)) {
            m_Telemetry.DroppedInstances = m_TransientPool.GetDroppedAdmissions();
            return {};
        }

        auto archiveInstanceDrops = [&](const VFXRuntimeInstance& oldInst) {
            m_HistoricalDroppedSpawns += oldInst.Stats.DroppedSpawns;
            m_HistoricalDroppedEvents += oldInst.Stats.DroppedEvents;
            for (const auto& s : oldInst.Emitters) {
                if (s.System) {
                    m_HistoricalDroppedSpawns += s.System->GetDroppedSpawnCount();
                    m_HistoricalDroppedEvents += s.System->GetDroppedEventCount();
                }
            }
        };

        if (evictedRaw.IsValid() && evictedRaw.Slot < m_TransientInstances.size() && evictedRaw.Slot != rawHandle.Slot) {
            archiveInstanceDrops(m_TransientInstances[evictedRaw.Slot]);
            m_TransientInstances[evictedRaw.Slot].Handle = {};
            m_TransientInstances[evictedRaw.Slot].Playing = false;
        }
        if (rawHandle.Slot >= m_TransientInstances.size()) {
            m_TransientInstances.resize(rawHandle.Slot + 1u);
        }

        const VFXInstanceHandle extHandle{ rawHandle.Slot | kTransientSlotMask, rawHandle.Generation };
        auto& inst = m_TransientInstances[rawHandle.Slot];

        const bool sameShapeReuse = reusedSlot &&
            inst.Emitters.size() == (sharedRecord ? sharedRecord->Definition.Emitters.size() : def.Emitters.size()) &&
            !inst.Emitters.empty();
        archiveInstanceDrops(inst);

        const bool sameAssetFastReuse = sameShapeReuse &&
            inst.SharedRecord &&
            inst.SharedRecord == sharedRecord &&
            inst.ActiveParameterOverrides.empty() &&
            inst.ActiveMaterialOverrides.empty();

        if (sameAssetFastReuse) {
            inst.Handle = extHandle;
            inst.OwnerEntity = entt::null;
            inst.OverrideDiagnostics.clear();
            inst.RuntimeDiagnostics.clear();
            inst.Stats = {};
            inst.OwnerIgnoreBodyRawIDs.clear();
            inst.Seed = (seedOverride != 0u) ? seedOverride : inst.EffectiveDefinition.Seed;
            inst.Playing = true;
            inst.IsCharacterEffect = false;
            inst.FinishedEventEmitted = false;
            inst.PrevActiveParticleCount = 0u;
            inst.LastPublishedCollisionCount = 0u;
            inst.IsPooledTransient = true;
            inst.Priority = priority;
            inst.OffscreenPolicy = inst.EffectiveDefinition.OffscreenPolicy;
            inst.WasCulledOffscreen = false;
            inst.HasSteppedOnce = false;
            inst.DecimationCounter = 0u;
            inst.AccumulatedDecimatedDt = 0.0f;
            inst.LastWorldPosition = worldPos;
            inst.LastWorldRotation = worldRot;
            inst.LastWorldScale = worldScale;
            for (size_t idx = 0; idx < inst.Emitters.size(); ++idx) {
                auto& stack = inst.Emitters[idx];
                if (stack.System) {
                    stack.System->Reset();
                    stack.System->SetSeed(HashEmitterSeed(inst.Seed, stack.Id));
                    stack.System->SetDeterministicIdentity(inst.Seed, VFXHashPRNG::HashString32(stack.Id.empty() ? stack.Name : stack.Id));
                    stack.System->SetEmitterIndex(static_cast<uint32_t>(idx));
                    stack.System->SetEmitting(stack.Enabled && !stack.TriggerOnly && stack.Config.PlayOnAwake);
                    stack.ObservedTeleportCount = stack.System->GetTeleportCutCount();
                } else {
                    stack.Initialize(inst.Seed);
                    stack.System->SetEmitterIndex(static_cast<uint32_t>(idx));
                }
                stack.RibbonBuilder.Reset();
                stack.BeamBuilder.Reset();
                ResetGpuStackState(stack);
            }
            inst.Transport.NotifyExternalReset(VFXPlaybackState::Playing);
            inst.PhysicsBindingsDirty = (inst.BoundPhysicsScene != physicsScene);
            BindPhysicsSceneToInstance(inst, physicsScene);
            UpdateInstanceWorldBounds(inst);
            PrewarmInstance(inst, physicsScene);
        } else if (sameShapeReuse) {
            inst.Handle = extHandle;
            inst.OwnerEntity = entt::null;
            inst.SharedRecord = std::move(sharedRecord);
            inst.AuthoredDefinition = inst.SharedRecord ? ParticleEffectDefinition{} : def;
            inst.ActiveParameterOverrides.clear();
            inst.ActiveMaterialOverrides.clear();
            inst.OverrideDiagnostics.clear();
            inst.RuntimeDiagnostics.clear();
            inst.Stats = {};
            inst.OwnerIgnoreBodyRawIDs.clear();
            const ParticleEffectDefinition& baseDef = inst.SharedRecord ? inst.SharedRecord->Definition : inst.AuthoredDefinition;
            VFXBlackboard::Resolve(baseDef, inst.ActiveParameterOverrides, inst.ResolvedBlackboard, &inst.OverrideDiagnostics);
            VFXBlackboard::ApplyToDefinition(baseDef, inst.ResolvedBlackboard, inst.EffectiveDefinition);
            inst.Seed = (seedOverride != 0u) ? seedOverride : inst.EffectiveDefinition.Seed;
            inst.Playing = true;
            inst.IsCharacterEffect = false;
            inst.FinishedEventEmitted = false;
            inst.PrevActiveParticleCount = 0u;
            inst.LastPublishedCollisionCount = 0u;
            inst.IsPooledTransient = true;
            inst.Priority = priority;
            inst.OffscreenPolicy = inst.EffectiveDefinition.OffscreenPolicy;
            inst.WasCulledOffscreen = false;
            inst.HasSteppedOnce = false;
            inst.DecimationCounter = 0u;
            inst.AccumulatedDecimatedDt = 0.0f;
            inst.LastWorldPosition = worldPos;
            inst.LastWorldRotation = worldRot;
            inst.LastWorldScale = worldScale;
            for (size_t idx = 0; idx < inst.Emitters.size(); ++idx) {
                auto& stack = inst.Emitters[idx];
                const auto& ed = inst.EffectiveDefinition.Emitters[idx];
                stack.Config = ed.Config;
                stack.Resources = ed.Resources;
                stack.VisualGraph = ed.VisualGraph;
                stack.Enabled = ed.Enabled;
                stack.Visible = true;
                stack.TriggerOnly = ed.TriggerOnly;
                stack.OutputKind = ed.OutputKind;
                stack.MeshRef = ed.MeshRef;
                stack.SortLayer = ed.SortLayer;
                stack.SortOrder = ed.SortOrder;
                stack.LocalTransform = ed.LocalTransform;
                if (stack.System) {
                    stack.System->SetConfig(stack.Config);
                    stack.System->Reset();
                    stack.System->SetSeed(HashEmitterSeed(inst.Seed, stack.Id));
                    stack.System->SetDeterministicIdentity(inst.Seed, VFXHashPRNG::HashString32(stack.Id.empty() ? stack.Name : stack.Id));
                    stack.System->SetEmitterIndex(static_cast<uint32_t>(idx));
                    stack.System->SetEmitting(stack.Enabled && !stack.TriggerOnly && stack.Config.PlayOnAwake);
                    stack.ObservedTeleportCount = stack.System->GetTeleportCutCount();
                } else {
                    stack.Initialize(inst.Seed);
                    stack.System->SetEmitterIndex(static_cast<uint32_t>(idx));
                }
                stack.RibbonBuilder.Reset();
                stack.BeamBuilder.Reset();
                ResetGpuStackState(stack);
            }
            inst.Transport.NotifyExternalReset(VFXPlaybackState::Playing);
            inst.PhysicsBindingsDirty = true;
            BindPhysicsSceneToInstance(inst, physicsScene);
            UpdateInstanceWorldBounds(inst);
            PrewarmInstance(inst, physicsScene);
        } else {
            inst = VFXRuntimeInstance{};
            inst.Handle = extHandle;
            inst.OwnerEntity = entt::null;
            inst.SharedRecord = std::move(sharedRecord);
            inst.AuthoredDefinition = inst.SharedRecord ? ParticleEffectDefinition{} : def;
            const ParticleEffectDefinition& baseDef = inst.SharedRecord ? inst.SharedRecord->Definition : inst.AuthoredDefinition;
            VFXBlackboard::Resolve(baseDef, inst.ActiveParameterOverrides, inst.ResolvedBlackboard, &inst.OverrideDiagnostics);
            VFXBlackboard::ApplyToDefinition(baseDef, inst.ResolvedBlackboard, inst.EffectiveDefinition);
            inst.Seed = (seedOverride != 0u) ? seedOverride : inst.EffectiveDefinition.Seed;
            inst.Playing = true;
            inst.IsPooledTransient = true;
            inst.Priority = priority;
            inst.OffscreenPolicy = inst.EffectiveDefinition.OffscreenPolicy;
            if (!inst.EffectiveDefinition.Emitters.empty()) {
                inst.RequestedRoute = inst.EffectiveDefinition.Emitters.front().RequestedRoute;
            }
            inst.EffectiveRoute = VFXExecutionRoute::CPU;
            inst.LastWorldPosition = worldPos;
            inst.LastWorldRotation = worldRot;
            inst.LastWorldScale = worldScale;
            inst.Emitters.reserve(inst.EffectiveDefinition.Emitters.size());
            for (const auto& ed : inst.EffectiveDefinition.Emitters) {
                VFXRuntimeEmitterStack stack;
                stack.SetDefinition(ed);
                inst.Emitters.push_back(std::move(stack));
            }
            for (size_t idx = 0; idx < inst.Emitters.size(); ++idx) {
                inst.Emitters[idx].Initialize(inst.Seed);
                if (inst.Emitters[idx].System) {
                    inst.Emitters[idx].System->SetEmitterIndex(static_cast<uint32_t>(idx));
                }
                ResetGpuStackState(inst.Emitters[idx]);
            }
            ResolveInstanceRoutes(inst, m_GpuSimulationAvailable, m_AllowAutoGpuRoute, m_AutoGpuMinMaxParticles);
            inst.PhysicsBindingsDirty = true;
            BindPhysicsSceneToInstance(inst, physicsScene);
            UpdateInstanceWorldBounds(inst);
            inst.Transport.NotifyExternalReset(VFXPlaybackState::Playing);
            PrewarmInstance(inst, physicsScene);
        }

        m_Telemetry.DroppedInstances = m_TransientPool.GetDroppedAdmissions();
        m_Telemetry.EvictedInstances = m_TransientPool.GetEvictedCount();
        m_Telemetry.PooledIdleInstances = m_TransientPool.GetIdleCount();
        return extHandle;
    }

    VFXInstanceHandle SceneVFXSystem::SpawnTransientEffectByAsset(UUID assetUUID,
                                                                    const std::string& assetPath,
                                                                    const glm::vec3& worldPos,
                                                                    const glm::quat& worldRot,
                                                                    const glm::vec3& worldScale,
                                                                    int32_t priority,
                                                                    uint32_t seedOverride,
                                                                    PhysicsScene* physicsScene) {
        std::vector<VFXDiagnostic> diags;
        auto record = GetResourceCache().Acquire(assetUUID, assetPath, &diags);
        if (!record) return {};
        return SpawnTransientEffect(record->Definition, record, worldPos, worldRot, worldScale,
                                    priority, seedOverride, physicsScene, static_cast<uint64_t>(record->AssetUUID));
    }

    bool SceneVFXSystem::ReleaseTransientEffect(VFXInstanceHandle handle) {
        if (!handle.IsValid() || (handle.Slot & kTransientSlotMask) == 0u) {
            return false;
        }
        const VFXInstanceHandle rawHandle{ handle.Slot & ~kTransientSlotMask, handle.Generation };
        if (!m_TransientPool.Release(rawHandle)) {
            return false;
        }
        if (rawHandle.Slot < m_TransientInstances.size()) {
            auto& inst = m_TransientInstances[rawHandle.Slot];
            if (inst.Handle == handle) {
                m_HistoricalDroppedSpawns += inst.Stats.DroppedSpawns;
                m_HistoricalDroppedEvents += inst.Stats.DroppedEvents;
                for (auto& s : inst.Emitters) {
                    if (s.System) {
                        m_HistoricalDroppedSpawns += s.System->GetDroppedSpawnCount();
                        m_HistoricalDroppedEvents += s.System->GetDroppedEventCount();
                        s.System->Reset();
                    }
                    s.RibbonBuilder.Reset();
                    s.BeamBuilder.Reset();
                }
                inst.Stats = {};
                inst.Handle = {};
                inst.Playing = false;
            }
        }
        m_Telemetry.PooledIdleInstances = m_TransientPool.GetIdleCount();
        return true;
    }

    uint32_t SceneVFXSystem::TriggerTerrainDeformDebrisBurst(
        const glm::vec3& worldPos,
        float radiusMeters,
        float depthMagnitude,
        float scorchOrMudFactor,
        PhysicsScene* physicsScene) {
        auto* inst = GetInstance(m_TerrainDebrisPoolHandle);
        if (!inst || inst->Emitters.empty()) {
            ParticleEffectDefinition def;
            def.Name = "M49_TerrainDebrisPool";
            def.SchemaVersion = 3u;
            def.Looping = true;
            def.Duration = 60.0f;
            def.SignificancePolicy = VFXSignificancePolicy::Cosmetic;
            def.OffscreenPolicy = VFXOffscreenPolicy::SleepAfterDrain;

            EmitterDefinition em;
            em.Id = GenerateUniqueEmitterId("terrain_debris");
            em.Name = "TerrainDebrisDirt";
            em.Enabled = true;
            em.TriggerOnly = false;
            em.RequestedRoute = VFXExecutionRoute::CPU;
            em.Config = ParticleEmitterConfig::CreateDustTrail();
            em.Config.Name = "TerrainDebrisDirt";
            em.Config.EmissionRate = 0.0f;
            em.Config.BurstCount = 0u;
            em.Config.BurstInterval = 0.0f;
            em.Config.MaxParticles = 1024u;
            em.Config.Looping = true;
            em.Config.PlayOnAwake = true;
            em.Config.Lifetime = { 0.55f, 1.35f };
            em.Config.InitialSpeed = { 3.5f + radiusMeters * 0.6f, 10.5f + radiusMeters * 1.4f };
            em.Config.GravityModifier = 1.0f;
            em.Config.Drag = 0.45f;
            em.Config.StartSize = { 0.10f, std::clamp(0.20f + radiusMeters * 0.04f, 0.20f, 0.55f) };
            em.Config.EndSize = { 0.25f, 0.70f };
            em.Config.StartColor = glm::mix(glm::vec4(0.24f, 0.17f, 0.11f, 1.0f),
                                            glm::vec4(0.10f, 0.08f, 0.07f, 1.0f),
                                            std::clamp(scorchOrMudFactor, 0.0f, 1.0f));
            em.Config.SimulationSpace = ParticleSimulationSpace::World;
            em.Config.Shape.Type = ParticleEmitterShapeType::Hemisphere;
            em.Config.Shape.Radius = std::clamp(radiusMeters * 0.5f, 0.25f, 8.0f);
            def.Emitters.push_back(std::move(em));

            m_TerrainDebrisPoolHandle = SpawnTransientEffect(
                def, nullptr, worldPos, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f),
                10, 1337u, physicsScene, 0ull);
            inst = GetInstance(m_TerrainDebrisPoolHandle);
            if (!inst || inst->Emitters.empty()) {
                return 0u;
            }
        }

        inst->LastWorldPosition = worldPos;
        const float energy = std::clamp(radiusMeters, 0.5f, 16.0f) * 6.0f + std::clamp(depthMagnitude, 0.0f, 6.0f) * 16.0f;
        const uint32_t burstCount = std::clamp(static_cast<uint32_t>(std::lround(energy)), 12u, 96u);
        EmitBurst(m_TerrainDebrisPoolHandle, burstCount, worldPos, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        UpdateInstanceWorldBounds(*inst);
        return burstCount;
    }

} // namespace Kite
