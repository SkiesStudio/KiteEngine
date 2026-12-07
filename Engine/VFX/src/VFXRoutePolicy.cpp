#include <Kite/VFXRoutePolicy.hpp>
#include <algorithm>

namespace Kite::VFXRoutePolicy {

    namespace {
        const EmitterDefinition* FindTargetEmitter(const ParticleEffectDefinition& effect,
                                                   const std::string& targetName) {
            if (targetName.empty()) return nullptr;
            for (const auto& ed : effect.Emitters) {
                if (ed.Id == targetName) return &ed;
            }
            for (const auto& ed : effect.Emitters) {
                if (ed.Name == targetName) return &ed;
            }
            return nullptr;
        }

        uint32_t CountDistinctGpuEventChannels(const ParticleEffectDefinition& effect) {
            std::vector<std::string> uniqueTargets;
            auto addTarget = [&](const std::string& t) {
                if (t.empty()) return;
                if (std::find(uniqueTargets.begin(), uniqueTargets.end(), t) == uniqueTargets.end()) {
                    uniqueTargets.push_back(t);
                }
            };
            for (const auto& ed : effect.Emitters) {
                if (ed.Config.Modules.SubEmitters) {
                    for (const auto& sub : ed.Config.SubEmitters) {
                        if (const auto* target = FindTargetEmitter(effect, sub.TargetEmitterName)) {
                            addTarget(target->Id.empty() ? target->Name : target->Id);
                        }
                    }
                }
            }
            for (const auto& link : effect.EventLinks) {
                if (const auto* target = FindTargetEmitter(effect, link.TargetEmitterId)) {
                    addTarget(target->Id.empty() ? target->Name : target->Id);
                }
            }
            return static_cast<uint32_t>(uniqueTargets.size());
        }

