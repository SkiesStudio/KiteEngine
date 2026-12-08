#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <string>

namespace Kite {

    namespace RHI {
        struct RHIDeviceCapabilities;
    }
    class RenderBackendPolicy;

    enum class RendererBackendType : uint8_t {
        ModernRHI_D3D12,
        ModernRHI_Vulkan,
        None
    };

    struct RendererCapabilities {
        RendererBackendType Backend = RendererBackendType::None;
        std::string BackendName = "None";
        bool SupportsMSAA = false;
        uint8_t MaxMSAASamples = 1;
        bool SupportsHDR = false;
        bool SupportsToneMapping = false;
        bool SupportsFXAA = false;
        bool SupportsCascadedShadows = false;
        bool SupportsLocalLightShadows = false;
        bool SupportsGPUSkinning = false;
        bool SupportsCustomHLSLShaders = false;
        bool SupportsRefractionCopy = false;
        bool SupportsComputeShaders = false;
        bool SupportsAsyncCompute = false;
        bool SupportsRayTracing = false;
        uint32_t RayTracingTier = 0u;
        bool SupportsRayQuery = false;
        bool SupportsRayTracingPipeline = false;
        bool SupportsOpacityMicromap = false;
        bool SupportsIndexedIndirect = false;
        bool SupportsDrawIndirectCount = false;
        bool SupportsVisibilityBuffer = false;
        bool SupportsBindlessMaterials = false;
        bool SupportsMeshShaders = false;
        bool SupportsClusteredLighting = false;
        bool SupportsProjectedDecals = false;
        bool SupportsOctahedralProbes = false;
        bool SupportsWireframeMode = true;

        // Diagnostics for unsupported features
        std::string AdvancedFeatureDiagnostic;
    };

    KITE_API RendererCapabilities QueryRendererCapabilities(RendererBackendType backend);
    KITE_API RendererCapabilities QueryRendererCapabilities(const RHI::RHIDeviceCapabilities& deviceCaps,
                                                            const RenderBackendPolicy& policy);
    KITE_API RendererCapabilities QueryRendererCapabilities(const RHI::RHIDeviceCapabilities& deviceCaps);

}
