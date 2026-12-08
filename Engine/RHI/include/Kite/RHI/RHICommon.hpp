#pragma once
#include <Kite/Types.hpp>
#include <string>
#include <vector>
#include <cstdint>

namespace Kite::RHI {

    enum class RHIType {
        None = 0,
        Direct3D12,
        Vulkan
    };

    enum class RHIQueueType : uint8_t {
        Graphics = 0,
        AsyncCompute = 1,
        AsyncCopy = 2
    };

    inline const char* RHITypeToString(RHIType type) {
        switch (type) {
            case RHIType::Direct3D12: return "Direct3D 12";
            case RHIType::Vulkan:     return "Vulkan 1.3";
            default:                  return "None";
        }
    }

    inline RHIType StringToRHIType(const std::string& str) {
        if (str == "dx12" || str == "d3d12" || str == "Direct3D12" || str == "Direct3D 12") {
            return RHIType::Direct3D12;
        }
        if (str == "vk" || str == "vulkan" || str == "Vulkan" || str == "Vulkan 1.3") {
            return RHIType::Vulkan;
        }
        return RHIType::None;
    }

    struct RHIAdapterInfo {
        std::string Name;
        uint64_t DedicatedVideoMemory = 0;
        uint64_t SharedSystemMemory = 0;
        uint32_t DeviceId = 0;
        uint32_t VendorId = 0;
        std::string VendorName;
        bool IsDiscreteGPU = false;
        bool IsIntegrated = false;
        bool IsSoftware = false; // WARP (D3D12), SwiftShader / CPU (Vulkan)
        bool SupportsD3D12 = false;
        bool SupportsVulkan = false;
    };

    struct RHIDeviceCapabilities {
        std::string AdapterName;
        RHIType ActiveBackend = RHIType::None;
        uint64_t DedicatedVideoMemory = 0;
        bool IsSoftwareAdapter = false;
        bool IsHeadless = false;

        // OPT-11 ownership and capability probes. These are deliberately
        // separate from hardware feature bits: a native API feature is not an
        // engine feature until its ownership and validation contract is proven.
        bool RequiresOwnerThreadForNativeOperations = true;
        bool SupportsRenderWorkerOwnership = false; // enabled only after the C11-03 native worker probe
        bool SupportsParallelCommandRecording = false; // enabled only after C11-04 probe
        bool SupportsPlacedResources = false;
        bool SupportsTransientResourceAliasing = false; // enabled only after the C11-05 graph/barrier probe
        bool HasPlacedResourcePrimitives = false;
        bool HasResourceAliasingFeature = false;
        uint32_t MemoryHeapTier = 0; // 0 = D3D12 Tier 1 separate heaps, >= 1 = Tier 2 / Vulkan unified heaps
        uint64_t BufferTextureGranularity = 1;

        // Modern hardware features
        bool IsRayTracingSupported = false;
        uint32_t RayTracingTier = 0; // DXR 1.0 (Tier 1), DXR 1.1 (Tier 2), DXR 1.2 (Tier 3)
        bool SupportsRayQuery = false;             // DXR 1.1 / VK_KHR_ray_query (Tier >= 2 + RayTracingInterface + SM 6.6)
        bool SupportsRayTracingPipeline = false;   // RayTracingInterface + CreateRayTracingPipeline (Tier >= 1)
        bool SupportsOpacityMicromap = false;      // DXR 1.2 / VK_EXT_opacity_micromap (Tier >= 3)
        bool SupportsRayTracingPositionFetch = false;
        uint32_t RayTracingShaderGroupIdentifierSize = 0;
        uint32_t RayTracingSBTMaxStride = 0;
        uint32_t RayTracingMaxRecursionDepth = 0;
        uint64_t ASMaxPrimitives = 0;
        uint64_t ASMaxGeometries = 0;
        uint64_t ASMaxInstances = 0;

        bool IsMeshShaderSupported = false;

        bool IsBindlessSupported = false;
        uint32_t BindlessTier = 0; // Tier 1 (unbounded arrays), Tier 2 (SM 6.6 dynamic resources)

        bool IsConservativeRasterSupported = false;
        uint32_t ConservativeRasterTier = 0;

        bool IsEnhancedBarriersSupported = false;
        bool IsDescriptorHeapSupported = false;

        // Backend-neutral renderer capability facts. These are explicit so
        // policy code does not infer support from an unrelated hardware limit.
        bool SupportsComputeShaders = false;
        bool SupportsStorageTextures = false;
        bool SupportsTimestampQueries = false;
        bool SupportsDescriptorSets = false;
        bool SupportsHDRFormats = false;
        bool SupportsMSAATargets = false;
        bool SupportsDrawIndirectCount = false;
        bool SupportsVisibilityBufferFormats = false;
        bool SupportsMeshShaderInterface = false;
        bool SupportsWaveOpsCompute = false;
        bool SupportsPipelineCache = false;
        bool SupportsPipelineCacheControl = false;
        bool SupportsAsyncCompute = false;
        bool SupportsAsyncCopy = false;
        bool SupportsInt64BufferAtomics = false;
        bool SupportsInt64ImageAtomics = false;
        bool SupportsInt64SharedAtomics = false;
        bool SupportsR64UIntStorageTexture = false;
        bool SupportsR32UIntStorageAtomics = false;
        bool SupportsShaderModel66 = false;

        // Resource & Compute Limits
        uint32_t MaxTextureDimension2D = 0;
        uint32_t MaxComputeWorkGroupInvocations = 0;
        uint32_t MaxComputeSharedMemorySize = 0;
        uint32_t MaxDrawIndirectCount = 0;
        uint32_t MaxTaskWorkGroupInvocations = 0;
        uint32_t MaxMeshWorkGroupInvocations = 0;
        uint32_t MaxMeshOutputVertices = 0;
        uint32_t MaxMeshOutputPrimitives = 0;
        uint32_t MaxMeshWorkGroupTotalCount = 0;
        uint32_t MaxTaskPayloadSize = 0;
        uint32_t WaveLaneMinCount = 0;
        uint32_t WaveLaneMaxCount = 0;
        uint64_t TimestampFrequencyHz = 0;
    };

    struct RHIDeviceDesc {
        RHIType PreferredBackend = RHIType::Direct3D12;
        bool EnableValidation = false;
        bool AllowFallback = true;
        int32_t AdapterIndex = -1; // -1 = automatically select best discrete GPU
        bool PreferSoftware = false; // When true, selects WARP (D3D12) or SwiftShader/Mock ICD (Vulkan)
        bool Headless = false;       // Headless mode (no swapchain, surface, or window needed)
        // Embedded NRI validation can be used independently when the OS graphics
        // debug layer is unavailable. EnableValidation still requests both layers.
        bool EnableNRIValidation = false;
        bool EnableDriverPipelineCache = true;
        std::string DriverPipelineCacheDirectory;
        bool ProbeTransientAliasingOnInit = true;
        bool EnableAsyncComputeQueue = true;
        bool EnableAsyncCopyQueue = true;
    };

}