        bool CheckUnsupportedGpuReasonWithDepth(const EmitterDefinition& emitter,
                                                const ParticleEffectDefinition* parentEffect,
                                                const VFXRouteContext& context,
                                                uint32_t recursionDepth,
                                                std::string& outCode,
                                                std::string& outReason) {
            if (emitter.OutputKind == VFXOutputKind::Ribbon) {
                if (!context.SupportsGpuRibbon) {
                    outCode = "VFX_ROUTE_RIBBON_CPU_ONLY";
                    outReason = "GPU execution route does not support Ribbon output; falling back to CPU.";
                    return true;
                }
                const uint32_t cap = ComputeGpuPoolCapacity(emitter.Config.MaxParticles);
                const uint32_t maxNodes = std::clamp(emitter.Config.Ribbon.MaxNodesPerTrail, 2u, 64u);
                const uint64_t totalNodes = static_cast<uint64_t>(cap) * static_cast<uint64_t>(maxNodes);
                if (totalNodes > static_cast<uint64_t>(context.MaxGpuRibbonTotalNodes)) {
                    outCode = "VFX_ROUTE_RIBBON_NODES_CAP_EXCEEDED";
                    outReason = "GPU ribbon total trail nodes exceed bounded VRAM cap; falling back to CPU.";
                    return true;
                }
            }
            if (emitter.OutputKind == VFXOutputKind::Mesh && !context.SupportsGpuMeshOutput) {
                outCode = "VFX_ROUTE_MESH_OUTPUT_CPU_ONLY";
                outReason = "GPU execution route does not support Mesh output; falling back to CPU.";
                return true;
            }
            if (emitter.OutputKind == VFXOutputKind::Beam) {
                outCode = "VFX_ROUTE_BEAM_CPU_ONLY";
                outReason = "Beam procedural output runs on CPU and packs into the native ribbon geometry stream.";
                return true;
            }
            if (emitter.OutputKind == VFXOutputKind::Decal) {
                outCode = "VFX_ROUTE_DECAL_CPU_ONLY";
                outReason = "Decal particle output runs on CPU and routes into DecalBufferPass.";
                return true;
            }
            const auto& cfg = emitter.Config;
            if (cfg.Modules.Shape && cfg.Shape.Type == ParticleEmitterShapeType::MeshSurface &&
                !context.SupportsGpuMeshSurfaceShape) {
                outCode = "VFX_ROUTE_MESH_SURFACE_CPU_ONLY";
                outReason = "GPU execution route does not support MeshSurface shape sampling; falling back to CPU.";
                return true;
            }
            if (cfg.Collision.Enabled) {
                if (cfg.Collision.CollisionMode == ParticleCollisionMode::ScenePhysics &&
                    !context.SupportsGpuScenePhysicsCollision) {
                    outCode = "VFX_ROUTE_SCENE_PHYSICS_CPU_ONLY";
                    outReason = "GPU execution route does not support ScenePhysics ray/sphere collision; falling back to CPU.";
                    return true;
                }
                const bool usesDepth =
                    (cfg.Collision.CollisionMode == ParticleCollisionMode::DepthBuffer) ||
                    cfg.Collision.EnableDepthCollision;
                if (usesDepth && !context.SupportsGpuDepthCollision) {
                    outCode = "VFX_ROUTE_DEPTH_COLLISION_CPU_ONLY";
                    outReason = "Scene depth-buffer collision GPU parity is not enabled on this route; falling back to CPU.";
                    return true;
                }
                if (cfg.Collision.CollisionMode != ParticleCollisionMode::ScenePhysics) {
                    if (!context.SupportsGpuAnalyticCollision &&
                        cfg.Collision.CollisionMode != ParticleCollisionMode::DepthBuffer) {
                        outCode = "VFX_ROUTE_ANALYTIC_COLLISION_CPU_ONLY";
                        outReason = "Analytic collision GPU parity is not enabled on this route; falling back to CPU.";
                        return true;
                    }
                    const size_t totalColliders =
                        cfg.Collision.Planes.size() + cfg.Collision.Boxes.size() + cfg.Collision.Spheres.size();
                    if (totalColliders > context.MaxGpuAnalyticColliders) {
                        outCode = "VFX_ROUTE_COLLIDERS_CAP_EXCEEDED";
                        outReason = "Analytic collider count exceeds bounded GPU cap; falling back to CPU.";
                        return true;
                    }
                }
            }
            if (cfg.VectorField.Enabled && !cfg.VectorField.VectorFieldPath.empty() &&
                !context.SupportsGpuVectorField) {
                outCode = "VFX_ROUTE_VECTOR_FIELD_CPU_ONLY";
                outReason = "3D Vector Field GPU advection is not enabled on this route; falling back to CPU.";
                return true;
            }
            if (cfg.CurlNoise.Enabled && cfg.CurlNoise.Strength != 0.0f && !context.SupportsGpuCurlNoise) {
                outCode = "VFX_ROUTE_CURL_NOISE_CPU_ONLY";
                outReason = "CurlNoise GPU turbulence is not enabled on this route; falling back to CPU.";
                return true;
            }
            if (!cfg.ForceFields.empty()) {
                if (!context.SupportsGpuForceFields) {
                    outCode = "VFX_ROUTE_FORCE_FIELDS_CPU_ONLY";
                    outReason = "ForceField GPU evaluation is not enabled on this route; falling back to CPU.";
                    return true;
                }
                if (cfg.ForceFields.size() > context.MaxGpuForceFields) {
                    outCode = "VFX_ROUTE_FORCE_FIELDS_CAP_EXCEEDED";
                    outReason = "ParticleForceField count exceeds bounded GPU cap; falling back to CPU.";
                    return true;
                }
            }
            if (cfg.RateOverDistance > 0.0f && !context.SupportsGpuRateOverDistance) {
                outCode = "VFX_ROUTE_DISTANCE_EMISSION_CPU_ONLY";
                outReason = "RateOverDistance GPU emission is not enabled on this route; falling back to CPU.";
                return true;
            }
            if (cfg.PrewarmTime > 0.0f && !context.SupportsGpuPrewarm) {
                outCode = "VFX_ROUTE_PREWARM_CPU_ONLY";
                outReason = "Emitter GPU PrewarmTime is not enabled on this route; falling back to CPU.";
                return true;
            }
            const bool isEventSource = context.EmitterIsEventSource ||
                                       (parentEffect != nullptr && IsEmitterEventSource(*parentEffect, emitter));
            if (isEventSource) {
                if (!context.SupportsGpuSubEmitterSource) {
                    outCode = "VFX_ROUTE_SUBEMITTER_SOURCE_CPU_ONLY";
                    outReason = "Parent emitter driving SubEmitter/EventLink triggers runs on CPU so child GPU bursts stay authoritative.";
                    return true;
                }
                if (parentEffect != nullptr) {
                    if (CountDistinctGpuEventChannels(*parentEffect) > context.MaxGpuEventChannels) {
                        outCode = "VFX_ROUTE_EVENT_CHANNELS_CAP_EXCEEDED";
                        outReason = "Sub-emitter event channel count exceeds bounded GPU cap; falling back to CPU.";
                        return true;
                    }
                    if (recursionDepth < 4u) {
                        VFXRouteContext childCtx = context;
                        childCtx.EmitterIsEventSource = false;
                        auto checkTarget = [&](const std::string& targetName) -> bool {
                            const auto* target = FindTargetEmitter(*parentEffect, targetName);
                            if (!target) return false;
                            if (target->RequestedRoute == VFXExecutionRoute::CPU) return true;
                            if (target->RequestedRoute == VFXExecutionRoute::Auto &&
                                (!context.AllowAutoToGpu || target->Config.MaxParticles < context.AutoGpuMinMaxParticles)) {
                                return true;
                            }
                            std::string childCode;
                            std::string childReason;
                            return CheckUnsupportedGpuReasonWithDepth(*target, parentEffect, childCtx,
                                                                      recursionDepth + 1u, childCode, childReason);
                        };
                        if (cfg.Modules.SubEmitters) {
                            for (const auto& sub : cfg.SubEmitters) {
                                if (checkTarget(sub.TargetEmitterName)) {
                                    outCode = "VFX_ROUTE_SUBEMITTER_TARGET_CPU_ONLY";
                                    outReason = "Parent emitter driving CPU sub-emitter target runs on CPU so CPU child spawns stay authoritative.";
                                    return true;
                                }
                            }
                        }
                        for (const auto& link : parentEffect->EventLinks) {
                            if (!link.SourceEmitterId.empty() && link.SourceEmitterId == emitter.Id) {
                                if (checkTarget(link.TargetEmitterId)) {
                                    outCode = "VFX_ROUTE_SUBEMITTER_TARGET_CPU_ONLY";
                                    outReason = "Parent emitter driving CPU sub-emitter target runs on CPU so CPU child spawns stay authoritative.";
                                    return true;
                                }
                            }
                        }
                    }
                }
            }
            return false;
        }

