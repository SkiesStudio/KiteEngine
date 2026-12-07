#include "SceneVFXSystemInternal.hpp"

namespace Kite {
    using namespace VFXDetail;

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
                        stack.GpuPendingDistanceSpawns = 0u;
                        stack.GpuPendingPrewarmTicks = 0u;
                        stack.GpuLastExtractedPrevWorldPos = stack.GpuPrevWorldPos;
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
