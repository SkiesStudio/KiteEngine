#pragma once
#include <Kite/RHI/RHICommon.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <NRI.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <future>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Kite::RHI {

    // =========================================================================
    // RHIPipelineLayout Abstraction
    // =========================================================================
    class RHIPipelineLayout {
    public:
        RHIPipelineLayout() = default;
        KITE_API ~RHIPipelineLayout();

        RHIPipelineLayout(const RHIPipelineLayout&) = delete;
        RHIPipelineLayout& operator=(const RHIPipelineLayout&) = delete;

        KITE_API RHIPipelineLayout(RHIPipelineLayout&& other) noexcept;
        KITE_API RHIPipelineLayout& operator=(RHIPipelineLayout&& other) noexcept;

        // Initialize layout directly from native NRI description
        KITE_API bool Init(const nri::PipelineLayoutDesc& desc);

        // Initialize layout from reflection auto-generated layout
        KITE_API bool Init(const RHIAutoPipelineLayout& autoLayout);

        // Release layout resource from GPU
        KITE_API void Shutdown();

        bool IsValid() const { return m_Layout && m_Lease.IsLive(); }
        nri::PipelineLayout* GetNative() const { return IsValid() ? m_Layout : nullptr; }
        RHIResourceLease AcquireLease() const { return m_Lease; }
        uint32_t GetRootRegisterSpace() const { return m_RootRegisterSpace; }

        const std::vector<nri::RootConstantDesc>& GetRootConstants() const { return m_RootConstants; }
        const std::vector<nri::DescriptorSetDesc>& GetDescriptorSets() const { return m_DescriptorSets; }

    private:
        nri::PipelineLayout* m_Layout = nullptr;
        RHIResourceLease m_Lease;
        uint32_t m_RootRegisterSpace = 0;
        std::vector<nri::RootConstantDesc> m_RootConstants;
        std::vector<nri::DescriptorSetDesc> m_DescriptorSets;
        std::vector<std::vector<nri::DescriptorRangeDesc>> m_DescriptorRanges;
    };

    // =========================================================================
    // Pipeline State Object (PSO) Descriptions
    // =========================================================================

    struct RHIRasterizerDesc {
        nri::FillMode FillMode = nri::FillMode::SOLID;
        nri::CullMode CullMode = nri::CullMode::BACK;
        bool FrontCounterClockwise = false;
        bool DepthClamp = false;
        nri::DepthBiasDesc DepthBias = { 0.0f, 0.0f, 0.0f };
        bool LineSmoothing = false;
        bool ConservativeRaster = false;
    };

    struct RHIDepthStencilDesc {
        bool DepthTestEnable = true;
        bool DepthWriteEnable = true;
        nri::CompareOp DepthCompareOp = nri::CompareOp::GREATER;
        bool DepthBoundsTest = false;
        bool StencilEnable = false;
        nri::Format DepthStencilFormat = nri::Format::D32_SFLOAT;
    };

    struct RHIBlendAttachmentDesc {
        bool BlendEnabled = false;
        nri::BlendFactor SrcColor = nri::BlendFactor::ONE;
        nri::BlendFactor DstColor = nri::BlendFactor::ZERO;
        nri::BlendOp ColorOp = nri::BlendOp::ADD;
        nri::BlendFactor SrcAlpha = nri::BlendFactor::ONE;
        nri::BlendFactor DstAlpha = nri::BlendFactor::ZERO;
        nri::BlendOp AlphaOp = nri::BlendOp::ADD;
        nri::ColorWriteBits ColorWriteMask = nri::ColorWriteBits::RGBA;

        static RHIBlendAttachmentDesc Opaque() {
            RHIBlendAttachmentDesc desc;
            desc.BlendEnabled = false;
            return desc;
        }

        static RHIBlendAttachmentDesc AlphaBlend() {
            RHIBlendAttachmentDesc desc;
            desc.BlendEnabled = true;
            desc.SrcColor = nri::BlendFactor::SRC_ALPHA;
            desc.DstColor = nri::BlendFactor::ONE_MINUS_SRC_ALPHA;
            desc.ColorOp = nri::BlendOp::ADD;
            desc.SrcAlpha = nri::BlendFactor::ONE;
            desc.DstAlpha = nri::BlendFactor::ONE_MINUS_SRC_ALPHA;
            desc.AlphaOp = nri::BlendOp::ADD;
            return desc;
        }

        static RHIBlendAttachmentDesc Additive() {
            RHIBlendAttachmentDesc desc;
            desc.BlendEnabled = true;
            desc.SrcColor = nri::BlendFactor::SRC_ALPHA;
            desc.DstColor = nri::BlendFactor::ONE;
            desc.ColorOp = nri::BlendOp::ADD;
            desc.SrcAlpha = nri::BlendFactor::ONE;
            desc.DstAlpha = nri::BlendFactor::ONE;
            desc.AlphaOp = nri::BlendOp::ADD;
            return desc;
        }

        static RHIBlendAttachmentDesc PremultipliedAlpha() {
            RHIBlendAttachmentDesc desc;
            desc.BlendEnabled = true;
            desc.SrcColor = nri::BlendFactor::ONE;
            desc.DstColor = nri::BlendFactor::ONE_MINUS_SRC_ALPHA;
            desc.ColorOp = nri::BlendOp::ADD;
            desc.SrcAlpha = nri::BlendFactor::ONE;
            desc.DstAlpha = nri::BlendFactor::ONE_MINUS_SRC_ALPHA;
            desc.AlphaOp = nri::BlendOp::ADD;
            return desc;
        }
    };

    struct RHIInputAssemblyDesc {
        nri::Topology Topology = nri::Topology::TRIANGLE_LIST;
        nri::PrimitiveRestart PrimitiveRestart = nri::PrimitiveRestart::DISABLED;
        uint8_t TessControlPointNum = 0;
    };

    struct RHIVertexLayoutAttribute {
        std::string SemanticName;
        uint32_t SemanticIndex = 0;
        uint32_t Location = 0;
        uint32_t Offset = 0;
        nri::Format Format = nri::Format::RGBA32_SFLOAT;
        uint16_t StreamIndex = 0;
    };

    struct RHIVertexStream {
        uint16_t BindingSlot = 0;
        uint16_t Stride = 0;
        nri::VertexStreamStepRate StepRate = nri::VertexStreamStepRate::PER_VERTEX;
    };

    struct RHIVertexInputDesc {
        std::vector<RHIVertexLayoutAttribute> Attributes;
        std::vector<RHIVertexStream> Streams;
    };

    struct RHIGraphicsPipelineDesc {
        const RHIPipelineLayout* Layout = nullptr;
        std::vector<RHIShaderBytecode> Shaders;
        RHIRasterizerDesc Rasterizer;
        RHIDepthStencilDesc DepthStencil;
        RHIInputAssemblyDesc InputAssembly;
        std::vector<RHIBlendAttachmentDesc> ColorAttachments;
        std::vector<nri::Format> ColorAttachmentFormats;
        uint8_t SampleCount = 1;
        RHIVertexInputDesc VertexInput;
    };

    struct RHIComputePipelineDesc {
        const RHIPipelineLayout* Layout = nullptr;
        RHIShaderBytecode ComputeShader;
    };

    struct RHIRayTracingShaderGroupDesc {
        uint32_t ShaderIndices[3] = { 0u, 0u, 0u }; // 1-based into Shaders (0 = unused)
    };

    struct RHIRayTracingPipelineDesc {
        const RHIPipelineLayout* Layout = nullptr;
        std::vector<RHIShaderBytecode> Shaders;
        std::vector<RHIRayTracingShaderGroupDesc> ShaderGroups;
        uint32_t MaxRecursionDepth = 1u;
        uint32_t MaxPayloadSize = 64u;
        uint32_t MaxAttributeSize = 8u;
        nri::RayTracingPipelineBits Flags = nri::RayTracingPipelineBits::NONE;
    };

    // =========================================================================
    // 64-bit Fast PSO Hashing Functions
    // =========================================================================
    uint64_t Hash64Bytes(const void* data, size_t size, uint64_t seed = 0xcbf29ce484222325ULL);
    void HashCombine64(uint64_t& seed, uint64_t value);

    KITE_API uint64_t ComputeGraphicsPipelineHash(const RHIGraphicsPipelineDesc& desc);
    uint64_t ComputeComputePipelineHash(const RHIComputePipelineDesc& desc);
    KITE_API uint64_t ComputeRayTracingPipelineHash(const RHIRayTracingPipelineDesc& desc);

    struct RHIAsyncPipelineStats {
        uint64_t Submitted = 0;
        uint64_t Completed = 0;
        uint64_t CacheHits = 0;
        uint64_t FallbackHits = 0;
        uint32_t InFlight = 0;
    };

    // =========================================================================
    // LRU Pipeline Memory Cache (RHIPipelineCache)
    // =========================================================================
    class RHIPipelineCache {
    public:
        KITE_API static RHIPipelineCache& Get();

        explicit RHIPipelineCache(size_t maxCapacity = 2048);
        ~RHIPipelineCache();

        RHIPipelineCache(const RHIPipelineCache&) = delete;
        RHIPipelineCache& operator=(const RHIPipelineCache&) = delete;

        // Query or compile a Graphics Pipeline State Object
        KITE_API nri::Pipeline* GetOrCreateGraphicsPipeline(const RHIGraphicsPipelineDesc& desc);
        KITE_API nri::Pipeline* FindCachedGraphicsPipeline(uint64_t hash);

        // Query or compile a Compute Pipeline State Object
        KITE_API nri::Pipeline* GetOrCreateComputePipeline(const RHIComputePipelineDesc& desc);

        // Query or compile a Ray Tracing Pipeline State Object (Tier >= 1)
        KITE_API nri::Pipeline* GetOrCreateRayTracingPipeline(const RHIRayTracingPipelineDesc& desc);

        // Write Shader Binding Table group identifiers from a RT pipeline
        KITE_API bool WriteShaderGroupIdentifiers(nri::Pipeline* pipeline,
                                                  uint32_t baseShaderGroupIndex,
                                                  uint32_t shaderGroupNum,
                                                  uint32_t dstStride,
                                                  void* dst) const;

        // Non-blocking async pipeline compilation via JobSystem (enkiTS): returns cached PSO on hit,
        // or schedules background native creation and returns fallbackPipeline immediately on miss.
        KITE_API nri::Pipeline* TryGetOrCreateGraphicsPipelineAsync(const RHIGraphicsPipelineDesc& desc,
                                                                   nri::Pipeline* fallbackPipeline = nullptr);
        KITE_API nri::Pipeline* TryGetOrCreateComputePipelineAsync(const RHIComputePipelineDesc& desc,
                                                                  nri::Pipeline* fallbackPipeline = nullptr);

        // Publish completed background pipelines on the RHI owner thread. Returns count promoted.
        KITE_API uint32_t FlushCompletedAsyncPipelines();

        // Drain all in-flight background PSO compilations cleanly before device save/shutdown.
        KITE_API void WaitForAsyncPipelines();

        KITE_API RHIAsyncPipelineStats GetAsyncStats() const;

        // Check if a pipeline with the given 64-bit hash is currently cached
        bool Contains(uint64_t hash) const;

        // Current number of active cached pipelines in memory
        size_t GetCacheSize() const { return m_LRUList.size(); }

        // Maximum allowed capacity before least-recently-used eviction begins
        size_t GetMaxCapacity() const { return m_MaxCapacity; }
        void SetMaxCapacity(size_t capacity);

        // Cache statistics
        uint64_t GetHitCount() const { return m_HitCount; }
        uint64_t GetMissCount() const { return m_MissCount; }
        float GetHitRate() const {
            uint64_t total = m_HitCount + m_MissCount;
            return total > 0 ? static_cast<float>(m_HitCount) / static_cast<float>(total) : 0.0f;
        }
        void ResetStats() {
            m_HitCount = 0;
            m_MissCount = 0;
        }

        // Release cached pipelines matching any modified shader source name/path; returns evicted count
        KITE_API size_t InvalidateByShaders(const std::vector<std::string>& modifiedShaderNames);

        // Release all cached pipelines from GPU
        KITE_API void Clear();

    private:
        struct PipelineEntry {
            RHIResourceLease Lease;
            uint64_t Hash = 0;
            nri::Pipeline* Pipeline = nullptr;
            bool IsCompute = false;
            std::vector<std::string> ShaderNames;
        };

        struct CompletedAsyncPipeline {
            uint64_t Hash = 0;
            uint64_t DeviceEpoch = 0;
            nri::Pipeline* Pipeline = nullptr;
            RHIResourceLease LayoutLease;
            bool IsCompute = false;
            std::vector<std::string> ShaderNames;
        };

        size_t m_MaxCapacity = 2048;
        uint64_t m_HitCount = 0;
        uint64_t m_MissCount = 0;

        std::list<PipelineEntry> m_LRUList;
        std::unordered_map<uint64_t, std::list<PipelineEntry>::iterator> m_Lookup;

        mutable std::mutex m_AsyncMutex;
        std::condition_variable m_AsyncIdleCV;
        std::unordered_set<uint64_t> m_InFlightHashes;
        std::vector<CompletedAsyncPipeline> m_CompletedQueue;
        std::vector<std::future<void>> m_ExternalAsyncTasks;
        std::atomic<uint32_t> m_ActiveAsyncTasks{0};
        RHIAsyncPipelineStats m_AsyncStats{};
    };

}