        bool CheckUnsupportedGpuReason(const EmitterDefinition& emitter,
                                       const ParticleEffectDefinition* parentEffect,
                                       const VFXRouteContext& context,
                                       std::string& outCode,
                                       std::string& outReason) {
            return CheckUnsupportedGpuReasonWithDepth(emitter, parentEffect, context, 0u, outCode, outReason);
        }
    } // namespace

    bool IsEmitterEventSource(const ParticleEffectDefinition& effect,
                              const EmitterDefinition& emitter) {
        const auto& cfg = emitter.Config;
        if (cfg.Modules.SubEmitters && !cfg.SubEmitters.empty()) {
            return true;
        }
        for (const auto& link : effect.EventLinks) {
            if (!link.SourceEmitterId.empty() && link.SourceEmitterId == emitter.Id) {
                return true;
            }
        }
        return false;
    }

    VFXRouteResolution ResolveEmitter(const EmitterDefinition& emitter,
                                      const ParticleEffectDefinition* parentEffect,
                                      const VFXRouteContext& context) {
        VFXRouteResolution res;
        res.RequestedRoute = emitter.RequestedRoute;

        if (emitter.RequestedRoute == VFXExecutionRoute::CPU) {
            res.ResolvedRoute = VFXExecutionRoute::CPU;
            res.FallbackUsed = false;
            res.CpuSimulationRequired = true;
            return res;
        }

        if (!context.GpuSimulationAvailable) {
            res.ResolvedRoute = VFXExecutionRoute::CPU;
            res.CpuSimulationRequired = true;
            if (emitter.RequestedRoute == VFXExecutionRoute::GPU) {
                res.FallbackUsed = true;
                res.DiagnosticCode = "VFX_ROUTE_GPU_UNAVAILABLE";
                res.DiagnosticReason = "GPU simulation backend unavailable; falling back to CPU.";
            }
            return res;
        }

        std::string unsupportedCode;
        std::string unsupportedReason;
        if (CheckUnsupportedGpuReason(emitter, parentEffect, context, unsupportedCode, unsupportedReason)) {
            res.ResolvedRoute = VFXExecutionRoute::CPU;
            res.CpuSimulationRequired = true;
            if (emitter.RequestedRoute == VFXExecutionRoute::GPU) {
                res.FallbackUsed = true;
                res.DiagnosticCode = std::move(unsupportedCode);
                res.DiagnosticReason = std::move(unsupportedReason);
            }
            return res;
        }

        if (emitter.RequestedRoute == VFXExecutionRoute::Auto) {
            if (!context.AllowAutoToGpu || emitter.Config.MaxParticles < context.AutoGpuMinMaxParticles) {
                res.ResolvedRoute = VFXExecutionRoute::CPU;
                res.FallbackUsed = false;
                res.CpuSimulationRequired = true;
                return res;
            }
        }

        res.ResolvedRoute = VFXExecutionRoute::GPU;
        res.FallbackUsed = false;
        res.CpuSimulationRequired = false;
        return res;
    }

    uint32_t ComputeGpuPoolCapacity(uint32_t requestedMaxParticles,
                                    uint32_t maxCapacityPerEmitter) {
        const uint32_t hardCap = std::max(1u, maxCapacityPerEmitter);
        return std::clamp(requestedMaxParticles, 1u, hardCap);
    }

} // namespace Kite::VFXRoutePolicy
