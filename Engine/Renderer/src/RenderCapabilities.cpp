#include <Kite/RenderCapabilities.hpp>

namespace Kite {

    RendererCapabilities QueryRendererCapabilities(RendererBackendType backend) {
        RendererCapabilities caps;
        caps.Backend = backend;

        switch (backend) {
            case RendererBackendType::ModernRHI_D3D12:
                caps.BackendName = "Direct3D 12 (Modern RHI)";
                caps.SupportsMSAA = true;
                caps.MaxMSAASamples = 8;
                caps.SupportsHDR = true;
                caps.SupportsToneMapping = true;
                caps.SupportsFXAA = true;
                caps.SupportsCascadedShadows = true;
                caps.SupportsLocalLightShadows = true;
                caps.SupportsGPUSkinning = true;
                caps.SupportsCustomHLSLShaders = true;
                caps.SupportsRefractionCopy = true;
                caps.SupportsComputeShaders = true;
                caps.SupportsAsyncCompute = false;
                caps.SupportsRayTracing = false;
                caps.SupportsIndexedIndirect = true;
                caps.SupportsDrawIndirectCount = true;
                caps.SupportsVisibilityBuffer = true;
                caps.SupportsBindlessMaterials = true;
                caps.SupportsMeshShaders = false;
                caps.SupportsClusteredLighting = true;
                caps.SupportsProjectedDecals = true;
                caps.SupportsOctahedralProbes = true;
                caps.SupportsWireframeMode = false;
                caps.AdvancedFeatureDiagnostic = "Modern scene rendering does not yet execute wireframe or asynchronous compute. Authored data is preserved; these are later rendering packages.";
                break;

            case RendererBackendType::ModernRHI_Vulkan:
                caps.BackendName = "Vulkan (Modern RHI)";
                caps.SupportsMSAA = true;
                caps.MaxMSAASamples = 8;
                caps.SupportsHDR = true;
                caps.SupportsToneMapping = true;
                caps.SupportsFXAA = true;
                caps.SupportsCascadedShadows = true;
                caps.SupportsLocalLightShadows = true;
                caps.SupportsGPUSkinning = true;
                caps.SupportsCustomHLSLShaders = true;
                caps.SupportsRefractionCopy = true;
                caps.SupportsComputeShaders = true;
                caps.SupportsAsyncCompute = false;
                caps.SupportsRayTracing = false;
                caps.SupportsIndexedIndirect = true;
                caps.SupportsDrawIndirectCount = true;
                caps.SupportsVisibilityBuffer = true;
                caps.SupportsBindlessMaterials = true;
                caps.SupportsMeshShaders = false;
                caps.SupportsClusteredLighting = true;
                caps.SupportsProjectedDecals = true;
                caps.SupportsOctahedralProbes = true;
                caps.SupportsWireframeMode = false;
                caps.AdvancedFeatureDiagnostic = "Modern scene rendering does not yet execute wireframe or asynchronous compute. Authored data is preserved; these are later rendering packages.";
                break;

            case RendererBackendType::None:
            default:
                caps.BackendName = "None";
                caps.AdvancedFeatureDiagnostic = "No rendering backend available";
                break;
        }

        return caps;
    }

}
