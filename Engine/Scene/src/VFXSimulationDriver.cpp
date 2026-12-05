#include "SceneVFXSystemInternal.hpp"

namespace Kite {
    using namespace VFXDetail;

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


} // namespace Kite
