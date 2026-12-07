#pragma once
#include <Kite/Export.hpp>

#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/VFXSchemaTypes.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace Kite {

    struct VFXRouteContext {
        bool GpuSimulationAvailable = true;
        bool AllowAutoToGpu = true;
        uint32_t AutoGpuMinMaxParticles = 0u;
        bool SupportsGpuRibbon = true;
        uint32_t MaxGpuRibbonTotalNodes = 262144u;
        bool SupportsGpuMeshOutput = true;
        bool SupportsGpuMeshSurfaceShape = false;
        bool SupportsGpuScenePhysicsCollision = false;
        bool SupportsGpuAnalyticCollision = true;
        bool SupportsGpuDepthCollision = true;
        uint32_t MaxGpuAnalyticColliders = 32u;
        bool SupportsGpuCurlNoise = true;
        bool SupportsGpuForceFields = true;
        uint32_t MaxGpuForceFields = 32u;
        bool SupportsGpuVectorField = true;
        bool SupportsGpuRateOverDistance = true;
        bool SupportsGpuPrewarm = true;
        bool SupportsGpuSubEmitterSource = true;
        uint32_t MaxGpuEventChannels = 64u;
        bool EmitterIsEventSource = false;
    };

    struct VFXRouteResolution {
        VFXExecutionRoute RequestedRoute = VFXExecutionRoute::Auto;
        VFXExecutionRoute ResolvedRoute = VFXExecutionRoute::CPU;
        bool FallbackUsed = false;
        bool CpuSimulationRequired = true;
        std::string DiagnosticCode;
        std::string DiagnosticReason;
    };

    namespace VFXRoutePolicy {

        // Resolves whether an emitter simulates on CPU or GPU based on RequestedRoute,
        // active feature requirements, and runtime capability flags.
        KITE_API VFXRouteResolution ResolveEmitter(const EmitterDefinition& emitter,
                                          const ParticleEffectDefinition* parentEffect = nullptr,
                                          const VFXRouteContext& context = {});

        // Returns true if the parent effect drives child SubEmitters/EventLinks from `emitterId`.
        bool IsEmitterEventSource(const ParticleEffectDefinition& effect,
                                  const EmitterDefinition& emitter);

        // Computes bounded per-emitter GPU pool capacity clamped against global caps.
        KITE_API uint32_t ComputeGpuPoolCapacity(uint32_t requestedMaxParticles,
                                        uint32_t maxCapacityPerEmitter = 524288u);

    } // namespace VFXRoutePolicy

} // namespace Kite
