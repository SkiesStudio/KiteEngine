#include <Kite/VisBufferSWRasterizer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace Kite {

    VisBufferSWRasterizer::~VisBufferSWRasterizer() {
        Shutdown();
    }

    bool VisBufferSWRasterizer::IsValid() const {
        return m_Initialized &&
               (m_ImageReady || m_BufferReady) &&
               m_DescriptorRing.IsValid() &&
               m_FallbackQueueDummyBuffer.IsValid() &&
               !m_Slots.empty();
    }

    RHI::RHITextureDesc VisBufferSWRasterizer::MakeTransientImageDesc(
        uint32_t width, uint32_t height, const std::string& debugName) {
        auto desc = RHI::RHITextureDesc::StorageTexture2D(
            std::max(1u, width), std::max(1u, height), RHI::RHITextureFormat::R64_UINT, debugName);
        // Vulkan VK_FORMAT_R64_UINT does not guarantee SAMPLED_IMAGE_BIT; omit ShaderResource usage.
        desc.Usage = RHI::RHITextureUsage::Storage |
                     RHI::RHITextureUsage::CopySource |
                     RHI::RHITextureUsage::CopyDest;
        return desc;
    }

    RHI::RHIBufferDesc VisBufferSWRasterizer::MakeTransientBufferDesc(
        uint32_t width, uint32_t height, const std::string& debugName) {
        const uint64_t elemCount = ComputeVisBuffer64SwizzledElementCount(width, height);
        return RHI::RHIBufferDesc::Structured(
            elemCount, sizeof(uint64_t), true, RHI::RHIMemoryLocation::Device, debugName);
    }

    bool VisBufferSWRasterizer::Init(const VisBufferSWRasterizerDesc& desc) {
        Shutdown();
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources()) {
            m_Diagnostic = "VISBUFFER_SWRASTER_INIT: RHI device unavailable.";
            return false;
        }

        const auto& caps = device.GetCapabilities();
        if (!caps.SupportsShaderModel66 || !caps.SupportsComputeShaders) {
            m_Diagnostic = "VISBUFFER_SWRASTER_INIT: SM 6.6 compute shaders unavailable.";
            return false;
        }

        m_Desc = desc;
        m_Desc.FrameSlotCount = std::clamp(m_Desc.FrameSlotCount, 2u, 8u);

        const bool canImage = caps.SupportsInt64ImageAtomics && caps.SupportsR64UIntStorageTexture;
        const bool canBuffer = caps.SupportsInt64BufferAtomics;
        if (!canImage && !canBuffer) {
            m_Diagnostic = "VISBUFFER_SWRASTER_INIT: device lacks both R64_UINT image and int64 buffer atomics.";
            return false;
        }
        if (m_Desc.PreferredPath == VisBuffer64StoragePath::R64Image && !canImage) {
            m_Diagnostic = "VISBUFFER_SWRASTER_INIT: R64Image requested but R64_UINT image atomics unsupported.";
            return false;
        }
        if (m_Desc.PreferredPath == VisBuffer64StoragePath::BufferFallback && !canBuffer) {
            m_Diagnostic = "VISBUFFER_SWRASTER_INIT: BufferFallback requested but int64 buffer atomics unsupported.";
            return false;
        }

        m_DefaultUseBufferFallback =
            (m_Desc.PreferredPath == VisBuffer64StoragePath::BufferFallback) ||
            (m_Desc.PreferredPath == VisBuffer64StoragePath::Auto && !canImage);

        if (!m_FallbackQueueDummyBuffer.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(uint32_t), false, RHI::RHIMemoryLocation::Device,
                m_Desc.DebugName + "_DummyQueue"))) {
            m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed creating fallback queue dummy buffer.";
            Shutdown();
            return false;
        }

        if (!CreatePipelines() || !InitSlots()) {
            Shutdown();
            return false;
        }

        m_DeviceEpoch = device.GetEpoch();
        m_Initialized = true;
        m_Prepared = false;
        m_DepthExportPrepared = false;
        m_Diagnostic.clear();
        return true;
    }

    void VisBufferSWRasterizer::Shutdown() {
        m_Prepared = false;
        m_DepthExportPrepared = false;
        m_PreparedUseBuffer = false;
        m_PreparedUseIndirectQueue = false;
        m_DepthExportUseBuffer = false;
        m_PreparedWidth = 0u;
        m_PreparedHeight = 0u;
        m_PreparedClusterCount = 0u;
        m_PreparedQueueArgsOffset = 0ull;

        m_ActiveImageNative = nullptr;
        m_ActiveBufferNative = nullptr;
        m_ActiveExportImageNative = nullptr;
        m_ActiveExportBufferNative = nullptr;
        m_ActiveInstancesNative = nullptr;
        m_ActiveSelectedClustersNative = nullptr;
        m_ActiveArenaNative = nullptr;
        m_ActiveSWQueueNative = nullptr;
        m_ActiveDispatchArgsNative = nullptr;

        m_ActiveTargetLease.Reset();
        m_ActiveExportSourceLease.Reset();
        m_ActiveInstancesLease.Reset();
        m_ActiveSelectedClustersLease.Reset();
        m_ActiveArenaLease.Reset();
        m_ActiveSWQueueLease.Reset();
        m_ActiveDispatchArgsLease.Reset();

        m_Slots.clear();
        m_DescriptorRing.Shutdown();
        m_FallbackQueueDummyBuffer.Shutdown();

        m_ClearImagePSO = nullptr;
        m_ClearBufferPSO = nullptr;
        m_ClearStatsImagePSO = nullptr;
        m_ClearStatsBufferPSO = nullptr;
        m_RasterImagePSO = nullptr;
        m_RasterBufferPSO = nullptr;

        m_DepthExportPSOs.clear();
        m_DepthExportImageVS = {};
        m_DepthExportImagePS = {};
        m_DepthExportBufferVS = {};
        m_DepthExportBufferPS = {};

        m_ClearImageLayout.Shutdown();
        m_ClearBufferLayout.Shutdown();
        m_RasterImageLayout.Shutdown();
        m_RasterBufferLayout.Shutdown();
        m_DepthExportImageLayout.Shutdown();
        m_DepthExportBufferLayout.Shutdown();

        m_ImageReady = false;
        m_BufferReady = false;
        m_DepthExportImageReady = false;
        m_DepthExportBufferReady = false;
        m_DefaultUseBufferFallback = false;
        m_DeviceEpoch = 0ull;
        m_Initialized = false;
    }

    bool VisBufferSWRasterizer::CreatePipelines() {
        const auto& caps = RHI::RHIDevice::Get().GetCapabilities();
        const bool canImage = caps.SupportsInt64ImageAtomics && caps.SupportsR64UIntStorageTexture;
        const bool canBuffer = caps.SupportsInt64BufferAtomics;

        const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
        nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b0, space0 (2 DWORDs)

        auto buildClearLayout = [&](nri::DescriptorType uavType, RHI::RHIPipelineLayout& outLayout) -> bool {
            nri::DescriptorRangeDesc s2Range{ 0u, 1u, uavType, cs, nri::DescriptorRangeBits::NONE };
            nri::DescriptorSetDesc s2Set{ 2u, &s2Range, 1u, nri::DescriptorSetBits::NONE };
            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootDescriptors = &rootCB;
            pl.rootDescriptorNum = 1u;
            pl.descriptorSets = &s2Set;
            pl.descriptorSetNum = 1u;
            pl.shaderStages = cs;

            RHI::RHIAutoPipelineLayout autoCheck;
            autoCheck.ShaderStages = cs;
            autoCheck.RootDescriptors.push_back(rootCB);
            autoCheck.DescriptorSets.push_back({ 2u, { s2Range } });
            const auto val = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::ComputeCulling);
            if (!val.Valid) {
                m_Diagnostic = "VISBUFFER_SWRASTER_CLEAR_LAYOUT: " + val.Diagnostic;
                return false;
            }
            if (!outLayout.Init(pl)) {
                m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed creating clear pipeline layout.";
                return false;
            }
            return true;
        };

        auto buildRasterLayout = [&](nri::DescriptorType u0Type, RHI::RHIPipelineLayout& outLayout) -> bool {
            std::array<nri::DescriptorRangeDesc, 2> s2Ranges{};
            s2Ranges[0] = { 0u, 1u, u0Type, cs, nri::DescriptorRangeBits::NONE };
            s2Ranges[1] = { 1u, 1u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

            nri::DescriptorRangeDesc s8Range{ 0u, 5u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            std::array<nri::DescriptorSetDesc, 2> sets{};
            sets[0] = { 2u, s2Ranges.data(), static_cast<uint32_t>(s2Ranges.size()) };
            sets[1] = { 8u, &s8Range, 1u };

            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootDescriptors = &rootCB;
            pl.rootDescriptorNum = 1u;
            pl.descriptorSets = sets.data();
            pl.descriptorSetNum = static_cast<uint32_t>(sets.size());
            pl.shaderStages = cs;

            RHI::RHIAutoPipelineLayout autoCheck;
            autoCheck.ShaderStages = cs;
            autoCheck.RootDescriptors.push_back(rootCB);
            autoCheck.DescriptorSets.push_back({ 2u, { s2Ranges[0], s2Ranges[1] } });
            autoCheck.DescriptorSets.push_back({ 8u, { s8Range } });
            m_LayoutValidation = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::ComputeCulling);
            if (!m_LayoutValidation.Valid) {
                m_Diagnostic = "VISBUFFER_SWRASTER_LAYOUT: " + m_LayoutValidation.Diagnostic;
                return false;
            }
            if (!outLayout.Init(pl)) {
                m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed creating raster pipeline layout.";
                return false;
            }
            return true;
        };

        auto buildDepthExportLayout = [&](nri::DescriptorType srcType, RHI::RHIPipelineLayout& outLayout) -> bool {
            const nri::StageBits ps = nri::StageBits::FRAGMENT_SHADER;
            const nri::StageBits gfxStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
            nri::RootDescriptorDesc gfxCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, ps };
            nri::DescriptorRangeDesc s8Range{ 0u, 1u, srcType, ps, nri::DescriptorRangeBits::NONE };
            nri::DescriptorSetDesc s8Set{ 8u, &s8Range, 1u, nri::DescriptorSetBits::NONE };

            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootDescriptors = &gfxCB;
            pl.rootDescriptorNum = 1u;
            pl.descriptorSets = &s8Set;
            pl.descriptorSetNum = 1u;
            pl.shaderStages = gfxStages;

            RHI::RHIAutoPipelineLayout autoCheck;
            autoCheck.ShaderStages = gfxStages;
            autoCheck.RootDescriptors.push_back(gfxCB);
            autoCheck.DescriptorSets.push_back({ 8u, { s8Range } });
            m_DepthExportLayoutValidation = ValidateM23PipelineRootSignature(
                autoCheck, M23PipelineFamily::VisibilityRasterIndexed);
            if (!m_DepthExportLayoutValidation.Valid) {
                m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_LAYOUT: " + m_DepthExportLayoutValidation.Diagnostic;
                return false;
            }
            if (!outLayout.Init(pl)) {
                m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed creating depth-export pipeline layout.";
                return false;
            }
            return true;
        };

        if (canImage) {
            if (!buildClearLayout(nri::DescriptorType::STORAGE_TEXTURE, m_ClearImageLayout) ||
                !buildRasterLayout(nri::DescriptorType::STORAGE_TEXTURE, m_RasterImageLayout) ||
                !buildDepthExportLayout(nri::DescriptorType::STORAGE_TEXTURE, m_DepthExportImageLayout)) {
                return false;
            }
        }
        if (canBuffer) {
            if (!buildClearLayout(nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, m_ClearBufferLayout) ||
                !buildRasterLayout(nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, m_RasterBufferLayout) ||
                !buildDepthExportLayout(nri::DescriptorType::STRUCTURED_BUFFER, m_DepthExportBufferLayout)) {
                return false;
            }
        }

        auto& compiler = RHI::RHIShaderCompiler::Get();
        if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) {
            m_Diagnostic = "VISBUFFER_SWRASTER_INIT: shader compiler init failed.";
            return false;
        }
        const auto fmt = (RHI::RHIDevice::Get().GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;

        RHI::LoadedShaderSource clearSrc;
        RHI::LoadedShaderSource rasterSrc;
        RHI::LoadedShaderSource depthExportSrc;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("CSClearVisBuffer64.hlsl", clearSrc, &loadErr)) {
            m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed loading CSClearVisBuffer64.hlsl: " + loadErr;
            return false;
        }
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VisBufferSWRaster.hlsl", rasterSrc, &loadErr)) {
            m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed loading VisBufferSWRaster.hlsl: " + loadErr;
            return false;
        }
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VisBufferDepthExport.hlsl", depthExportSrc, &loadErr)) {
            m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed loading VisBufferDepthExport.hlsl: " + loadErr;
            return false;
        }

        auto compileSM66Stage = [&](const RHI::LoadedShaderSource& src,
                                    const char* sourceName,
                                    const char* entry,
                                    RHI::RHIShaderStage stage,
                                    bool useBufferFallback,
                                    RHI::RHIShaderBytecode& outBytecode) -> bool {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = src.Source;
            cd.SourcePath = sourceName;
            cd.IncludeDirs = src.IncludeDirs;
            cd.EntryPoint = entry;
            cd.Stage = stage;
            cd.Format = fmt;
            cd.ShaderModel = "6_6";
            cd.HLSLVersion = "2021";
            cd.Optimization = true;
            cd.EnableVulkanDXLayout = true;
            cd.VulkanTargetEnv = "vulkan1.3";
            if (useBufferFallback) {
                cd.Macros = { { "KITE_VISBUFFER64_USE_BUFFER_FALLBACK", "1" } };
            }
            const auto res = compiler.Compile(cd);
            if (!res.Success || !res.Bytecode.IsValid()) {
                m_Diagnostic = std::string("VISBUFFER_SWRASTER_SHADER(") + sourceName + ":" + entry + "): " + res.ErrorMessage;
                return false;
            }
            outBytecode = res.Bytecode;
            return true;
        };

        auto createPSO = [&](RHI::RHIPipelineLayout& layout, const RHI::RHIShaderBytecode& bc) -> nri::Pipeline* {
            RHI::RHIComputePipelineDesc desc{};
            desc.Layout = &layout;
            desc.ComputeShader = bc;
            return RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(desc);
        };

        if (canImage) {
            RHI::RHIShaderBytecode clearCS, clearStatsCS, rasterCS;
            if (!compileSM66Stage(clearSrc, "CSClearVisBuffer64.hlsl", "CSClearVisBuffer64", RHI::RHIShaderStage::Compute, false, clearCS) ||
                !compileSM66Stage(rasterSrc, "VisBufferSWRaster.hlsl", "CSClearSWRasterStats", RHI::RHIShaderStage::Compute, false, clearStatsCS) ||
                !compileSM66Stage(rasterSrc, "VisBufferSWRaster.hlsl", "CSVisBufferSWRaster", RHI::RHIShaderStage::Compute, false, rasterCS) ||
                !compileSM66Stage(depthExportSrc, "VisBufferDepthExport.hlsl", "VSMain", RHI::RHIShaderStage::Vertex, false, m_DepthExportImageVS) ||
                !compileSM66Stage(depthExportSrc, "VisBufferDepthExport.hlsl", "PSMain", RHI::RHIShaderStage::Fragment, false, m_DepthExportImagePS)) {
                return false;
            }
            m_ClearImagePSO = createPSO(m_ClearImageLayout, clearCS);
            m_ClearStatsImagePSO = createPSO(m_RasterImageLayout, clearStatsCS);
            m_RasterImagePSO = createPSO(m_RasterImageLayout, rasterCS);
            if (!m_ClearImagePSO || !m_ClearStatsImagePSO || !m_RasterImagePSO) {
                m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed creating R64_UINT image PSOs.";
                return false;
            }
            m_ImageReady = true;
            m_DepthExportImageReady = true;
        }

        if (canBuffer) {
            RHI::RHIShaderBytecode clearCS, clearStatsCS, rasterCS;
            if (!compileSM66Stage(clearSrc, "CSClearVisBuffer64.hlsl", "CSClearVisBuffer64", RHI::RHIShaderStage::Compute, true, clearCS) ||
                !compileSM66Stage(rasterSrc, "VisBufferSWRaster.hlsl", "CSClearSWRasterStats", RHI::RHIShaderStage::Compute, true, clearStatsCS) ||
                !compileSM66Stage(rasterSrc, "VisBufferSWRaster.hlsl", "CSVisBufferSWRaster", RHI::RHIShaderStage::Compute, true, rasterCS) ||
                !compileSM66Stage(depthExportSrc, "VisBufferDepthExport.hlsl", "VSMain", RHI::RHIShaderStage::Vertex, true, m_DepthExportBufferVS) ||
                !compileSM66Stage(depthExportSrc, "VisBufferDepthExport.hlsl", "PSMain", RHI::RHIShaderStage::Fragment, true, m_DepthExportBufferPS)) {
                return false;
            }
            m_ClearBufferPSO = createPSO(m_ClearBufferLayout, clearCS);
            m_ClearStatsBufferPSO = createPSO(m_RasterBufferLayout, clearStatsCS);
            m_RasterBufferPSO = createPSO(m_RasterBufferLayout, rasterCS);
            if (!m_ClearBufferPSO || !m_ClearStatsBufferPSO || !m_RasterBufferPSO) {
                m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed creating buffer-atomic PSOs.";
                return false;
            }
            m_BufferReady = true;
            m_DepthExportBufferReady = true;
        }

        return m_ImageReady || m_BufferReady;
    }

    bool VisBufferSWRasterizer::InitSlots() {
        RHI::RHIDescriptorRingDesc ringDesc{};
        ringDesc.MinSlots = m_Desc.FrameSlotCount;
        ringDesc.MaxSlots = m_Desc.FrameSlotCount;
        ringDesc.PoolDesc.MaxDescriptorSets = 12u;
        ringDesc.PoolDesc.MaxStorageTextures = 12u;
        ringDesc.PoolDesc.MaxStructuredBuffers = 32u;
        ringDesc.PoolDesc.MaxStorageStructuredBuffers = 16u;
        ringDesc.PoolDesc.MaxConstantBuffers = 12u;
        ringDesc.DebugName = m_Desc.DebugName + "_DescRing";
        if (!m_DescriptorRing.Init(ringDesc)) {
            m_Diagnostic = "VISBUFFER_SWRASTER_INIT: descriptor ring init failed.";
            return false;
        }

        m_Slots.resize(m_DescriptorRing.GetSlotCount());
        const ClearConstants initClear{};
        const VisBufferSWRasterConstants initRaster{};
        const VisBufferDepthExportConstants initExport{};
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            if (!m_DescriptorRing.EnsureIdleSlot(i > 0u)) return false;
            auto* pool = m_DescriptorRing.GetActivePool();
            if (!pool) return false;

            auto& s = m_Slots[m_DescriptorRing.GetActiveSlotIndex()];
            if (!s.ClearConstantsBuffer.Init(RHI::RHIBufferDesc::Constant(
                    sizeof(ClearConstants), RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_ClearCB_" + std::to_string(i)), &initClear) ||
                !s.RasterConstantsBuffer.Init(RHI::RHIBufferDesc::Constant(
                    sizeof(VisBufferSWRasterConstants), RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_RasterCB_" + std::to_string(i)), &initRaster) ||
                !s.DepthExportConstantsBuffer.Init(RHI::RHIBufferDesc::Constant(
                    sizeof(VisBufferDepthExportConstants), RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_DepthExportCB_" + std::to_string(i)), &initExport) ||
                !s.StatsBuffer.Init(RHI::RHIBufferDesc::Structured(
                    4u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_Stats_" + std::to_string(i)))) {
                m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed allocating per-slot buffers.";
                return false;
            }

            if (m_ImageReady) {
                s.ClearImageSpace2Set = pool->AllocateDescriptorSet(m_ClearImageLayout, 0u);
                s.RasterImageSpace2Set = pool->AllocateDescriptorSet(m_RasterImageLayout, 0u);
                s.DepthExportImageSpace8Set = pool->AllocateDescriptorSet(m_DepthExportImageLayout, 0u);
                if (!s.ClearImageSpace2Set || !s.RasterImageSpace2Set || !s.DepthExportImageSpace8Set) {
                    m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed allocating R64_UINT image descriptor sets.";
                    return false;
                }
            }
            if (m_BufferReady) {
                s.ClearBufferSpace2Set = pool->AllocateDescriptorSet(m_ClearBufferLayout, 0u);
                s.RasterBufferSpace2Set = pool->AllocateDescriptorSet(m_RasterBufferLayout, 0u);
                s.DepthExportBufferSpace8Set = pool->AllocateDescriptorSet(m_DepthExportBufferLayout, 0u);
                if (!s.ClearBufferSpace2Set || !s.RasterBufferSpace2Set || !s.DepthExportBufferSpace8Set) {
                    m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed allocating buffer fallback descriptor sets.";
                    return false;
                }
            }

            RHI::RHIPipelineLayout& space8Owner = m_ImageReady ? m_RasterImageLayout : m_RasterBufferLayout;
            s.RasterSpace8Set = pool->AllocateDescriptorSet(space8Owner, 1u);
            if (!s.RasterSpace8Set) {
                m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed allocating space8 descriptor set.";
                return false;
            }
        }
        return true;
    }

    nri::Pipeline* VisBufferSWRasterizer::GetOrCreateDepthExportPipeline(nri::Format depthFormat, bool useBufferFallback) {
        if (useBufferFallback && !m_DepthExportBufferReady) return nullptr;
        if (!useBufferFallback && !m_DepthExportImageReady) return nullptr;

        const uint64_t key = (static_cast<uint64_t>(depthFormat) << 1u) | (useBufferFallback ? 1ull : 0ull);
        if (auto it = m_DepthExportPSOs.find(key); it != m_DepthExportPSOs.end()) {
            return it->second;
        }

        RHI::RHIGraphicsPipelineDesc gfx{};
        gfx.Layout = useBufferFallback ? &m_DepthExportBufferLayout : &m_DepthExportImageLayout;
        gfx.Shaders = useBufferFallback
            ? std::vector<RHI::RHIShaderBytecode>{ m_DepthExportBufferVS, m_DepthExportBufferPS }
            : std::vector<RHI::RHIShaderBytecode>{ m_DepthExportImageVS, m_DepthExportImagePS };
        gfx.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfx.Rasterizer.CullMode = nri::CullMode::NONE;
        gfx.DepthStencil.DepthTestEnable = true;
        gfx.DepthStencil.DepthWriteEnable = true;
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::LESS;
        gfx.DepthStencil.DepthStencilFormat = depthFormat;
        gfx.ColorAttachments = { RHI::RHIBlendAttachmentDesc::Opaque() };
        gfx.ColorAttachmentFormats = { RHI::ToNRIFormat(kVisBufferFormat) };
        gfx.SampleCount = 1u;

        nri::Pipeline* pso = RHI::RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
        if (pso) {
            m_DepthExportPSOs.emplace(key, pso);
        }
        return pso;
    }

    bool VisBufferSWRasterizer::ResolveUseBufferFallback(const VisBufferSWTarget& target, bool& outUseBuffer) const {
        if (target.UseBufferFallback) {
            if (!m_BufferReady || !target.BufferTarget || !target.BufferTarget->IsValid() || !target.BufferTarget->GetUAV()) {
                return false;
            }
            outUseBuffer = true;
            return true;
        }
        if (target.ImageTarget && target.ImageTarget->IsValid() && target.ImageTarget->GetUAV() && m_ImageReady) {
            outUseBuffer = false;
            return true;
        }
        if (target.BufferTarget && target.BufferTarget->IsValid() && target.BufferTarget->GetUAV() && m_BufferReady) {
            outUseBuffer = true;
            return true;
        }
        return false;
    }

    bool VisBufferSWRasterizer::BeginFrame() {
        if (!IsValid()) return false;
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources() || device.GetEpoch() != m_DeviceEpoch) {
            m_Diagnostic = "VISBUFFER_SWRASTER_BEGIN_FRAME: device unavailable or epoch changed.";
            return false;
        }
        if (!m_DescriptorRing.EnsureIdleSlot(true)) {
            m_Diagnostic = "VISBUFFER_SWRASTER_BEGIN_FRAME: EnsureIdleSlot failed.";
            return false;
        }
        m_ActiveSlot = m_DescriptorRing.GetActiveSlotIndex();
        m_Prepared = false;
        m_DepthExportPrepared = false;
        return m_ActiveSlot < m_Slots.size();
    }

    bool VisBufferSWRasterizer::Prepare(const VisBufferSWDispatchInputs& inputs) {
        if (!IsValid()) return false;
        if (inputs.Target.Width == 0u || inputs.Target.Height == 0u) {
            m_Diagnostic = "VISBUFFER_SWRASTER_PREPARE: invalid target dimensions.";
            return false;
        }
        bool useBuffer = false;
        if (!ResolveUseBufferFallback(inputs.Target, useBuffer)) {
            m_Diagnostic = "VISBUFFER_SWRASTER_PREPARE: target unavailable for requested storage path.";
            return false;
        }
        if (!inputs.Instances || !inputs.Instances->IsValid() ||
            !inputs.SelectedClusters || !inputs.SelectedClusters->IsValid() ||
            !inputs.GeometryArena || !inputs.GeometryArena->IsValid()) {
            m_Diagnostic = "VISBUFFER_SWRASTER_PREPARE: invalid geometry arena, instance, or selected cluster buffer.";
            return false;
        }
        if (inputs.UseIndirectQueue &&
            (!inputs.SWClusterQueue || !inputs.SWClusterQueue->IsValid() || !inputs.SWClusterQueue->GetSRV())) {
            m_Diagnostic = "VISBUFFER_SWRASTER_PREPARE: UseIndirectQueue requires valid SWClusterQueue SRV.";
            return false;
        }
        if (inputs.QueueDispatchArgs &&
            (!inputs.QueueDispatchArgs->IsValid() || !inputs.QueueDispatchArgs->GetNative() ||
             inputs.QueueDispatchArgsOffsetBytes + sizeof(nri::DispatchDesc) > inputs.QueueDispatchArgs->GetSize())) {
            m_Diagnostic = "VISBUFFER_SWRASTER_PREPARE: invalid QueueDispatchArgs buffer or offset.";
            return false;
        }

        if (!BeginFrame()) return false;
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        ClearConstants clearC{};
        clearC.Width = inputs.Target.Width;
        clearC.Height = inputs.Target.Height;
        clearC.ClearLo = kVisBuffer64ClearLo;
        clearC.ClearHi = kVisBuffer64ClearHi;
        if (!slot.ClearConstantsBuffer.UpdateData(&clearC, sizeof(clearC))) {
            m_Diagnostic = "VISBUFFER_SWRASTER_PREPARE: failed updating ClearConstantsBuffer.";
            return false;
        }

        VisBufferSWRasterConstants rasterC{};
        rasterC.ViewProjection = inputs.ViewProjection;
        rasterC.ViewportWidth = inputs.Target.Width;
        rasterC.ViewportHeight = inputs.Target.Height;
        rasterC.ClusterBaseOffset = inputs.ClusterBaseOffset;
        rasterC.ClusterCount = inputs.UseIndirectQueue
            ? (inputs.ClusterCount > 0u ? inputs.ClusterCount : 0xFFFFFFFFu)
            : inputs.ClusterCount;
        rasterC.ModeFlags =
            (inputs.UseIndirectQueue ? kVisSWRasterModeIndirectQueue : 0u) |
            (inputs.UseExplicitCullState ? kVisSWRasterModeExplicitCullState : 0u) |
            (m_Desc.EnableStats ? kVisSWRasterModeEnableStats : 0u);
        rasterC.ExplicitCullState =
            (static_cast<uint32_t>(inputs.ExplicitCull) & 3u) |
            (inputs.ExplicitReverseWinding ? 4u : 0u);
        rasterC.TilesX = ComputeVisBuffer64TileCountX(inputs.Target.Width);
        rasterC.CameraPosAndNear = glm::vec4(inputs.CameraPosition, inputs.NearClip);
        if (!slot.RasterConstantsBuffer.UpdateData(&rasterC, sizeof(rasterC))) {
            m_Diagnostic = "VISBUFFER_SWRASTER_PREPARE: failed updating RasterConstantsBuffer.";
            return false;
        }

        bool bindOk = true;
        if (useBuffer) {
            bindOk &= pool->UpdateBufferRange(slot.ClearBufferSpace2Set, 0u, 0u, { inputs.Target.BufferTarget->GetUAV() });
            bindOk &= pool->UpdateBufferRange(slot.RasterBufferSpace2Set, 0u, 0u, { inputs.Target.BufferTarget->GetUAV() });
            bindOk &= pool->UpdateBufferRange(slot.RasterBufferSpace2Set, 1u, 0u, { slot.StatsBuffer.GetUAV() });
        } else {
            bindOk &= pool->UpdateStorageTexture(slot.ClearImageSpace2Set, 0u, 0u, inputs.Target.ImageTarget->GetUAV());
            bindOk &= pool->UpdateStorageTexture(slot.RasterImageSpace2Set, 0u, 0u, inputs.Target.ImageTarget->GetUAV());
            bindOk &= pool->UpdateBufferRange(slot.RasterImageSpace2Set, 1u, 0u, { slot.StatsBuffer.GetUAV() });
        }

        const RHI::RHIBuffer& queueBuf = inputs.SWClusterQueue ? *inputs.SWClusterQueue : m_FallbackQueueDummyBuffer;
        const RHI::RHIBuffer& defArenaBuf = (inputs.DeformedArena && inputs.DeformedArena->IsValid())
            ? *inputs.DeformedArena
            : *inputs.GeometryArena;
        const std::vector<nri::Descriptor*> s8SRVs = {
            inputs.Instances->GetSRV(),
            inputs.SelectedClusters->GetSRV(),
            inputs.GeometryArena->GetSRV(),
            queueBuf.GetSRV(),
            defArenaBuf.GetSRV()
        };
        bindOk &= pool->UpdateBufferRange(slot.RasterSpace8Set, 0u, 0u, s8SRVs);
        if (!bindOk) {
            m_Diagnostic = "VISBUFFER_SWRASTER_PREPARE: descriptor updates failed.";
            return false;
        }

        m_PreparedUseBuffer = useBuffer;
        m_PreparedUseIndirectQueue = inputs.UseIndirectQueue;
        m_PreparedWidth = inputs.Target.Width;
        m_PreparedHeight = inputs.Target.Height;
        m_PreparedClusterCount = inputs.ClusterCount;
        m_PreparedQueueArgsOffset = inputs.QueueDispatchArgsOffsetBytes;

        m_ActiveImageNative = useBuffer ? nullptr : inputs.Target.ImageTarget->GetNative();
        m_ActiveBufferNative = useBuffer ? inputs.Target.BufferTarget->GetNative() : nullptr;
        m_ActiveTargetLease = useBuffer ? inputs.Target.BufferTarget->AcquireLease() : inputs.Target.ImageTarget->AcquireLease();

        m_ActiveInstancesNative = inputs.Instances->GetNative();
        m_ActiveInstancesLease = inputs.Instances->AcquireLease();
        m_ActiveSelectedClustersNative = inputs.SelectedClusters->GetNative();
        m_ActiveSelectedClustersLease = inputs.SelectedClusters->AcquireLease();
        m_ActiveArenaNative = inputs.GeometryArena->GetNative();
        m_ActiveArenaLease = inputs.GeometryArena->AcquireLease();
        const bool hasDistinctDef = inputs.DeformedArena && inputs.DeformedArena->IsValid() &&
                                    inputs.DeformedArena != inputs.GeometryArena;
        m_ActiveDeformedArenaNative = hasDistinctDef ? inputs.DeformedArena->GetNative() : nullptr;
        m_ActiveDeformedArenaLease = hasDistinctDef ? inputs.DeformedArena->AcquireLease() : RHI::RHIResourceLease{};
        m_ActiveSWQueueNative = queueBuf.GetNative();
        m_ActiveSWQueueLease = queueBuf.AcquireLease();

        if (inputs.QueueDispatchArgs) {
            m_ActiveDispatchArgsNative = inputs.QueueDispatchArgs->GetNative();
            m_ActiveDispatchArgsLease = inputs.QueueDispatchArgs->AcquireLease();
        } else {
            m_ActiveDispatchArgsNative = nullptr;
            m_ActiveDispatchArgsLease.Reset();
        }

        m_Prepared = true;
        return true;
    }

    bool VisBufferSWRasterizer::DeclareClearAndRasterReads(RenderGraph& graph,
                                                           std::string_view passName,
                                                           const VisBufferSWDispatchInputs& inputs) const {
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) return false;
        bool useBuffer = false;
        if (!ResolveUseBufferFallback(inputs.Target, useBuffer)) return false;

        if (useBuffer) {
            if (!graph.DeclareBuffer(passName,
                                     inputs.Target.BufferTarget->AcquireLease(),
                                     RHI::RHIAccess::ShaderResourceStorage,
                                     RenderGraph::Access::Write,
                                     false)) {
                return false;
            }
        }

        const auto& slot = m_Slots[m_ActiveSlot];
        if (!graph.DeclareBuffer(passName, slot.ClearConstantsBuffer.AcquireLease(),
                                 RHI::RHIAccess::ConstantBuffer, RenderGraph::Access::Read, true) ||
            !graph.DeclareBuffer(passName, slot.RasterConstantsBuffer.AcquireLease(),
                                 RHI::RHIAccess::ConstantBuffer, RenderGraph::Access::Read, true) ||
            !graph.DeclareBuffer(passName, slot.StatsBuffer.AcquireLease(),
                                 RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false)) {
            return false;
        }
        if (inputs.Instances && inputs.Instances->IsValid()) {
            if (!graph.DeclareBuffer(passName, inputs.Instances->AcquireLease(),
                                     RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true)) {
                return false;
            }
        }
        if (inputs.SelectedClusters && inputs.SelectedClusters->IsValid()) {
            if (!graph.DeclareBuffer(passName, inputs.SelectedClusters->AcquireLease(),
                                     RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true)) {
                return false;
            }
        }
        if (inputs.GeometryArena && inputs.GeometryArena->IsValid()) {
            if (!graph.DeclareBuffer(passName, inputs.GeometryArena->AcquireLease(),
                                     RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true)) {
                return false;
            }
        }
        if (inputs.DeformedArena && inputs.DeformedArena->IsValid() && inputs.DeformedArena != inputs.GeometryArena) {
            if (!graph.DeclareBuffer(passName, inputs.DeformedArena->AcquireLease(),
                                     RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true)) {
                return false;
            }
        }
        const RHI::RHIBuffer& queueBuf = inputs.SWClusterQueue ? *inputs.SWClusterQueue : m_FallbackQueueDummyBuffer;
        if (!graph.DeclareBuffer(passName, queueBuf.AcquireLease(),
                                 RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true)) {
            return false;
        }
        if (inputs.QueueDispatchArgs && inputs.QueueDispatchArgs->IsValid()) {
            if (!graph.DeclareBuffer(passName, inputs.QueueDispatchArgs->AcquireLease(),
                                     RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, true)) {
                return false;
            }
        }
        return true;
    }

    bool VisBufferSWRasterizer::DeclareClearAndRasterPass(RenderGraph& graph,
                                                          std::string_view passName,
                                                          const VisBufferSWDispatchInputs& inputs,
                                                          std::vector<std::string> dependencies) const {
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) return false;
        bool useBuffer = false;
        if (!ResolveUseBufferFallback(inputs.Target, useBuffer)) return false;

        if (!useBuffer) {
            const auto targetRes = graph.Import(
                std::string(passName) + "_Vis64Img",
                inputs.Target.ImageTarget->GetNative(),
                false);
            std::vector<RenderGraph::Use> texUses = {
                { targetRes, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write,
                  RenderGraph::Load::None, RenderGraph::Store::Preserve }
            };
            graph.AddPass(std::string(passName), std::move(texUses), std::move(dependencies));
        } else {
            graph.AddPass(std::string(passName), {}, std::move(dependencies));
        }

        return DeclareClearAndRasterReads(graph, passName, inputs);
    }

    bool VisBufferSWRasterizer::RecordClear(RHI::RHICommandBuffer& commands) {
        if (!IsValid() || !m_Prepared || m_ActiveSlot >= m_Slots.size() || !commands.IsRecording()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        commands.KeepAlive(m_ActiveTargetLease);
        commands.KeepAlive(slot.ClearConstantsBuffer.AcquireLease());
        commands.KeepAlive(slot.StatsBuffer.AcquireLease());

        const bool insideValidatedGraph = RHI::RHIDevice::Get().GetResources().HasAccessValidator(commands.GetNative());
        if (!insideValidatedGraph) {
            if (m_PreparedUseBuffer && m_ActiveBufferNative) {
                commands.TransitionBuffer(m_ActiveBufferNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceStorage,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
            } else if (!m_PreparedUseBuffer && m_ActiveImageNative) {
                commands.TransitionTexture(m_ActiveImageNative,
                                           RHI::RHIResourceLayout::Undefined,
                                           RHI::RHIResourceLayout::ShaderResourceStorage);
            }
            commands.TransitionBuffer(slot.StatsBuffer.GetNative(),
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }

        pool->Bind(commands.GetNative());

        RHI::RHIPipelineLayout& clearLayout = m_PreparedUseBuffer ? m_ClearBufferLayout : m_ClearImageLayout;
        nri::Pipeline* clearPSO = m_PreparedUseBuffer ? m_ClearBufferPSO : m_ClearImagePSO;
        nri::DescriptorSet* clearSet = m_PreparedUseBuffer ? slot.ClearBufferSpace2Set : slot.ClearImageSpace2Set;
        if (!clearPSO || !clearSet) return false;

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, clearLayout);
        commands.SetPipeline(clearPSO);
        commands.SetRootDescriptor(0u, slot.ClearConstantsBuffer.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, clearSet, nri::BindPoint::COMPUTE);

        const uint32_t tilesX = ComputeVisBuffer64TileCountX(m_PreparedWidth);
        const uint32_t tilesY = ComputeVisBuffer64TileCountY(m_PreparedHeight);
        commands.Dispatch(tilesX, tilesY, 1u);

        if (m_Desc.EnableStats) {
            commands.KeepAlive(slot.RasterConstantsBuffer.AcquireLease());
            commands.KeepAlive(m_ActiveInstancesLease);
            commands.KeepAlive(m_ActiveSelectedClustersLease);
            commands.KeepAlive(m_ActiveArenaLease);
            commands.KeepAlive(m_ActiveSWQueueLease);
            if (!insideValidatedGraph) {
                commands.TransitionBuffer(m_ActiveInstancesNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
                commands.TransitionBuffer(m_ActiveSelectedClustersNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
                commands.TransitionBuffer(m_ActiveArenaNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
                if (m_ActiveDeformedArenaNative) {
                    commands.TransitionBuffer(m_ActiveDeformedArenaNative,
                                              RHI::RHIAccess::None,
                                              RHI::RHIAccess::ShaderResourceRead,
                                              RHI::RHIPipelineStage::None,
                                              RHI::RHIPipelineStage::ComputeShader);
                }
                commands.TransitionBuffer(m_ActiveSWQueueNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
            }

            RHI::RHIPipelineLayout& rasterLayout = m_PreparedUseBuffer ? m_RasterBufferLayout : m_RasterImageLayout;
            nri::Pipeline* clearStatsPSO = m_PreparedUseBuffer ? m_ClearStatsBufferPSO : m_ClearStatsImagePSO;
            nri::DescriptorSet* rasterS2 = m_PreparedUseBuffer ? slot.RasterBufferSpace2Set : slot.RasterImageSpace2Set;
            if (!clearStatsPSO || !rasterS2 || !slot.RasterSpace8Set) return false;

            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, rasterLayout);
            commands.SetPipeline(clearStatsPSO);
            commands.SetRootDescriptor(0u, slot.RasterConstantsBuffer.GetCBV(), 0u, nri::BindPoint::COMPUTE);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, rasterS2, nri::BindPoint::COMPUTE);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.RasterSpace8Set, nri::BindPoint::COMPUTE);
            commands.Dispatch(1u, 1u, 1u);
        }

        return true;
    }

    bool VisBufferSWRasterizer::RecordRaster(RHI::RHICommandBuffer& commands) {
        if (!IsValid() || !m_Prepared || m_ActiveSlot >= m_Slots.size() || !commands.IsRecording()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        commands.KeepAlive(m_ActiveTargetLease);
        commands.KeepAlive(slot.RasterConstantsBuffer.AcquireLease());
        commands.KeepAlive(slot.StatsBuffer.AcquireLease());
        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(m_ActiveSelectedClustersLease);
        commands.KeepAlive(m_ActiveArenaLease);
        if (m_ActiveDeformedArenaLease.IsLive()) {
            commands.KeepAlive(m_ActiveDeformedArenaLease);
        }
        commands.KeepAlive(m_ActiveSWQueueLease);
        if (m_ActiveDispatchArgsNative) {
            commands.KeepAlive(m_ActiveDispatchArgsLease);
        }

        const bool insideValidatedGraph = RHI::RHIDevice::Get().GetResources().HasAccessValidator(commands.GetNative());
        if (!insideValidatedGraph) {
            if (m_ActiveDispatchArgsNative) {
                commands.TransitionBuffer(m_ActiveDispatchArgsNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ArgumentBuffer,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::Indirect);
            }
            if (!m_Desc.EnableStats) {
                commands.TransitionBuffer(m_ActiveInstancesNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
                commands.TransitionBuffer(m_ActiveSelectedClustersNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
                commands.TransitionBuffer(m_ActiveArenaNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
                if (m_ActiveDeformedArenaNative) {
                    commands.TransitionBuffer(m_ActiveDeformedArenaNative,
                                              RHI::RHIAccess::None,
                                              RHI::RHIAccess::ShaderResourceRead,
                                              RHI::RHIPipelineStage::None,
                                              RHI::RHIPipelineStage::ComputeShader);
                }
                commands.TransitionBuffer(m_ActiveSWQueueNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
            }
        }

        if (m_PreparedUseBuffer && m_ActiveBufferNative) {
            commands.TransitionBuffer(m_ActiveBufferNative,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader,
                                      RHI::RHIPipelineStage::ComputeShader);
        } else if (!m_PreparedUseBuffer && m_ActiveImageNative) {
            commands.TransitionTexture(m_ActiveImageNative,
                                       RHI::RHIResourceLayout::ShaderResourceStorage,
                                       RHI::RHIResourceLayout::ShaderResourceStorage);
        }
        commands.TransitionBuffer(slot.StatsBuffer.GetNative(),
                                  RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader,
                                  RHI::RHIPipelineStage::ComputeShader);

        RHI::RHIPipelineLayout& rasterLayout = m_PreparedUseBuffer ? m_RasterBufferLayout : m_RasterImageLayout;
        nri::Pipeline* rasterPSO = m_PreparedUseBuffer ? m_RasterBufferPSO : m_RasterImagePSO;
        nri::DescriptorSet* rasterS2 = m_PreparedUseBuffer ? slot.RasterBufferSpace2Set : slot.RasterImageSpace2Set;
        if (!rasterPSO || !rasterS2 || !slot.RasterSpace8Set) return false;

        pool->Bind(commands.GetNative());
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, rasterLayout);
        commands.SetPipeline(rasterPSO);
        commands.SetRootDescriptor(0u, slot.RasterConstantsBuffer.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, rasterS2, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.RasterSpace8Set, nri::BindPoint::COMPUTE);

        if (m_ActiveDispatchArgsNative) {
            commands.DispatchIndirect(*m_ActiveDispatchArgsNative, m_PreparedQueueArgsOffset);
        } else if (m_PreparedClusterCount > 0u) {
            commands.Dispatch(m_PreparedClusterCount, 1u, 1u);
        }

        return true;
    }

    bool VisBufferSWRasterizer::RecordClearAndRaster(RHI::RHICommandBuffer& commands) {
        return RecordClear(commands) && RecordRaster(commands);
    }

    bool VisBufferSWRasterizer::PrepareDepthExport(const VisBufferDepthExportInputs& inputs,
                                                   bool advanceFrameSlot) {
        if (!IsValid() || !HasDepthExportPipelines()) return false;
        if (inputs.Source64.Width == 0u || inputs.Source64.Height == 0u) {
            m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: invalid target dimensions.";
            return false;
        }
        bool useBuffer = false;
        if (!ResolveUseBufferFallback(inputs.Source64, useBuffer)) {
            m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: Source64 target invalid.";
            return false;
        }
        if (useBuffer && (!inputs.Source64.BufferTarget->GetSRV() || !m_DepthExportBufferReady)) {
            m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: BufferFallback SRV or pipeline unavailable.";
            return false;
        }
        if (!useBuffer && (!inputs.Source64.ImageTarget->GetUAV() || !m_DepthExportImageReady)) {
            m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: R64_UINT UAV or pipeline unavailable.";
            return false;
        }
        if (!inputs.VisBuffer || !inputs.VisBuffer->IsValid() || !inputs.VisBuffer->GetRTV()) {
            m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: VisBuffer RTV invalid.";
            return false;
        }
        nri::Descriptor* dsv = inputs.SceneDepthDSVOverride
            ? inputs.SceneDepthDSVOverride
            : (inputs.SceneDepth ? inputs.SceneDepth->GetDSV() : nullptr);
        if (!dsv) {
            m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: SceneDepth DSV invalid.";
            return false;
        }

        if (advanceFrameSlot) {
            if (!BeginFrame()) return false;
        } else {
            auto& device = RHI::RHIDevice::Get();
            if (!device.CanCreateResources() || device.GetEpoch() != m_DeviceEpoch || m_ActiveSlot >= m_Slots.size()) {
                m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: invalid frame slot.";
                return false;
            }
        }

        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        VisBufferDepthExportConstants cb{};
        cb.Width = inputs.Source64.Width;
        cb.Height = inputs.Source64.Height;
        cb.TilesX = ComputeVisBuffer64TileCountX(inputs.Source64.Width);
        cb.Flags = 0u;
        if (!slot.DepthExportConstantsBuffer.UpdateData(&cb, sizeof(cb))) {
            m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: failed updating DepthExportConstantsBuffer.";
            return false;
        }

        bool bindOk = false;
        if (useBuffer) {
            bindOk = slot.DepthExportBufferSpace8Set != nullptr &&
                     pool->UpdateBufferRange(slot.DepthExportBufferSpace8Set, 0u, 0u, { inputs.Source64.BufferTarget->GetSRV() });
        } else {
            bindOk = slot.DepthExportImageSpace8Set != nullptr &&
                     pool->UpdateStorageTexture(slot.DepthExportImageSpace8Set, 0u, 0u, inputs.Source64.ImageTarget->GetUAV());
        }
        if (!bindOk) {
            m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: failed updating space8 descriptors.";
            return false;
        }

        m_DepthExportUseBuffer = useBuffer;
        m_ActiveExportImageNative = useBuffer ? nullptr : inputs.Source64.ImageTarget->GetNative();
        m_ActiveExportBufferNative = useBuffer ? inputs.Source64.BufferTarget->GetNative() : nullptr;
        m_ActiveExportSourceLease = useBuffer
            ? inputs.Source64.BufferTarget->AcquireLease()
            : inputs.Source64.ImageTarget->AcquireLease();
        m_DepthExportPrepared = true;
        return true;
    }

    bool VisBufferSWRasterizer::DeclareDepthExportReads(RenderGraph& graph,
                                                        std::string_view passName,
                                                        const VisBufferDepthExportInputs& inputs) const {
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) return false;
        bool useBuffer = false;
        if (!ResolveUseBufferFallback(inputs.Source64, useBuffer)) return false;

        const auto& slot = m_Slots[m_ActiveSlot];
        if (!graph.DeclareBuffer(passName, slot.DepthExportConstantsBuffer.AcquireLease(),
                                 RHI::RHIAccess::ConstantBuffer, RenderGraph::Access::Read, true)) {
            return false;
        }
        if (useBuffer) {
            if (!graph.DeclareBuffer(passName, inputs.Source64.BufferTarget->AcquireLease(),
                                     RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true)) {
                return false;
            }
        }
        return true;
    }

    bool VisBufferSWRasterizer::DeclareDepthExportPass(RenderGraph& graph,
                                                       std::string_view passName,
                                                       RenderGraph::Resource visBufferRes,
                                                       RenderGraph::Resource sceneDepthRes,
                                                       RenderGraph::Resource swImageRes,
                                                       const VisBufferDepthExportInputs& inputs,
                                                       std::vector<std::string> dependencies) const {
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) return false;
        bool useBuffer = false;
        if (!ResolveUseBufferFallback(inputs.Source64, useBuffer)) return false;

        std::vector<RenderGraph::Use> uses = {
            { visBufferRes, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Load },
            { sceneDepthRes, RHI::RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Load }
        };
        if (!useBuffer && swImageRes != UINT32_MAX) {
            uses.push_back({ swImageRes, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None });
        }
        graph.AddPass(std::string(passName), std::move(uses), std::move(dependencies));
        return DeclareDepthExportReads(graph, passName, inputs);
    }

    bool VisBufferSWRasterizer::RecordDepthExport(RHI::RHICommandBuffer& commands,
                                                  const VisBufferDepthExportInputs& inputs,
                                                  bool manageRenderingPass) {
        if (!IsValid() || !m_DepthExportPrepared || m_ActiveSlot >= m_Slots.size() || !commands.IsRecording()) {
            return false;
        }
        if (!inputs.VisBuffer || !inputs.VisBuffer->IsValid() || !inputs.VisBuffer->GetRTV()) return false;
        nri::Descriptor* dsv = inputs.SceneDepthDSVOverride
            ? inputs.SceneDepthDSVOverride
            : (inputs.SceneDepth ? inputs.SceneDepth->GetDSV() : nullptr);
        if (!dsv) return false;

        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        nri::Pipeline* pso = GetOrCreateDepthExportPipeline(inputs.DepthFormat, m_DepthExportUseBuffer);
        if (!pso) return false;

        commands.KeepAlive(m_ActiveExportSourceLease);
        commands.KeepAlive(slot.DepthExportConstantsBuffer.AcquireLease());
        commands.KeepAlive(inputs.VisBuffer->AcquireLease());
        if (inputs.SceneDepth && inputs.SceneDepth->IsValid()) {
            commands.KeepAlive(inputs.SceneDepth->AcquireLease());
        }

        const bool insideValidatedGraph = RHI::RHIDevice::Get().GetResources().HasAccessValidator(commands.GetNative());
        if (!insideValidatedGraph) {
            if (m_DepthExportUseBuffer && m_ActiveExportBufferNative) {
                commands.TransitionBuffer(m_ActiveExportBufferNative,
                                          RHI::RHIAccess::ShaderResourceStorage,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::ComputeShader,
                                          RHI::RHIPipelineStage::FragmentShader);
            } else if (!m_DepthExportUseBuffer && m_ActiveExportImageNative) {
                commands.TransitionTexture(m_ActiveExportImageNative,
                                           RHI::RHIResourceLayout::ShaderResourceStorage,
                                           RHI::RHIResourceLayout::ShaderResourceStorage);
            }
            if (manageRenderingPass) {
                commands.TransitionTexture(inputs.VisBuffer->GetNative(),
                                           RHI::RHIResourceLayout::Undefined,
                                           RHI::RHIResourceLayout::ColorAttachment);
                if (inputs.SceneDepth && inputs.SceneDepth->IsValid()) {
                    commands.TransitionTexture(inputs.SceneDepth->GetNative(),
                                               RHI::RHIResourceLayout::Undefined,
                                               RHI::RHIResourceLayout::DepthStencilWrite);
                }
            }
        }

        if (manageRenderingPass) {
            nri::AttachmentDesc vc{};
            vc.descriptor = inputs.VisBuffer->GetRTV();
            vc.loadOp = nri::LoadOp::LOAD;
            vc.storeOp = nri::StoreOp::STORE;

            nri::AttachmentDesc vd{};
            vd.descriptor = dsv;
            vd.loadOp = nri::LoadOp::LOAD;
            vd.storeOp = nri::StoreOp::STORE;

            nri::RenderingDesc rd{};
            rd.colors = &vc;
            rd.colorNum = 1u;
            rd.depth = vd;
            commands.BeginRendering(rd);
        }

        RHI::RHIPipelineLayout& layout = m_DepthExportUseBuffer ? m_DepthExportBufferLayout : m_DepthExportImageLayout;
        nri::DescriptorSet* s8Set = m_DepthExportUseBuffer ? slot.DepthExportBufferSpace8Set : slot.DepthExportImageSpace8Set;
        if (!s8Set) {
            if (manageRenderingPass) commands.EndRendering();
            return false;
        }

        pool->Bind(commands.GetNative());
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, layout);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, s8Set, nri::BindPoint::GRAPHICS);
        commands.SetRootDescriptor(0u, slot.DepthExportConstantsBuffer.GetCBV(), 0u, nri::BindPoint::GRAPHICS);
        commands.SetViewport({
            0.0f, 0.0f,
            static_cast<float>(inputs.Source64.Width),
            static_cast<float>(inputs.Source64.Height),
            0.0f, 1.0f
        });
        commands.SetScissor({
            0, 0,
            static_cast<nri::Dim_t>(inputs.Source64.Width),
            static_cast<nri::Dim_t>(inputs.Source64.Height)
        });
        commands.SetPipeline(pso);
        commands.Draw(3u, 1u, 0u, 0u);

        if (manageRenderingPass) {
            commands.EndRendering();
        }
        return true;
    }

    void VisBufferSWRasterizer::StampCompletion(RHI::RHICompletionToken token) {
        if (m_DescriptorRing.IsValid()) {
            m_DescriptorRing.StampActiveCompletion(token);
        }
        m_Prepared = false;
        m_DepthExportPrepared = false;
    }

    bool VisBufferSWRasterizer::ReadbackStats(VisBufferSWRasterStats& outStats) const {
        outStats = {};
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) return false;
        auto& device = RHI::RHIDevice::Get();
        if (!device.WaitIdle()) return false;

        const auto& statsBuf = m_Slots[m_ActiveSlot].StatsBuffer;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = sizeof(VisBufferSWRasterStats);
        rbDesc.Usage = RHI::RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "SWRasterStatsReadback";
        RHI::RHIBuffer rb;
        RHI::RHICommandBuffer cmd;
        if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;
        cmd.KeepAlive(statsBuf.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionBuffer(statsBuf.GetNative(),
                             RHI::RHIAccess::ShaderResourceStorage,
                             RHI::RHIAccess::CopySource,
                             RHI::RHIPipelineStage::ComputeShader,
                             RHI::RHIPipelineStage::Copy);
        cmd.CopyBuffer(*rb.GetNative(), 0ull, *statsBuf.GetNative(), 0ull, sizeof(VisBufferSWRasterStats));
        cmd.TransitionBuffer(statsBuf.GetNative(),
                             RHI::RHIAccess::CopySource,
                             RHI::RHIAccess::ShaderResourceStorage,
                             RHI::RHIPipelineStage::Copy,
                             RHI::RHIPipelineStage::ComputeShader);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
        const void* ptr = rb.Map(0ull, sizeof(VisBufferSWRasterStats));
        if (!ptr) return false;
        std::memcpy(&outStats, ptr, sizeof(VisBufferSWRasterStats));
        rb.Unmap();
        return true;
    }

    bool VisBufferSWRasterizer::ReadbackVisBuffer64(const VisBufferSWTarget& target,
                                                    std::vector<uint64_t>& outLinearPixels) const {
        outLinearPixels.clear();
        if (!IsValid() || target.Width == 0u || target.Height == 0u) return false;
        bool useBuffer = false;
        if (!ResolveUseBufferFallback(target, useBuffer)) return false;

        auto& device = RHI::RHIDevice::Get();
        if (!device.WaitIdle()) return false;

        const uint64_t linearCount = static_cast<uint64_t>(target.Width) * static_cast<uint64_t>(target.Height);
        outLinearPixels.resize(static_cast<size_t>(linearCount));

        if (useBuffer) {
            const uint64_t swizzledCount = ComputeVisBuffer64SwizzledElementCount(target.Width, target.Height);
            const uint64_t totalBytes = swizzledCount * sizeof(uint64_t);
            if (target.BufferTarget->GetSize() < totalBytes) return false;

            RHI::RHIBufferDesc rbDesc{};
            rbDesc.Size = totalBytes;
            rbDesc.Usage = RHI::RHIBufferUsage::None;
            rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
            rbDesc.DebugName = "VisBuffer64BufReadback";
            RHI::RHIBuffer rb;
            RHI::RHICommandBuffer cmd;
            if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;
            cmd.KeepAlive(target.BufferTarget->AcquireLease());
            cmd.KeepAlive(rb.AcquireLease());
            cmd.TransitionBuffer(target.BufferTarget->GetNative(),
                                 RHI::RHIAccess::ShaderResourceStorage,
                                 RHI::RHIAccess::CopySource,
                                 RHI::RHIPipelineStage::ComputeShader,
                                 RHI::RHIPipelineStage::Copy);
            cmd.CopyBuffer(*rb.GetNative(), 0ull, *target.BufferTarget->GetNative(), 0ull, totalBytes);
            cmd.TransitionBuffer(target.BufferTarget->GetNative(),
                                 RHI::RHIAccess::CopySource,
                                 RHI::RHIAccess::ShaderResourceStorage,
                                 RHI::RHIPipelineStage::Copy,
                                 RHI::RHIPipelineStage::ComputeShader);
            if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

            const auto* src = static_cast<const uint64_t*>(rb.Map(0ull, totalBytes));
            if (!src) return false;
            for (uint32_t y = 0u; y < target.Height; ++y) {
                for (uint32_t x = 0u; x < target.Width; ++x) {
                    const uint64_t swzIdx = ComputeVisBuffer64SwizzleIndex(x, y, target.Width);
                    outLinearPixels[static_cast<size_t>(y) * target.Width + x] = src[swzIdx];
                }
            }
            rb.Unmap();
            return true;
        }

        const uint32_t rowAlign = std::max<uint32_t>(
            256u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint64_t rawRowBytes = static_cast<uint64_t>(target.Width) * sizeof(uint64_t);
        const uint64_t rowPitch = (rawRowBytes + rowAlign - 1ull) & ~static_cast<uint64_t>(rowAlign - 1ull);
        const uint64_t slicePitch = rowPitch * static_cast<uint64_t>(target.Height);

        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = slicePitch;
        rbDesc.Usage = RHI::RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "VisBuffer64ImgReadback";
        RHI::RHIBuffer rb;
        RHI::RHICommandBuffer cmd;
        if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;
        cmd.KeepAlive(target.ImageTarget->AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(target.ImageTarget->GetNative(),
                              RHI::RHIResourceLayout::ShaderResourceStorage,
                              RHI::RHIResourceLayout::CopySource);

        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = static_cast<uint32_t>(rowPitch);
        dl.slicePitch = static_cast<uint32_t>(slicePitch);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(target.Width);
        region.height = static_cast<nri::Dim_t>(target.Height);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *target.ImageTarget->GetNative(), region);
        cmd.TransitionTexture(target.ImageTarget->GetNative(),
                              RHI::RHIResourceLayout::CopySource,
                              RHI::RHIResourceLayout::ShaderResourceStorage);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const auto* srcBytes = static_cast<const uint8_t*>(rb.Map(0ull, slicePitch));
        if (!srcBytes) return false;
        for (uint32_t y = 0u; y < target.Height; ++y) {
            std::memcpy(
                outLinearPixels.data() + static_cast<size_t>(y) * target.Width,
                srcBytes + static_cast<size_t>(y) * rowPitch,
                static_cast<size_t>(rawRowBytes));
        }
        rb.Unmap();
        return true;
    }

} // namespace Kite
