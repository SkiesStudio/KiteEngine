#include <Kite/RenderCapabilities.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RHI/RHICommon.hpp>

namespace Kite {

    namespace {

        RendererBackendType MapBackendType(RHI::RHIType backend) {
            switch (backend) {
                case RHI::RHIType::Direct3D12:
                    return RendererBackendType::ModernRHI_D3D12;
                case RHI::RHIType::Vulkan:
                    return RendererBackendType::ModernRHI_Vulkan;
                case RHI::RHIType::None:
                default:
                    return RendererBackendType::None;
            }
        }

        RendererCapabilities BuildCapabilitiesFromPolicy(const RenderBackendPolicy& policy,
                                                         bool supportsParallelCommandRecording,
                                                         bool supportsCompute,
                                                         bool supportsAsyncCompute,
                                                         uint32_t rayTracingTier,
                                                         bool supportsRayQuery,
                                                         bool supportsRayTracingPipeline,
                                                         bool supportsOpacityMicromap) {
            RendererCapabilities caps;
            caps.Backend = MapBackendType(policy.GetBackend());
            caps.BackendName = policy.GetBackendName();

            if (caps.Backend == RendererBackendType::None) {
                caps.AdvancedFeatureDiagnostic = "No rendering backend available";
                caps.SupportsWireframeMode = true;
                return caps;
            }

            caps.SupportsMSAA = policy.Supports(BackendFeature::MSAA);
            caps.MaxMSAASamples = caps.SupportsMSAA ? 8u : 1u;
            caps.SupportsHDR = policy.Supports(BackendFeature::HDRFormats);
            caps.SupportsToneMapping = caps.SupportsHDR;
            caps.SupportsFXAA = policy.Supports(BackendFeature::FXAA);
            caps.SupportsCascadedShadows = true;
            caps.SupportsLocalLightShadows = true;
            caps.SupportsGPUSkinning = true;
            caps.SupportsCustomHLSLShaders = true;
            caps.SupportsRefractionCopy = true;
            caps.SupportsComputeShaders = supportsCompute;
            caps.SupportsAsyncCompute = supportsAsyncCompute;
            caps.SupportsRayTracing = policy.Supports(BackendFeature::RayTracing);
            caps.RayTracingTier = rayTracingTier;
            caps.SupportsRayQuery = supportsRayQuery;
            caps.SupportsRayTracingPipeline = supportsRayTracingPipeline;
            caps.SupportsOpacityMicromap = supportsOpacityMicromap;
            caps.SupportsIndexedIndirect = policy.Supports(BackendFeature::IndexedIndirect);
            caps.SupportsDrawIndirectCount = policy.Supports(BackendFeature::DrawIndirectCount);
            caps.SupportsVisibilityBuffer = policy.Supports(BackendFeature::VisibilityBuffer);
            caps.SupportsBindlessMaterials = policy.Supports(BackendFeature::BindlessMaterials);
            caps.SupportsMeshShaders = policy.Supports(BackendFeature::MeshShaders);
            caps.SupportsClusteredLighting = policy.Supports(BackendFeature::ClusteredForwardPlus);
            caps.SupportsProjectedDecals = policy.Supports(BackendFeature::ProjectedDecals);
            caps.SupportsOctahedralProbes = policy.Supports(BackendFeature::OctahedralProbes);
            caps.SupportsWireframeMode = false;
            (void)supportsParallelCommandRecording;
            caps.AdvancedFeatureDiagnostic = supportsAsyncCompute
                ? "Hardware asynchronous compute & copy queues active (M30 Tier-A production pipeline)."
                : "Asynchronous compute fell back to single-queue graphics submission (M30 Tier-C fallback).";
            return caps;
        }

    } // namespace

    RendererCapabilities QueryRendererCapabilities(RendererBackendType backend) {
        const auto policy = RenderBackendPolicy::FromBackend(backend);
        return BuildCapabilitiesFromPolicy(policy, false, policy.Supports(BackendFeature::Compute), false,
                                           0u, false, false, false);
    }

    RendererCapabilities QueryRendererCapabilities(const RHI::RHIDeviceCapabilities& deviceCaps,
                                                     const RenderBackendPolicy& policy) {
        return BuildCapabilitiesFromPolicy(
            policy,
            deviceCaps.SupportsParallelCommandRecording,
            policy.Supports(BackendFeature::Compute) || deviceCaps.SupportsComputeShaders,
            deviceCaps.SupportsAsyncCompute,
            deviceCaps.RayTracingTier,
            deviceCaps.SupportsRayQuery,
            deviceCaps.SupportsRayTracingPipeline,
            deviceCaps.SupportsOpacityMicromap);
    }

    RendererCapabilities QueryRendererCapabilities(const RHI::RHIDeviceCapabilities& deviceCaps) {
        const auto policy = RenderBackendPolicy::FromDevice(deviceCaps);
        return QueryRendererCapabilities(deviceCaps, policy);
    }

}
