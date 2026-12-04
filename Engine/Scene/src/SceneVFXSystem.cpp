#include <Kite/SceneVFXSystem.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/CharacterController.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Scene.hpp>
#include <Kite/WindField.hpp>
#include <Kite/VFXHashPRNG.hpp>
#include <Kite/VFXProgramIR.hpp>
#include <Kite/VFXRoutePolicy.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <tuple>

namespace Kite {

    static constexpr uint32_t kTransientSlotMask = 0x80000000u;

    namespace {
        glm::vec3 SafeDecomposeScale(const glm::mat4& m) {
            return {
                glm::length(glm::vec3(m[0])),
                glm::length(glm::vec3(m[1])),
                glm::length(glm::vec3(m[2]))
            };
        }

        glm::quat SafeDecomposeRotation(const glm::mat4& m, const glm::vec3& scale) {
            auto axes = glm::mat3(m);
            for (int a = 0; a < 3; ++a) {
                axes[a] /= std::max(scale[a], 0.0001f);
            }
            return glm::normalize(glm::quat_cast(axes));
        }

        uint64_t MakeGpuPoolKey(VFXInstanceHandle handle, uint32_t emitterIndex) {
            return (static_cast<uint64_t>(handle.Slot) << 32u) |
                   (static_cast<uint64_t>(handle.Generation & 0xFFFFu) << 16u) |
                   static_cast<uint64_t>(emitterIndex & 0xFFFFu);
        }

        void ResolveInstanceRoutes(VFXRuntimeInstance& inst,
                                   bool gpuAvailable,
                                   bool allowAutoGpu,
                                   uint32_t autoMinMaxParticles) {
            inst.RuntimeDiagnostics.clear();
            inst.FallbackOrFailureReason.clear();
            bool anyGpu = false;
            std::string firstFallback;

            for (size_t idx = 0; idx < inst.Emitters.size(); ++idx) {
                auto& stack = inst.Emitters[idx];
                VFXRouteContext ctx{};
                ctx.GpuSimulationAvailable = gpuAvailable;
                ctx.AllowAutoToGpu = allowAutoGpu;
                ctx.AutoGpuMinMaxParticles = autoMinMaxParticles;

                const EmitterDefinition ed = stack.GetDefinition();
                const VFXRouteResolution res = VFXRoutePolicy::ResolveEmitter(ed, &inst.EffectiveDefinition, ctx);
                stack.ResolvedRoute = res.ResolvedRoute;
                stack.RouteFallbackUsed = res.FallbackUsed;
                stack.RouteDiagnosticCode = res.DiagnosticCode;
                stack.RouteDiagnosticReason = res.DiagnosticReason;

                if (stack.ResolvedRoute == VFXExecutionRoute::GPU) {
                    stack.GpuPoolKey = MakeGpuPoolKey(inst.Handle, static_cast<uint32_t>(idx));
                    stack.GpuPoolCapacity = VFXRoutePolicy::ComputeGpuPoolCapacity(stack.Config.MaxParticles);
                    if (stack.VisualGraph.HasCustomExpressions()) {
                        VFXCompiledEmitterIR ir;
                        std::vector<VFXGraphDiagnostic> irDiags;
                        if (VFXEffectCompiler::CompileEmitter(
                                inst.EffectiveDefinition, ed, inst.EffectiveDefinition.ComputeSemanticHash(), ir, irDiags) &&
                            ir.Valid && ir.UsesCustomShader) {
                            stack.GpuCustomShaderKey = ir.StructuralHash;
                        } else {
                            stack.GpuCustomShaderKey = 0ull;
                        }
                    } else {
                        stack.GpuCustomShaderKey = 0ull;
                    }
                    if (stack.Enabled) {
                        anyGpu = true;
                    }
                } else {
                    stack.GpuPoolKey = 0ull;
                    stack.GpuCustomShaderKey = 0ull;
                    stack.GpuPoolCapacity = 0u;
                }

                if (res.FallbackUsed && !res.DiagnosticReason.empty()) {
                    if (firstFallback.empty()) {
                        firstFallback = res.DiagnosticReason;
                    }
                    inst.RuntimeDiagnostics.push_back({
                        VFXDiagnosticSeverity::Warning,
                        res.DiagnosticCode,
                        stack.Id,
                        res.DiagnosticReason
                    });
                }
            }

            inst.EffectiveRoute = anyGpu ? VFXExecutionRoute::GPU : VFXExecutionRoute::CPU;
            inst.FallbackOrFailureReason = firstFallback;
        }

        void ResetGpuStackState(VFXRuntimeEmitterStack& stack) {
            stack.GpuSimulationTime = 0.0f;
            stack.GpuCycleTime = 0.0f;
            stack.GpuPendingDeltaTime = 0.0f;
            stack.GpuEmissionAccumulator = 0.0f;
            stack.GpuPendingSpawns = 0u;
            stack.GpuResetPending = true;
            stack.GpuLogicalTickID += 1ull;
            stack.GpuBridgePositionsAndScales.clear();
            stack.GpuBridgeVelocitiesAndSalts.clear();
            stack.GpuBridgeColors.clear();
            for (auto& burst : stack.Config.Bursts) {
                burst.Reset();
            }
        }

        void ApplyMaterialOverrides(std::vector<VFXRuntimeEmitterStack>& emitters,
                                    const VFXMaterialOverrides& overrides) {
            if (overrides.empty()) return;
            for (const auto& ov : overrides) {
                for (auto& stack : emitters) {
                    if (ov.EmitterId.empty() || stack.Id == ov.EmitterId) {
                        if (!ov.MaterialPath.empty()) {
                            stack.Resources.MaterialPath = ov.MaterialPath;
                            stack.Config.MaterialPath = ov.MaterialPath;
                        }
                        if (ov.MaterialAssetUUID != 0) {
                            stack.Config.MaterialAsset = ov.MaterialAssetUUID;
                        }
                    }
                }
            }
        }
    } // namespace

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

