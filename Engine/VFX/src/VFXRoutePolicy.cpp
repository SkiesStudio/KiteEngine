#include <Kite/VFXRoutePolicy.hpp>
#include <algorithm>

namespace Kite::VFXRoutePolicy {

    namespace {
        bool CheckUnsupportedGpuReason(const EmitterDefinition& emitter,
                                       const ParticleEffectDefinition* parentEffect,
                                       const VFXRouteContext& context,
                                       std::string& outCode,
                                       std::string& outReason) {
            if (emitter.OutputKind == VFXOutputKind::Ribbon && !context.SupportsGpuRibbon) {
                outCode = "VFX_ROUTE_RIBBON_CPU_ONLY";
                outReason = "GPU execution route does not support Ribbon output; falling back to CPU.";
                return true;
            }
            if (emitter.OutputKind == VFXOutputKind::Mesh && !context.SupportsGpuMeshOutput) {
                outCode = "VFX_ROUTE_MESH_OUTPUT_CPU_ONLY";
                outReason = "GPU execution route does not support Mesh output; falling back to CPU.";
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
            if (isEventSource && !context.SupportsGpuSubEmitterSource) {
                outCode = "VFX_ROUTE_SUBEMITTER_SOURCE_CPU_ONLY";
                outReason = "Parent emitter driving SubEmitter/EventLink triggers runs on CPU so child GPU bursts stay authoritative.";
                return true;
            }
            return false;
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
