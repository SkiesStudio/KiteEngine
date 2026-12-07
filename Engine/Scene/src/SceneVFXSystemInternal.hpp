#pragma once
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

    inline constexpr uint32_t kTransientSlotMask = 0x80000000u;

    namespace VFXDetail {
        inline glm::vec3 SafeDecomposeScale(const glm::mat4& m) {
            return {
                glm::length(glm::vec3(m[0])),
                glm::length(glm::vec3(m[1])),
                glm::length(glm::vec3(m[2]))
            };
        }

        inline glm::quat SafeDecomposeRotation(const glm::mat4& m, const glm::vec3& scale) {
            auto axes = glm::mat3(m);
            for (int a = 0; a < 3; ++a) {
                axes[a] /= std::max(scale[a], 0.0001f);
            }
            return glm::normalize(glm::quat_cast(axes));
        }

        inline uint64_t MakeGpuPoolKey(VFXInstanceHandle handle, uint32_t emitterIndex) {
            return (static_cast<uint64_t>(handle.Slot) << 32u) |
                   (static_cast<uint64_t>(handle.Generation & 0xFFFFu) << 16u) |
                   static_cast<uint64_t>(emitterIndex & 0xFFFFu);
        }

        inline void ResolveInstanceRoutes(VFXRuntimeInstance& inst,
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

        inline void ResetGpuStackState(VFXRuntimeEmitterStack& stack) {
            stack.GpuSimulationTime = 0.0f;
            stack.GpuCycleTime = 0.0f;
            stack.GpuPendingDeltaTime = 0.0f;
            stack.GpuEmissionAccumulator = 0.0f;
            stack.GpuPendingSpawns = 0u;
            stack.GpuResetPending = true;
            stack.GpuHasPrevWorldPos = false;
            stack.GpuPrevWorldPos = glm::vec3(0.0f);
            stack.GpuLastExtractedPrevWorldPos = glm::vec3(0.0f);
            stack.GpuEmitterWorldVelocity = glm::vec3(0.0f);
            stack.GpuDistanceAccumulator = 0.0f;
            stack.GpuPendingDistanceSpawns = 0u;
            stack.GpuPendingPrewarmTicks = 0u;
            stack.GpuPrewarmStepDt = 1.0f / 60.0f;
            stack.GpuLogicalTickID += 1ull;
            stack.GpuBridgePositionsAndScales.clear();
            stack.GpuBridgeVelocitiesAndSalts.clear();
            stack.GpuBridgeColors.clear();
            for (auto& burst : stack.Config.Bursts) {
                burst.Reset();
            }
        }

        inline void ApplyMaterialOverrides(std::vector<VFXRuntimeEmitterStack>& emitters,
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
    } // namespace VFXDetail

} // namespace Kite