    void SceneVFXSystem::DispatchEffectEvents(std::vector<VFXRuntimeEmitterStack>& stacks,
                                              uint32_t maxEventsPerTick,
                                              uint32_t maxSpawnsPerTick,
                                              uint64_t* outDroppedEvents,
                                              uint64_t* outDroppedSpawns,
                                              uint64_t* outEventsDispatched) {
        uint32_t eventsLeft = maxEventsPerTick;
        uint32_t spawnsLeft = maxSpawnsPerTick;
        uint64_t droppedEvents = 0;
        uint64_t droppedSpawns = 0;
        uint64_t eventsDispatched = 0;
        for (int generation = 0; generation < 4; ++generation) {
            thread_local std::vector<ParticleEvent> events;
            events.clear();
            for (auto& stack : stacks) {
                if (stack.System) {
                    stack.System->DrainEvents(events);
                }
            }
            if (events.empty()) break;

            std::sort(events.begin(), events.end(), [](const ParticleEvent& a, const ParticleEvent& b) {
                return std::tie(a.SourceEmitterIndex, a.SourceParticleUID, a.EventSeq) <
                       std::tie(b.SourceEmitterIndex, b.SourceParticleUID, b.EventSeq);
            });

            for (size_t idx = 0; idx < events.size(); ++idx) {
                const auto& event = events[idx];
                if (!eventsLeft || !spawnsLeft) {
                    droppedEvents += static_cast<uint64_t>(events.size() - idx);
                    break;
                }
                --eventsLeft;
                ++eventsDispatched;
                auto target = std::find_if(stacks.begin(), stacks.end(), [&](const auto& s) {
                    return s.Id == event.TargetEmitterName;
                });
                if (target == stacks.end()) {
                    target = std::find_if(stacks.begin(), stacks.end(), [&](const auto& s) {
                        return s.Name == event.TargetEmitterName;
                    });
                }
                if (target == stacks.end() || !target->Enabled || (!target->System && target->ResolvedRoute != VFXExecutionRoute::GPU)) continue;
                const auto count = std::min({event.Count, spawnsLeft, 200u});
                if (event.Count > count) {
                    droppedSpawns += static_cast<uint64_t>(event.Count - count);
                }
                if (target->ResolvedRoute == VFXExecutionRoute::GPU) {
                    const glm::vec3 inheritVel = event.InheritVelocity
                        ? (event.WorldVelocity * event.VelocityInheritScale)
                        : glm::vec3(0.0f);
                    const glm::vec4 bridgeColor = event.InheritColor ? event.Color : glm::vec4(1.0f);
                    for (uint32_t ci = 0u; ci < count; ++ci) {
                        target->GpuBridgePositionsAndScales.push_back(glm::vec4(event.WorldPosition, 1.0f));
                        const uint32_t salt = static_cast<uint32_t>(target->GpuBridgePositionsAndScales.size()) + ci * 17u;
                        float saltBits = 0.0f;
                        std::memcpy(&saltBits, &salt, sizeof(uint32_t));
                        target->GpuBridgeVelocitiesAndSalts.push_back(glm::vec4(inheritVel, saltBits));
                        target->GpuBridgeColors.push_back(bridgeColor);
                    }
                    spawnsLeft -= count;
                    continue;
                }
                target->System->SpawnInherited(event.WorldPosition,
                                               event.WorldVelocity,
                                               event.Color,
                                               event.InheritColor,
                                               event.InheritVelocity,
                                               count,
                                               event.VelocityInheritScale);
                spawnsLeft -= count;
            }
            if (!eventsLeft || !spawnsLeft) {
                break;
            }
        }
        for (auto& stack : stacks) {
            if (stack.System) {
                droppedEvents += static_cast<uint64_t>(stack.System->GetEventQueue().size());
                stack.System->ClearEventQueue();
            }
        }
        if (outDroppedEvents) *outDroppedEvents += droppedEvents;
        if (outDroppedSpawns) *outDroppedSpawns += droppedSpawns;
        if (outEventsDispatched) *outEventsDispatched += eventsDispatched;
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

    VFXTransportHooks SceneVFXSystem::MakeTransportHooks(VFXRuntimeInstance& inst, PhysicsScene* physicsScene) {
        VFXTransportHooks hooks;
        hooks.StepFixed = [this, &inst, physicsScene](float dt, bool suppressExternalCallbacks) {
            StepInstance(inst, dt, physicsScene, suppressExternalCallbacks);
        };
        hooks.Reset = [this, &inst]() {
            for (auto& stack : inst.Emitters) {
                if (stack.System) {
                    stack.System->Reset();
                    stack.ObservedTeleportCount = stack.System->GetTeleportCutCount();
                }
                stack.RibbonBuilder.Reset();
                ResetGpuStackState(stack);
            }
        };
        hooks.SetEmitting = [this, &inst](bool emitting) {
            for (auto& stack : inst.Emitters) {
                if (stack.System) {
                    stack.System->SetEmitting(emitting && stack.Enabled && !stack.TriggerOnly);
                }
            }
        };
        hooks.Prewarm = [this, &inst, physicsScene]() {
            PrewarmInstance(inst, physicsScene);
        };
        return hooks;
    }

    void SceneVFXSystem::PrewarmInstance(VFXRuntimeInstance& inst, PhysicsScene* physicsScene) {
        const float fixedStep = static_cast<float>(std::max(inst.Transport.GetFixedStepSeconds(), 1e-4));
        for (auto& stack : inst.Emitters) {
            if (stack.System && stack.Enabled && !stack.TriggerOnly && stack.Config.PlayOnAwake &&
                stack.Config.PrewarmTime > 0.0f) {
                const auto t = stack.GetWorldTransform(inst.LastWorldPosition, inst.LastWorldRotation, inst.LastWorldScale);
                stack.System->SetEmitterTransform(t.Translation, t.Rotation, t.Scale);
                stack.System->Prewarm(stack.Config.PrewarmTime, fixedStep);
            }
        }
        if (inst.EffectiveDefinition.WarmStartSeconds > 0.0f) {
            const float warmSec = std::clamp(inst.EffectiveDefinition.WarmStartSeconds, 0.0f, 10.0f);
            const uint32_t warmTicks = std::min<uint32_t>(
                600u, static_cast<uint32_t>(std::ceil(static_cast<double>(warmSec) / static_cast<double>(fixedStep))));
            for (uint32_t i = 0; i < warmTicks; ++i) {
                StepInstance(inst, fixedStep, physicsScene, /*suppressExternalCallbacks=*/true);
            }
            for (auto& stack : inst.Emitters) {
                if (stack.System) {
                    stack.System->ClearEventQueue();
                }
            }
        }
    }

    void SceneVFXSystem::Play(VFXInstanceHandle handle) {
        auto* inst = GetInstance(handle);
        if (!inst) return;
        inst->Playing = true;
        inst->Transport.Play(MakeTransportHooks(*inst, nullptr));
    }

    void SceneVFXSystem::Pause(VFXInstanceHandle handle) {
        auto* inst = GetInstance(handle);
        if (!inst) return;
        inst->Playing = false;
        inst->Transport.Pause();
    }

    void SceneVFXSystem::Resume(VFXInstanceHandle handle) {
        auto* inst = GetInstance(handle);
        if (!inst) return;
        inst->Playing = true;
        inst->Transport.Resume(MakeTransportHooks(*inst, nullptr));
    }

    void SceneVFXSystem::Stop(VFXInstanceHandle handle) {
        auto* inst = GetInstance(handle);
        if (!inst) return;
        inst->Playing = false;
        inst->Transport.StopEmitting(MakeTransportHooks(*inst, nullptr));
    }

    void SceneVFXSystem::StopEmitting(VFXInstanceHandle handle) {
        auto* inst = GetInstance(handle);
        if (!inst) return;
        inst->Playing = true; // Keep draining existing particles without spawning new ones.
        inst->Transport.StopEmitting(MakeTransportHooks(*inst, nullptr));
    }

    void SceneVFXSystem::StopAndClear(VFXInstanceHandle handle) {
        auto* inst = GetInstance(handle);
        if (!inst) return;
        inst->Playing = false;
        inst->Transport.StopAndClear(MakeTransportHooks(*inst, nullptr));
    }

    void SceneVFXSystem::Restart(VFXInstanceHandle handle, PhysicsScene* physicsScene) {
        auto* inst = GetInstance(handle);
        if (!inst) return;
        inst->Playing = true;
        inst->Transport.Restart(MakeTransportHooks(*inst, physicsScene));
    }

    void SceneVFXSystem::Reset(VFXInstanceHandle handle) {
        auto* inst = GetInstance(handle);
        if (!inst) return;
        for (auto& stack : inst->Emitters) {
            if (stack.System) {
                stack.System->Reset();
                stack.ObservedTeleportCount = stack.System->GetTeleportCutCount();
            }
            stack.RibbonBuilder.Reset();
            ResetGpuStackState(stack);
        }
        inst->Transport.NotifyExternalReset(inst->Playing ? VFXPlaybackState::Playing : VFXPlaybackState::Stopped);
    }

    void SceneVFXSystem::Seek(VFXInstanceHandle handle, float targetTimeSeconds, PhysicsScene* physicsScene) {
        auto* inst = GetInstance(handle);
        if (!inst) return;
        inst->Transport.Seek(targetTimeSeconds, MakeTransportHooks(*inst, physicsScene));
    }

    uint32_t SceneVFXSystem::PumpSeek(VFXInstanceHandle handle, PhysicsScene* physicsScene) {
        auto* inst = GetInstance(handle);
        if (!inst) return 0u;
        return inst->Transport.Pump(0.0f, MakeTransportHooks(*inst, physicsScene));
    }

    bool SceneVFXSystem::IsSeekPending(VFXInstanceHandle handle) const {
        const auto* inst = GetInstance(handle);
        return inst ? inst->Transport.IsSeekPending() : false;
    }

    VFXPlaybackState SceneVFXSystem::GetPlaybackState(VFXInstanceHandle handle) const {
        const auto* inst = GetInstance(handle);
        return inst ? inst->Transport.GetState() : VFXPlaybackState::Stopped;
    }

    uint64_t SceneVFXSystem::GetSimulationTick(VFXInstanceHandle handle) const {
        const auto* inst = GetInstance(handle);
        return inst ? inst->Transport.GetCurrentTick() : 0ull;
    }

    void SceneVFXSystem::NotifyTeleportCut(VFXInstanceHandle handle) {
        auto* inst = GetInstance(handle);
        if (!inst) return;
        for (auto& stack : inst->Emitters) {
            if (stack.System) {
                stack.System->NotifyTeleportCut();
            }
            stack.RibbonBuilder.NotifyTeleportCut();
        }
    }

    void SceneVFXSystem::EmitBurst(VFXInstanceHandle handle,
                                   uint32_t count,
                                   const glm::vec3& worldPos,
                                   const glm::quat& worldRot) {
        auto* inst = GetInstance(handle);
        if (!inst || inst->Emitters.empty()) return;
        auto& stack = inst->Emitters[0];
        if (stack.ResolvedRoute == VFXExecutionRoute::GPU) {
            const uint32_t room = (stack.GpuPoolCapacity > stack.GpuPendingSpawns)
                ? (stack.GpuPoolCapacity - stack.GpuPendingSpawns)
                : 0u;
            stack.GpuPendingSpawns += std::min(count, room);
            return;
        }
        if (stack.System) {
            stack.System->EmitBurst(count, worldPos, worldRot);
        }
    }

    void SceneVFXSystem::AcknowledgeGpuSimulatedTick(uint64_t poolKey, uint64_t logicalTickID) {
        if (poolKey == 0ull || logicalTickID == 0ull) return;
        auto scan = [&](std::vector<VFXRuntimeInstance>& list) {
            for (auto& inst : list) {
                if (!inst.Handle.IsValid()) continue;
                for (auto& stack : inst.Emitters) {
                    if (stack.ResolvedRoute == VFXExecutionRoute::GPU &&
                        stack.GpuPoolKey == poolKey &&
                        stack.GpuLogicalTickID == logicalTickID) {
                        stack.GpuPendingDeltaTime = 0.0f;
                        stack.GpuPendingSpawns = 0u;
                        stack.GpuResetPending = false;
                        stack.GpuConsumedTickID = logicalTickID;
                        stack.GpuBridgePositionsAndScales.clear();
                        stack.GpuBridgeVelocitiesAndSalts.clear();
                        stack.GpuBridgeColors.clear();
                    }
                }
            }
        };
        scan(m_Instances);
        scan(m_TransientInstances);
    }

    void SceneVFXSystem::PublishGpuTelemetry(const std::vector<VFXGpuAsyncPoolTelemetry>& pools,
                                             double gpuSimUs,
                                             double gpuSortUs,
                                             double gpuRenderUs) {
        m_LatestGpuSimUs = gpuSimUs;
        m_LatestGpuSortUs = gpuSortUs;
        m_LatestGpuRenderUs = gpuRenderUs;
        for (const auto& p : pools) {
            if (p.PoolKey != 0ull) {
                m_GpuPoolAsyncStats[p.PoolKey] = p;
            }
        }

        uint32_t gpuAlive = 0u;
        uint64_t gpuBytes = 0ull;
        bool anyGpu = false;
        auto addList = [&](const std::vector<VFXRuntimeInstance>& list) {
            for (const auto& inst : list) {
                if (!inst.Handle.IsValid()) continue;
                for (const auto& s : inst.Emitters) {
                    if (s.ResolvedRoute == VFXExecutionRoute::GPU && s.GpuPoolKey != 0ull) {
                        anyGpu = true;
                        if (const auto it = m_GpuPoolAsyncStats.find(s.GpuPoolKey);
                            it != m_GpuPoolAsyncStats.end()) {
                            gpuAlive += it->second.AliveCount;
                            gpuBytes += it->second.GpuPoolBytes;
                        }
                    }
                }
            }
        };
        addList(m_Instances);
        addList(m_TransientInstances);

        uint32_t cpuAlive = 0u;
        auto addCpu = [&](const std::vector<VFXRuntimeInstance>& list) {
            for (const auto& inst : list) {
                if (!inst.Handle.IsValid()) continue;
                for (const auto& s : inst.Emitters) {
                    if (s.ResolvedRoute != VFXExecutionRoute::GPU && s.System) {
                        cpuAlive += s.System->GetActiveParticleCount();
                    }
                }
            }
        };
        addCpu(m_Instances);
        addCpu(m_TransientInstances);

        m_Telemetry.AliveParticles = cpuAlive + gpuAlive;
        m_Telemetry.GpuPoolBytes = gpuBytes;
        m_Telemetry.GpuSimMicroseconds = gpuSimUs;
        m_Telemetry.GpuSortMicroseconds = gpuSortUs;
        m_Telemetry.GpuRenderMicroseconds = gpuRenderUs;
        if (anyGpu) {
            m_Telemetry.EffectiveRoute = VFXExecutionRoute::GPU;
        }
    }

    void SceneVFXSystem::UpdateInstanceWorldBounds(VFXRuntimeInstance& inst) {
        const auto localB = VFXBounds::ComputeConservativeLocalBounds(inst.EffectiveDefinition);
        if (!localB.Valid) {
            inst.WorldBoundsMin = inst.LastWorldPosition - glm::vec3(2.0f);
            inst.WorldBoundsMax = inst.LastWorldPosition + glm::vec3(2.0f);
            return;
        }
        const auto worldB = VFXBounds::TransformAABBToWorld(
            localB.Min, localB.Max, inst.LastWorldPosition, inst.LastWorldRotation, inst.LastWorldScale);
        if (worldB.Valid) {
            inst.WorldBoundsMin = worldB.Min;
            inst.WorldBoundsMax = worldB.Max;
        } else {
            inst.WorldBoundsMin = inst.LastWorldPosition - glm::vec3(2.0f);
            inst.WorldBoundsMax = inst.LastWorldPosition + glm::vec3(2.0f);
        }
    }

    void SceneVFXSystem::StepInstance(VFXRuntimeInstance& inst,
                                      float dt,
                                      PhysicsScene* physicsScene,
                                      bool suppressExternalCallbacks,
                                      const SceneData* scene,
                                      uint32_t* sceneQueryBudgetRemaining,
                                      uint32_t* sceneSpawnBudgetRemaining,
                                      uint32_t* sceneEventBudgetRemaining) {
        BindPhysicsSceneToInstance(inst, physicsScene, scene);
        UpdateInstanceWorldBounds(inst);
        for (size_t idx = 0; idx < inst.Emitters.size(); ++idx) {
            auto& stack = inst.Emitters[idx];
            if (stack.System) {
                const auto t = stack.GetWorldTransform(inst.LastWorldPosition, inst.LastWorldRotation, inst.LastWorldScale);
                stack.System->SetEmitterTransform(t.Translation, t.Rotation, t.Scale);
                stack.System->SetSuppressExternalCallbacks(suppressExternalCallbacks);
                stack.System->SetEmitterIndex(static_cast<uint32_t>(idx));
                stack.System->SetCollisionQueryBudget(sceneQueryBudgetRemaining, &m_DroppedCollisionQueries);
                stack.System->SetSceneSpawnBudget(sceneSpawnBudgetRemaining, &m_SceneDroppedSpawns);
            }
        }
        uint64_t instSpawnedThisTick = 0u;
        uint64_t instQueriesThisTick = 0u;
        for (auto& stack : inst.Emitters) {
            if (stack.Enabled && stack.ResolvedRoute == VFXExecutionRoute::GPU) {
                const float effectiveEmitScale = stack.System ? stack.System->GetEmissionScale() : 1.0f;
                stack.GpuSimulationTime += dt;
                stack.GpuCycleTime += dt;
                stack.GpuPendingDeltaTime += dt;
                stack.GpuLogicalTickID += 1ull;

                const float duration = std::max(0.01f, stack.Config.Duration);
                const bool delayElapsed = (stack.GpuSimulationTime >= stack.Config.StartDelay);
                const float emitAge = std::max(0.0f, stack.GpuSimulationTime - stack.Config.StartDelay);
                const bool activeTimeWindow = delayElapsed && (stack.Config.Looping || emitAge <= duration);
                const bool canEmit = !stack.TriggerOnly &&
                                     stack.Config.Modules.Emission &&
                                     (!stack.System || stack.System->IsEmitting()) &&
                                     activeTimeWindow;

                uint32_t spawnsThisTick = 0u;
                if (canEmit && effectiveEmitScale > 0.0f) {
                    stack.GpuEmissionAccumulator +=
                        std::max(0.0f, stack.Config.EmissionRate) * effectiveEmitScale * dt;
                    const uint32_t rateCount = static_cast<uint32_t>(std::floor(stack.GpuEmissionAccumulator));
                    stack.GpuEmissionAccumulator -= static_cast<float>(rateCount);
                    spawnsThisTick += rateCount;

                    for (auto& burst : stack.Config.Bursts) {
                        while ((burst.Cycles == 0u || burst.CompletedCycles < burst.Cycles) &&
                               emitAge + 1e-5f >= burst.NextTriggerTime) {
                            uint32_t bCount = (burst.MinCount >= burst.MaxCount)
                                ? burst.MinCount
                                : ((burst.MinCount + burst.MaxCount) / 2u);
                            if (effectiveEmitScale < 1.0f) {
                                bCount = static_cast<uint32_t>(
                                    std::round(static_cast<float>(bCount) * effectiveEmitScale));
                            }
                            spawnsThisTick += bCount;
                            ++burst.CompletedCycles;
                            if (burst.Interval > 0.0f) {
                                burst.NextTriggerTime += burst.Interval;
                            } else {
                                break;
                            }
                        }
                    }
                }
                const uint32_t headroom = (stack.GpuPoolCapacity > stack.GpuPendingSpawns)
                    ? (stack.GpuPoolCapacity - stack.GpuPendingSpawns)
                    : 0u;
                const uint32_t accepted = std::min(spawnsThisTick, headroom);
                stack.GpuPendingSpawns += accepted;
                instSpawnedThisTick += accepted;
                continue;
            }
            if (stack.Enabled && stack.System) {
                const auto t = stack.GetWorldTransform(inst.LastWorldPosition, inst.LastWorldRotation, inst.LastWorldScale);
                struct WindSamplerContext {
                    const WindField* Field = nullptr;
                    double SimTime = 0.0;
                } windCtx;
                struct WindSamplerGuard {
                    ParticleSystem* System = nullptr;
                    ~WindSamplerGuard() {
                        if (System) {
                            System->SetSceneWindSampler({});
                        }
                    }
                } windGuard;
                if (stack.System->GetConfig().FollowSceneWind && scene) {
                    if (const Scene* runtimeScene = scene->GetRuntimeScene()) {
                        windCtx.Field = &runtimeScene->GetWindField();
                        windCtx.SimTime = runtimeScene->GetDeterministicSimTimeSeconds();
                        SceneWindSampler sampler{};
                        sampler.User = &windCtx;
                        sampler.SampleFn = [](void* user, const glm::vec3& worldPos) -> glm::vec3 {
                            const auto* ctx = static_cast<const WindSamplerContext*>(user);
                            return (ctx && ctx->Field) ? ctx->Field->Sample(worldPos, ctx->SimTime).Velocity : glm::vec3(0.0f);
                        };
                        stack.System->SetSceneWindSampler(sampler);
                        windGuard.System = stack.System.get();
                    }
                }
                const uint64_t droppedBefore = stack.System->GetDroppedCollisionQueryCount();
                stack.System->Update(dt, t.Translation, t.Rotation, t.Scale);
                const uint64_t droppedAfter = stack.System->GetDroppedCollisionQueryCount();
                if (droppedAfter > droppedBefore) {
                    inst.Stats.DroppedCollisionQueries += (droppedAfter - droppedBefore);
                }
                instSpawnedThisTick += stack.System->GetSpawnedThisTick();
                instQueriesThisTick += stack.System->GetCollisionQueriesUsedThisTick();
                const uint64_t currentTp = stack.System->GetTeleportCutCount();
                const bool tpCut = (currentTp != stack.ObservedTeleportCount);
                stack.ObservedTeleportCount = currentTp;
                if (stack.OutputKind == VFXOutputKind::Ribbon) {
                    const glm::mat4 localToWorld =
                        glm::translate(glm::mat4(1.0f), t.Translation) *
                        glm::mat4_cast(t.Rotation) *
                        glm::scale(glm::mat4(1.0f), t.Scale);
                    stack.RibbonBuilder.Update(
                        stack.System->GetPool(), stack.Config, inst.Handle.Generation, dt, tpCut, localToWorld);
                }
            }
        }
        for (auto& stack : inst.Emitters) {
            if (stack.System) {
                stack.System->SetSuppressExternalCallbacks(false);
                stack.System->SetCollisionQueryBudget(nullptr, nullptr);
                stack.System->SetSceneSpawnBudget(nullptr, nullptr);
            }
        }
        const uint32_t maxEv = sceneEventBudgetRemaining ? *sceneEventBudgetRemaining : 500u;
        const uint32_t maxSp = sceneSpawnBudgetRemaining ? std::min(*sceneSpawnBudgetRemaining, 2000u) : 2000u;
        uint64_t droppedEv = 0;
        uint64_t droppedSpawns = 0;
        uint64_t dispatchedEv = 0;
        DispatchEffectEvents(inst.Emitters, maxEv, maxSp, &droppedEv, &droppedSpawns, &dispatchedEv);
        if (sceneEventBudgetRemaining) {
            *sceneEventBudgetRemaining = (*sceneEventBudgetRemaining > dispatchedEv)
                ? static_cast<uint32_t>(*sceneEventBudgetRemaining - dispatchedEv)
                : 0u;
        }
        inst.Stats.DroppedEvents += droppedEv;
        inst.Stats.DroppedSpawns += droppedSpawns;
        inst.SpawnedThisTick = instSpawnedThisTick;
        inst.CollisionQueriesUsedThisTick = instQueriesThisTick;
        inst.EventsDispatchedThisTick = dispatchedEv;
        inst.HasSteppedOnce = true;
    }

    void SceneVFXSystem::UpdateSingleInstance(VFXInstanceHandle handle,
                                              float dt,
                                              const glm::vec3& worldPos,
                                              const glm::quat& worldRot,
                                              const glm::vec3& worldScale) {
        auto* inst = GetInstance(handle);
        if (!inst || !inst->Playing) return;
        inst->LastWorldPosition = worldPos;
        inst->LastWorldRotation = worldRot;
        inst->LastWorldScale = worldScale;
        StepInstance(*inst, dt, nullptr);
    }

    void SceneVFXSystem::OnRuntimeStart(SceneData& scene, PhysicsScene* physicsScene) {
        auto& registry = scene.GetRegistry();

        for (auto entityID : registry.view<CharacterVFXComponent>()) {
            auto& cvfx = registry.get<CharacterVFXComponent>(entityID);
            cvfx.Driver.Init(cvfx.Config);
            EnsureCharacterInstances(scene, entityID, physicsScene);
        }

        for (auto entityID : registry.view<VFXComponent>()) {
            RebuildInstance(scene, entityID, physicsScene);
        }
    }

    void SceneVFXSystem::OnRuntimeStop(SceneData& scene) {
        auto& registry = scene.GetRegistry();

        for (auto entityID : registry.view<CharacterVFXComponent>()) {
            auto& cvfx = registry.get<CharacterVFXComponent>(entityID);
            cvfx.Driver.Reset();
            DestroySlot(cvfx.FootstepHandle);
            DestroySlot(cvfx.LandingHandle);
            cvfx.FootstepHandle = {};
            cvfx.LandingHandle = {};
        }

        for (auto entityID : registry.view<VFXComponent>()) {
            auto& comp = registry.get<VFXComponent>(entityID);
            DestroySlot(comp.RuntimeHandle);
            comp.RuntimeHandle = {};
            comp.RuntimePlaying = false;
        }
        m_TransientInstances.clear();
        m_TransientPool.Clear();
    }

    void SceneVFXSystem::Clear() {
        m_Instances.clear();
        m_FreeSlots.clear();
        m_TransientInstances.clear();
        m_TransientPool.Clear();
        m_DroppedCollisionQueries = 0;
        m_SceneDroppedSpawns = 0;
        m_HistoricalDroppedSpawns = 0;
        m_HistoricalDroppedEvents = 0;
        m_Telemetry = {};
    }

    void SceneVFXSystem::TeardownEntity(SceneData& scene, entt::entity entity) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entity)) return;

        if (registry.all_of<VFXComponent>(entity)) {
            auto& comp = registry.get<VFXComponent>(entity);
            DestroySlot(comp.RuntimeHandle);
            comp.RuntimeHandle = {};
            comp.RuntimePlaying = false;
        }
        if (registry.all_of<CharacterVFXComponent>(entity)) {
            auto& cvfx = registry.get<CharacterVFXComponent>(entity);
            DestroySlot(cvfx.FootstepHandle);
            DestroySlot(cvfx.LandingHandle);
            cvfx.FootstepHandle = {};
            cvfx.LandingHandle = {};
            cvfx.Driver.Reset();
        }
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
                }
                inst.Stats = {};
                inst.Handle = {};
                inst.Playing = false;
            }
        }
        m_Telemetry.PooledIdleInstances = m_TransientPool.GetIdleCount();
        return true;
    }

    void SceneVFXSystem::TickFixed(SceneData& scene, Timestep fixedDt, PhysicsScene* physicsScene) {
        const auto tickStart = std::chrono::steady_clock::now();
        auto& registry = scene.GetRegistry();
        const bool isRuntime = scene.IsRuntimeSimulationActive();
        const float dt = fixedDt.GetSeconds();
        if (dt <= 0.0f) return;

        m_MaxSceneCollisionQueriesPerTick = m_Budget.MaxCollisionQueriesPerTick;
        uint32_t sceneQueryBudget = m_Budget.MaxCollisionQueriesPerTick;
        const uint32_t currentAlive = GetTotalActiveParticleCount();
        const uint32_t aliveHeadroom = (m_Budget.MaxActiveParticles > currentAlive)
            ? (m_Budget.MaxActiveParticles - currentAlive)
            : 0u;
        uint32_t sceneSpawnBudget = std::min(m_Budget.MaxSpawnsPerTick, aliveHeadroom);
        uint32_t sceneEventBudget = m_Budget.MaxEventsPerTick;

        Scene* runtimeScene = scene.GetRuntimeScene();
        const bool canPublishBus = (runtimeScene != nullptr && !runtimeScene->IsPreviewScene());
        bool publishedAnyBusEvent = false;

        VFXSignificanceObserver observer{};
        if (m_HasManualObserver) {
            observer = m_ManualObserver;
        } else if (runtimeScene && runtimeScene->GetCameraDirector().HasActiveCamera()) {
            observer.Valid = true;
            observer.CameraPosition = runtimeScene->GetCameraDirector().GetActivePose().Position;
            observer.Frustum = VFXFrustumPlanes::FromViewProjection(
                runtimeScene->GetCameraDirector().GetBlendedCamera().GetViewProjectionMatrixZO(), true);
            observer.HasFrustum = true;
        }

        // 1. Step CharacterVFXComponent locomotion drivers in ascending entity order
        thread_local std::vector<entt::entity> charVfxEntities;
        charVfxEntities.clear();
        for (auto entityID : registry.view<CharacterVFXComponent>()) {
            charVfxEntities.push_back(entityID);
        }
        std::sort(charVfxEntities.begin(), charVfxEntities.end(), [](entt::entity a, entt::entity b) {
            return static_cast<uint32_t>(a) < static_cast<uint32_t>(b);
        });

        for (auto entityID : charVfxEntities) {
            if (!IsEntityActive(registry, entityID, isRuntime)) continue;
            auto& cvfx = registry.get<CharacterVFXComponent>(entityID);
            if (!cvfx.Enabled) continue;

            EnsureCharacterInstances(scene, entityID, physicsScene);

            glm::vec3 worldPos(0.0f);
            glm::quat worldRot(1.0f, 0.0f, 0.0f, 0.0f);
            glm::vec3 worldScale(1.0f);
            if (registry.all_of<TransformComponent>(entityID)) {
                const glm::mat4 worldMat = scene.GetWorldTransform(entityID);
                worldPos = glm::vec3(worldMat[3]);
                worldScale = SafeDecomposeScale(worldMat);
                worldRot = SafeDecomposeRotation(worldMat, worldScale);
            }

            if (const auto* ccc = registry.try_get<CharacterControllerComponent>(entityID)) {
                cvfx.Driver.Update(fixedDt, worldPos, worldRot, ccc->Velocity, ccc->IsGrounded,
                                   ccc->CurrentSpeed, ccc->GroundNormal);
            }

            const auto pending = cvfx.Driver.ConsumePendingEvents();
            for (const auto& ev : pending) {
                const VFXInstanceHandle target =
                    (ev.Type == CharacterVFXTriggerEvent::Kind::Footstep) ? cvfx.FootstepHandle : cvfx.LandingHandle;
                EmitBurst(target, ev.BurstCount, ev.WorldPosition, ev.WorldRotation);
            }

            if (auto* footInst = GetInstance(cvfx.FootstepHandle)) {
                footInst->LastWorldPosition = worldPos;
                footInst->LastWorldRotation = worldRot;
                footInst->LastWorldScale = worldScale;
                StepInstance(*footInst, dt, physicsScene, false, &scene, &sceneQueryBudget, &sceneSpawnBudget, &sceneEventBudget);
            }
            if (auto* landInst = GetInstance(cvfx.LandingHandle)) {
                landInst->LastWorldPosition = worldPos;
                landInst->LastWorldRotation = worldRot;
                landInst->LastWorldScale = worldScale;
                StepInstance(*landInst, dt, physicsScene, false, &scene, &sceneQueryBudget, &sceneSpawnBudget, &sceneEventBudget);
            }
        }

        // 2. Partition VFXComponent instances: AuthoritativeGameplay before Cosmetic, ascending entity order
        thread_local std::vector<entt::entity> authEntities;
        thread_local std::vector<entt::entity> cosmeticEntities;
        authEntities.clear();
        cosmeticEntities.clear();
        for (auto entityID : registry.view<VFXComponent, TransformComponent>()) {
            if (!IsEntityActive(registry, entityID, isRuntime)) continue;
            auto& comp = registry.get<VFXComponent>(entityID);
            if (!comp.Active) continue;
            if (!comp.RuntimeHandle.IsValid() && !comp.MissingAssetError) {
                EnsureInstance(scene, entityID, physicsScene);
            }
            const auto* inst = GetInstance(comp.RuntimeHandle);
            if (!inst) continue;
            if (inst->EffectiveDefinition.SignificancePolicy == VFXSignificancePolicy::AuthoritativeGameplay) {
                authEntities.push_back(entityID);
            } else {
                cosmeticEntities.push_back(entityID);
            }
        }
        auto sortById = [](entt::entity a, entt::entity b) {
            return static_cast<uint32_t>(a) < static_cast<uint32_t>(b);
        };
        std::sort(authEntities.begin(), authEntities.end(), sortById);
        std::sort(cosmeticEntities.begin(), cosmeticEntities.end(), sortById);

        auto evaluateAndStepInstance = [&](VFXRuntimeInstance& inst, bool updateTransport) {
            UpdateInstanceWorldBounds(inst);
            uint32_t curAlive = 0u;
            for (const auto& s : inst.Emitters) {
                if (s.ResolvedRoute == VFXExecutionRoute::GPU) {
                    if (s.GpuPendingSpawns > 0u || !s.GpuBridgePositionsAndScales.empty() || s.GpuLogicalTickID > 0u) {
                        curAlive += 1u;
                    }
                } else if (s.System) {
                    curAlive += s.System->GetActiveParticleCount();
                }
            }
            const VFXSignificanceDecision decision = VFXScalability::EvaluateSignificance(
                inst.EffectiveDefinition.SignificancePolicy,
                inst.OffscreenPolicy,
                inst.EffectiveDefinition.QualityScaling,
                m_Budget.QualityLevel,
                m_SignificanceThresholds,
                observer,
                inst.WorldBoundsMin,
                inst.WorldBoundsMax,
                inst.MaxRenderDistance,
                curAlive);
            inst.LastSignificance = decision;

            if (inst.WasCulledOffscreen && decision.Tier != VFXSignificanceTier::CulledOffscreen) {
                inst.AccumulatedDecimatedDt = 0.0f;
                inst.DecimationCounter = 0u;
                for (auto& s : inst.Emitters) {
                    if (s.OutputKind == VFXOutputKind::Ribbon) {
                        s.RibbonBuilder.NotifyTeleportCut();
                    }
                    if (s.System) {
                        s.System->NotifyTeleportCut();
                    }
                }
            }
            inst.WasCulledOffscreen = (decision.Tier == VFXSignificanceTier::CulledOffscreen);

            inst.SpawnedThisTick = 0u;
            inst.CollisionQueriesUsedThisTick = 0u;
            inst.EventsDispatchedThisTick = 0u;

            if (updateTransport && inst.Transport.IsSeekPending()) {
                auto hooks = MakeTransportHooks(inst, physicsScene);
                inst.Transport.Pump(0.0f, hooks);
                return;
            }
            if (!inst.Playing || !decision.ShouldSimulate) {
                return;
            }

            float stepDt = dt;
            if (decision.TickDivisor > 1u) {
                inst.AccumulatedDecimatedDt += dt;
                ++inst.DecimationCounter;
                if (inst.DecimationCounter < decision.TickDivisor) {
                    return;
                }
                stepDt = inst.AccumulatedDecimatedDt;
                inst.AccumulatedDecimatedDt = 0.0f;
                inst.DecimationCounter = 0u;
            }

            const float emitScale = decision.ShouldEmit ? decision.EffectiveSpawnScale : 0.0f;
            for (auto& s : inst.Emitters) {
                if (s.System) {
                    s.System->SetEmissionScale(emitScale);
                }
            }
            StepInstance(inst, stepDt, physicsScene, false, &scene, &sceneQueryBudget, &sceneSpawnBudget, &sceneEventBudget);
            for (auto& s : inst.Emitters) {
                if (s.System) {
                    s.System->SetEmissionScale(1.0f);
                }
            }
        };

        auto processEntityList = [&](const std::vector<entt::entity>& entities) {
            for (auto entityID : entities) {
                auto& comp = registry.get<VFXComponent>(entityID);
                auto* inst = GetInstance(comp.RuntimeHandle);
                if (!inst) continue;

                inst->MaxRenderDistance = comp.MaxRenderDistance;
                inst->Priority = comp.Priority;
                inst->OffscreenPolicy = (comp.OffscreenPolicy != VFXOffscreenPolicy::PauseAndHold)
                    ? comp.OffscreenPolicy
                    : inst->EffectiveDefinition.OffscreenPolicy;

                const glm::mat4 worldMat = scene.GetWorldTransform(entityID);
                inst->LastWorldPosition = glm::vec3(worldMat[3]);
                inst->LastWorldScale = SafeDecomposeScale(worldMat);
                inst->LastWorldRotation = SafeDecomposeRotation(worldMat, inst->LastWorldScale);

                evaluateAndStepInstance(*inst, true);

                if (!inst->RuntimeDiagnostics.empty()) {
                    comp.LastDiagnostic = inst->RuntimeDiagnostics.front().Message;
                } else if (!inst->OverrideDiagnostics.empty()) {
                    comp.LastDiagnostic = inst->OverrideDiagnostics.front().Message;
                }

                if (canPublishBus) {
                    const UUID ownerUUID = registry.all_of<IDComponent>(entityID)
                        ? registry.get<IDComponent>(entityID).ID
                        : UUID{0};
                    uint64_t totalCollisions = 0;
                    uint32_t totalActive = 0;
                    bool anyFinished = true;
                    glm::vec3 collisionWorldPos = inst->LastWorldPosition;
                    bool hasCollisionPos = false;
                    for (const auto& stack : inst->Emitters) {
                        if (!stack.System) continue;
                        totalCollisions += stack.System->GetCollisionCount();
                        totalActive += stack.System->GetPool().GetActiveCount();
                        if (!hasCollisionPos && stack.System->GetLastCollisionWorldPosition(collisionWorldPos)) {
                            hasCollisionPos = true;
                        }
                        if (stack.Enabled && stack.Config.Looping && stack.System->IsEmitting()) {
                            anyFinished = false;
                        } else if (stack.Enabled && stack.Config.Duration > 0.0f &&
                                   stack.System->GetEmitterTime() < stack.Config.Duration &&
                                   stack.System->IsEmitting()) {
                            anyFinished = false;
                        }
                    }
                    if (totalCollisions > inst->LastPublishedCollisionCount) {
                        inst->LastPublishedCollisionCount = totalCollisions;
                        ++inst->Stats.CollisionEventsPublished;
                        runtimeScene->GetEventBus().Publish("OnVFXCollision", ownerUUID, ownerUUID, collisionWorldPos);
                        publishedAnyBusEvent = true;
                    }
                    if (inst->PrevActiveParticleCount > 0 && totalActive == 0 && anyFinished && !inst->FinishedEventEmitted) {
                        inst->FinishedEventEmitted = true;
                        ++inst->Stats.FinishedEventsPublished;
                        runtimeScene->GetEventBus().Publish("OnVFXFinished", ownerUUID, ownerUUID, ownerUUID);
                        publishedAnyBusEvent = true;
                    }
                    inst->PrevActiveParticleCount = totalActive;
                }
            }
        };

        processEntityList(authEntities);
        processEntityList(cosmeticEntities);

        // 3. Step active pooled transient instances (Authoritative before Cosmetic), retiring drained one-shots
        for (bool authPass : {true, false}) {
            for (auto& tInst : m_TransientInstances) {
                if (!tInst.Handle.IsValid() || !tInst.Playing) continue;
                const bool isAuth = (tInst.EffectiveDefinition.SignificancePolicy == VFXSignificancePolicy::AuthoritativeGameplay);
                if (isAuth != authPass) continue;
                evaluateAndStepInstance(tInst, false);
                if (tInst.HasSteppedOnce && !tInst.EffectiveDefinition.Looping) {
                    bool allDrained = true;
                    for (const auto& s : tInst.Emitters) {
                        if (!s.System) continue;
                        if (s.System->GetActiveParticleCount() > 0u) {
                            allDrained = false;
                            break;
                        }
                        if (s.Enabled && !s.TriggerOnly &&
                            (s.Config.Looping || (s.System->GetEmitterTime() < s.Config.Duration && s.System->IsEmitting()))) {
                            allDrained = false;
                            break;
                        }
                    }
                    if (allDrained) {
                        ReleaseTransientEffect(tInst.Handle);
                    }
                }
            }
        }

        if (canPublishBus && publishedAnyBusEvent) {
            runtimeScene->GetEventBus().Drain(4);
        }

        // 4. Populate unified scene VFXRuntimeTelemetry in-place (zero temporary string/container allocs)
        VFXRuntimeTelemetry& tel = m_Telemetry;
        tel.RequestedRoute = VFXExecutionRoute::Auto;
        tel.EffectiveRoute = VFXExecutionRoute::CPU;
        tel.FallbackOrFailureReason.clear();
        tel.ActiveInstances = 0u;
        tel.PooledIdleInstances = m_TransientPool.GetIdleCount();
        tel.CulledInstances = 0u;
        tel.AuthoritativeInstances = 0u;
        tel.HighTierInstances = 0u;
        tel.MediumTierInstances = 0u;
        tel.LowTierInstances = 0u;
        tel.AliveParticles = 0u;
        tel.SpawnedThisTick = 0u;
        tel.DroppedSpawns = GetDroppedSpawnCount();
        tel.DroppedInstances = m_TransientPool.GetDroppedAdmissions();
        tel.EvictedInstances = m_TransientPool.GetEvictedCount();
        tel.CollisionQueriesUsed = 0u;
        tel.DroppedCollisionQueries = m_DroppedCollisionQueries;
        tel.EventsDispatched = 0u;
        tel.DroppedEvents = GetDroppedEventCount();
        tel.CpuPoolBytes = 0u;
        tel.GpuPoolBytes = 0u;

        auto accumulateInstanceTel = [&](const VFXRuntimeInstance& inst) {
            if (!inst.Handle.IsValid()) return;
            ++tel.ActiveInstances;
            if (inst.EffectiveDefinition.SignificancePolicy == VFXSignificancePolicy::AuthoritativeGameplay) {
                ++tel.AuthoritativeInstances;
            }
            if (inst.LastSignificance.Tier == VFXSignificanceTier::CulledOffscreen) {
                ++tel.CulledInstances;
            } else if (inst.LastSignificance.Tier == VFXSignificanceTier::Low) {
                ++tel.LowTierInstances;
            } else if (inst.LastSignificance.Tier == VFXSignificanceTier::Medium) {
                ++tel.MediumTierInstances;
            } else {
                ++tel.HighTierInstances;
            }
            tel.SpawnedThisTick += inst.SpawnedThisTick;
            tel.CollisionQueriesUsed += inst.CollisionQueriesUsedThisTick;
            tel.EventsDispatched += inst.EventsDispatchedThisTick;
            for (const auto& s : inst.Emitters) {
                if (s.ResolvedRoute == VFXExecutionRoute::GPU) {
                    tel.EffectiveRoute = VFXExecutionRoute::GPU;
                    if (const auto it = m_GpuPoolAsyncStats.find(s.GpuPoolKey);
                        it != m_GpuPoolAsyncStats.end()) {
                        tel.AliveParticles += it->second.AliveCount;
                        tel.GpuPoolBytes += it->second.GpuPoolBytes;
                    }
                } else if (s.System) {
                    tel.AliveParticles += s.System->GetActiveParticleCount();
                    tel.CpuPoolBytes += s.System->GetPool().GetMemoryUsageBytes();
                }
            }
        };
        for (const auto& inst : m_Instances) accumulateInstanceTel(inst);
        for (const auto& inst : m_TransientInstances) accumulateInstanceTel(inst);

        tel.GpuSimMicroseconds = m_LatestGpuSimUs;
        tel.GpuSortMicroseconds = m_LatestGpuSortUs;
        tel.GpuRenderMicroseconds = m_LatestGpuRenderUs;

        const auto tickEnd = std::chrono::steady_clock::now();
        tel.CpuTickMicroseconds = std::chrono::duration<double, std::micro>(tickEnd - tickStart).count();
    }

    void SceneVFXSystem::TickEditPreview(SceneData& scene, Timestep dt, PhysicsScene* physicsScene) {
        auto& registry = scene.GetRegistry();
        // Clamp large frame hitches (e.g. startup shader pipeline compile) so Edit Mode preview stays steady.
        const float seconds = std::min(dt.GetSeconds(), 0.05f);
        if (seconds <= 0.0f) return;

        for (auto entityID : registry.view<VFXComponent, TransformComponent>()) {
            auto& comp = registry.get<VFXComponent>(entityID);
            if (!comp.Active) continue;

            if (!comp.RuntimeHandle.IsValid() && !comp.MissingAssetError) {
                EnsureInstance(scene, entityID, physicsScene);
            }
            auto* inst = GetInstance(comp.RuntimeHandle);
            if (!inst) continue;

            const glm::mat4 worldMat = scene.GetWorldTransform(entityID);
            inst->LastWorldPosition = glm::vec3(worldMat[3]);
            inst->LastWorldScale = SafeDecomposeScale(worldMat);
            inst->LastWorldRotation = SafeDecomposeRotation(worldMat, inst->LastWorldScale);
            if (inst->Transport.IsSeekPending()) {
                auto hooks = MakeTransportHooks(*inst, physicsScene);
                inst->Transport.Pump(0.0f, hooks);
            } else if (inst->Playing) {
                StepInstance(*inst, seconds, physicsScene, false);
            }
        }
    }

    uint32_t SceneVFXSystem::GetActiveParticleCount(VFXInstanceHandle handle) const {
        const auto* inst = GetInstance(handle);
        if (!inst) return 0;
        uint32_t total = 0;
        for (const auto& stack : inst->Emitters) {
            if (stack.System) {
                total += stack.System->GetActiveParticleCount();
            }
        }
        return total;
    }

    uint64_t SceneVFXSystem::GetDroppedEventCount() const {
        uint64_t total = m_HistoricalDroppedEvents;
        auto addList = [&](const std::vector<VFXRuntimeInstance>& list) {
            for (const auto& inst : list) {
                if (!inst.Handle.IsValid()) continue;
                total += inst.Stats.DroppedEvents;
                for (const auto& stack : inst.Emitters) {
                    if (stack.System) total += stack.System->GetDroppedEventCount();
                }
            }
        };
        addList(m_Instances);
        addList(m_TransientInstances);
        return total;
    }

    uint64_t SceneVFXSystem::GetDroppedSpawnCount() const {
        uint64_t total = m_HistoricalDroppedSpawns;
        auto addList = [&](const std::vector<VFXRuntimeInstance>& list) {
            for (const auto& inst : list) {
                if (!inst.Handle.IsValid()) continue;
                total += inst.Stats.DroppedSpawns;
                for (const auto& stack : inst.Emitters) {
                    if (stack.System) total += stack.System->GetDroppedSpawnCount();
                }
            }
        };
        addList(m_Instances);
        addList(m_TransientInstances);
        return total;
    }

    VFXRuntimeStats SceneVFXSystem::GetInstanceStats(VFXInstanceHandle handle) const {
        VFXRuntimeStats out{};
        const auto* inst = GetInstance(handle);
        if (!inst) return out;
        out = inst->Stats;
        for (const auto& stack : inst->Emitters) {
            if (stack.System) {
                out.DroppedEvents += stack.System->GetDroppedEventCount();
                out.DroppedSpawns += stack.System->GetDroppedSpawnCount();
            }
        }
        return out;
    }

    VFXInstanceTelemetry SceneVFXSystem::GetInstanceTelemetry(VFXInstanceHandle handle) const {
        VFXInstanceTelemetry out{};
        const auto* inst = GetInstance(handle);
        if (!inst) return out;
        out.Handle = inst->Handle;
        out.RequestedRoute = inst->RequestedRoute;
        out.EffectiveRoute = inst->EffectiveRoute;
        out.FallbackOrFailureReason = inst->FallbackOrFailureReason;
        out.Policy = inst->EffectiveDefinition.SignificancePolicy;
        out.Tier = inst->LastSignificance.Tier;
        out.FrustumCulled = inst->LastSignificance.FrustumCulled;
        out.DistanceCulled = inst->LastSignificance.DistanceCulled;
        out.IsPooledTransient = inst->IsPooledTransient;
        out.WorldBoundsMin = inst->WorldBoundsMin;
        out.WorldBoundsMax = inst->WorldBoundsMax;
        out.SpawnedThisTick = inst->SpawnedThisTick;
        out.CollisionQueriesUsed = inst->CollisionQueriesUsedThisTick;
        out.DroppedCollisionQueries = inst->Stats.DroppedCollisionQueries;
        out.EventsDispatched = inst->EventsDispatchedThisTick;
        out.DroppedEvents = inst->Stats.DroppedEvents;
        out.DroppedSpawns = inst->Stats.DroppedSpawns;
        for (const auto& s : inst->Emitters) {
            if (s.ResolvedRoute == VFXExecutionRoute::GPU) {
                if (const auto it = m_GpuPoolAsyncStats.find(s.GpuPoolKey);
                    it != m_GpuPoolAsyncStats.end()) {
                    out.AliveParticles += it->second.AliveCount;
                    out.GpuPoolBytes += it->second.GpuPoolBytes;
                }
            } else if (s.System) {
                out.AliveParticles += s.System->GetActiveParticleCount();
                out.DroppedSpawns += s.System->GetDroppedSpawnCount();
                out.DroppedEvents += s.System->GetDroppedEventCount();
                out.CpuPoolBytes += s.System->GetPool().GetMemoryUsageBytes();
            }
        }
        return out;
    }

    uint32_t SceneVFXSystem::GetCharacterActiveParticleCount(const CharacterVFXComponent& cvfx) const {
        return GetActiveParticleCount(cvfx.FootstepHandle) + GetActiveParticleCount(cvfx.LandingHandle);
    }

    uint32_t SceneVFXSystem::GetTotalActiveParticleCount() const {
        uint32_t total = 0;
        auto addList = [&](const std::vector<VFXRuntimeInstance>& list) {
            for (const auto& inst : list) {
                if (!inst.Handle.IsValid()) continue;
                for (const auto& stack : inst.Emitters) {
                    if (stack.System) {
                        total += stack.System->GetActiveParticleCount();
                    }
                }
            }
        };
        addList(m_Instances);
        addList(m_TransientInstances);
        return total;
    }

    bool SceneVFXSystem::ReloadAsset(SceneData& scene,
                                     UUID assetUUID,
                                     const std::string& assetPath,
                                     std::vector<VFXDiagnostic>* outDiagnostics) {
        std::vector<VFXDiagnostic> localDiags;
        const auto before = GetResourceCache().Acquire(assetUUID, assetPath, nullptr);
        const uint32_t prevGen = before ? before->Generation : 0;

        const auto after = GetResourceCache().Reload(assetUUID, assetPath, &localDiags);
        if (outDiagnostics) {
            outDiagnostics->insert(outDiagnostics->end(), localDiags.begin(), localDiags.end());
        }

        const bool succeeded = after && (!before || after->Generation > prevGen) && localDiags.empty();
        if (!succeeded) {
            return false;
        }

        auto& registry = scene.GetRegistry();
        for (auto entityID : registry.view<VFXComponent>()) {
            auto& comp = registry.get<VFXComponent>(entityID);
            if (comp.BindingMode != VFXBindingMode::Reference) continue;
            const bool matchUUID = (static_cast<uint64_t>(assetUUID) != 0 && comp.EffectAsset == assetUUID);
            const bool matchPath = (!assetPath.empty() && comp.AssetPath == assetPath);
            if (matchUUID || matchPath) {
                RebuildInstance(scene, entityID, nullptr);
                if (outDiagnostics) {
                    if (const auto* inst = GetInstance(comp.RuntimeHandle); inst && !inst->OverrideDiagnostics.empty()) {
                        outDiagnostics->insert(outDiagnostics->end(),
                                               inst->OverrideDiagnostics.begin(),
                                               inst->OverrideDiagnostics.end());
                    }
                }
            }
        }
        return true;
    }

    bool SceneVFXSystem::SetParameterOverride(SceneData& scene,
                                              entt::entity entity,
                                              const std::string& paramId,
                                              const VFXTypedValue& value,
                                              std::vector<VFXDiagnostic>* outDiagnostics) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entity) || !registry.all_of<VFXComponent>(entity)) return false;
        auto& comp = registry.get<VFXComponent>(entity);
        comp.SetParameterOverride(paramId, value);
        const auto handle = EnsureInstance(scene, entity, nullptr);
        auto* inst = GetInstance(handle);
        if (!inst) return false;
        const bool ok = ApplyOverridesInPlace(*inst, comp.ParameterOverrides, comp.MaterialOverrides, outDiagnostics);
        comp.LastDiagnostic = inst->OverrideDiagnostics.empty() ? std::string{} : inst->OverrideDiagnostics.front().Message;
        return ok;
    }

    bool SceneVFXSystem::ResetParameterOverride(SceneData& scene, entt::entity entity, const std::string& paramId) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entity) || !registry.all_of<VFXComponent>(entity)) return false;
        auto& comp = registry.get<VFXComponent>(entity);
        comp.ClearParameterOverride(paramId);
        if (auto* inst = GetInstance(comp.RuntimeHandle)) {
            ApplyOverridesInPlace(*inst, comp.ParameterOverrides, comp.MaterialOverrides, nullptr);
            comp.LastDiagnostic = inst->OverrideDiagnostics.empty() ? std::string{} : inst->OverrideDiagnostics.front().Message;
        }
        return true;
    }

    void SceneVFXSystem::ResetAllParameterOverrides(SceneData& scene, entt::entity entity) {
        auto& registry = scene.GetRegistry();
        if (!registry.valid(entity) || !registry.all_of<VFXComponent>(entity)) return;
        auto& comp = registry.get<VFXComponent>(entity);
        comp.ParameterOverrides.clear();
        if (auto* inst = GetInstance(comp.RuntimeHandle)) {
            ApplyOverridesInPlace(*inst, comp.ParameterOverrides, comp.MaterialOverrides, nullptr);
            comp.LastDiagnostic = inst->OverrideDiagnostics.empty() ? std::string{} : inst->OverrideDiagnostics.front().Message;
        }
    }

    bool SceneVFXSystem::SetInstanceParameter(VFXInstanceHandle handle,
                                              const std::string& paramId,
                                              const VFXTypedValue& value,
                                              std::vector<VFXDiagnostic>* outDiagnostics) {
        auto* inst = GetInstance(handle);
        if (!inst) return false;
        bool updated = false;
        for (auto& ov : inst->ActiveParameterOverrides) {
            if (ov.ParamId == paramId) {
                ov.Value = value;
                updated = true;
                break;
            }
        }
        if (!updated) {
            inst->ActiveParameterOverrides.push_back({paramId, value});
        }
        return ApplyOverridesInPlace(*inst, inst->ActiveParameterOverrides, inst->ActiveMaterialOverrides, outDiagnostics);
    }

    bool SceneVFXSystem::ResetInstanceParameter(VFXInstanceHandle handle, const std::string& paramId) {
        auto* inst = GetInstance(handle);
        if (!inst) return false;
        std::erase_if(inst->ActiveParameterOverrides, [&](const VFXParameterOverride& ov) { return ov.ParamId == paramId; });
        return ApplyOverridesInPlace(*inst, inst->ActiveParameterOverrides, inst->ActiveMaterialOverrides, nullptr);
    }

    bool SceneVFXSystem::GetEffectiveParameter(VFXInstanceHandle handle,
                                               const std::string& paramId,
                                               VFXTypedValue& outValue) const {
        const auto* inst = GetInstance(handle);
        if (!inst) return false;
        return inst->ResolvedBlackboard.GetValue(paramId, outValue);
    }

} // namespace Kite
