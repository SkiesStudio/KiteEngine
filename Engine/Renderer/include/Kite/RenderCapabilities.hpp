#pragma once
#include <Kite/Types.hpp>
#include <string>

namespace Kite {

    enum class RendererBackendType : uint8_t {
        ModernRHI_D3D12,
        ModernRHI_Vulkan,
        OpenGL_Compatibility,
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

    RendererCapabilities QueryRendererCapabilities(RendererBackendType backend);

}
