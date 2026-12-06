#include "VisBufferSWRasterizerInternal.hpp"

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
        m_ActiveDeformedArenaNative = nullptr;
        m_ActiveVGPagePoolNative = nullptr;
        m_ActiveSWQueueNative = nullptr;
        m_ActiveDispatchArgsNative = nullptr;

        m_ActiveTargetLease.Reset();
        m_ActiveExportSourceLease.Reset();
        m_ActiveInstancesLease.Reset();
        m_ActiveSelectedClustersLease.Reset();
        m_ActiveArenaLease.Reset();
        m_ActiveDeformedArenaLease.Reset();
        m_ActiveVGPagePoolLease.Reset();
        m_ActiveSWQueueLease.Reset();
        m_ActiveDispatchArgsLease.Reset();
        ShutdownProgrammable();
        ShutdownTessellation();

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

            nri::DescriptorRangeDesc s8Range{ 0u, 6u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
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

        if (m_ImageReady || m_BufferReady) {
            (void)CreateProgrammablePipelines();
            (void)CreateTessellationPipelines();
        }
        return m_ImageReady || m_BufferReady;
    }

    bool VisBufferSWRasterizer::InitSlots() {
        RHI::RHIDescriptorRingDesc ringDesc{};
        ringDesc.MinSlots = m_Desc.FrameSlotCount;
        ringDesc.MaxSlots = m_Desc.FrameSlotCount;
        if (m_ProgImageReady || m_ProgBufferReady || m_TessImageReady || m_TessBufferReady) {
            const uint32_t space9SetsPerSlot =
                ((m_ProgImageReady || m_ProgBufferReady) ? 1u : 0u) +
                ((m_TessImageReady || m_TessBufferReady) ? 1u : 0u);
            ringDesc.PoolDesc = RHI::RHIDescriptorPoolDesc::Tier2Bindless(
                space9SetsPerSlot * (m_Space9Budget.MaxTextures2D + m_Space9Budget.MaxTexturesCube + 64u),
                40u);
            ringDesc.PoolDesc.MaxStorageTextures = 24u;
            ringDesc.PoolDesc.MaxStructuredBuffers = 96u;
            ringDesc.PoolDesc.MaxStorageStructuredBuffers = 36u;
            ringDesc.PoolDesc.MaxConstantBuffers = 24u;
            ringDesc.PoolDesc.MaxSamplers = space9SetsPerSlot * std::max(32u, m_Space9Budget.MaxSamplers + 8u);
        } else {
            ringDesc.PoolDesc.MaxDescriptorSets = 12u;
            ringDesc.PoolDesc.MaxStorageTextures = 12u;
            ringDesc.PoolDesc.MaxStructuredBuffers = 32u;
            ringDesc.PoolDesc.MaxStorageStructuredBuffers = 16u;
            ringDesc.PoolDesc.MaxConstantBuffers = 12u;
        }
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
                !s.ProgRasterConstantsBuffer.Init(RHI::RHIBufferDesc::Constant(
                    sizeof(VisBufferSWRasterConstants), RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_ProgRasterCB_" + std::to_string(i)), &initRaster) ||
                !s.TessConstantsBuffer.Init(RHI::RHIBufferDesc::Constant(
                    sizeof(VisBufferSWRasterConstants), RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_TessCB_" + std::to_string(i)), &initRaster) ||
                !s.DepthExportConstantsBuffer.Init(RHI::RHIBufferDesc::Constant(
                    sizeof(VisBufferDepthExportConstants), RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_DepthExportCB_" + std::to_string(i)), &initExport) ||
                !s.StatsBuffer.Init(RHI::RHIBufferDesc::Structured(
                    4u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_Stats_" + std::to_string(i))) ||
                !s.TessStatsBuffer.Init(RHI::RHIBufferDesc::Structured(
                    4u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_TessStats_" + std::to_string(i)))) {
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

            if (m_ProgImageReady) {
                s.ProgRasterImageSpace2Set = pool->AllocateDescriptorSet(m_ProgRasterImageLayout, 0u);
                if (!s.ProgRasterImageSpace2Set) {
                    m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed allocating programmable image space2 set.";
                    return false;
                }
            }
            if (m_ProgBufferReady) {
                s.ProgRasterBufferSpace2Set = pool->AllocateDescriptorSet(m_ProgRasterBufferLayout, 0u);
                if (!s.ProgRasterBufferSpace2Set) {
                    m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed allocating programmable buffer space2 set.";
                    return false;
                }
            }
            if (m_ProgImageReady || m_ProgBufferReady) {
                RHI::RHIPipelineLayout& progOwner = m_ProgImageReady ? m_ProgRasterImageLayout : m_ProgRasterBufferLayout;
                s.ProgRasterSpace8Set = pool->AllocateDescriptorSet(progOwner, 1u);
                s.ProgRasterSpace9Set = pool->AllocateDescriptorSet(progOwner, 2u);
                if (!s.ProgRasterSpace8Set || !s.ProgRasterSpace9Set) {
                    m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed allocating programmable space8/space9 sets.";
                    return false;
                }
            }
            if (m_TessImageReady) {
                s.TessImageSpace2Set = pool->AllocateDescriptorSet(m_ProgRasterImageLayout, 0u);
                if (!s.TessImageSpace2Set) {
                    m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed allocating tessellation image space2 set.";
                    return false;
                }
            }
            if (m_TessBufferReady) {
                s.TessBufferSpace2Set = pool->AllocateDescriptorSet(m_ProgRasterBufferLayout, 0u);
                if (!s.TessBufferSpace2Set) {
                    m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed allocating tessellation buffer space2 set.";
                    return false;
                }
            }
            if (m_TessImageReady || m_TessBufferReady) {
                RHI::RHIPipelineLayout& tessOwner = m_TessImageReady ? m_ProgRasterImageLayout : m_ProgRasterBufferLayout;
                s.TessSpace8Set = pool->AllocateDescriptorSet(tessOwner, 1u);
                s.TessSpace9Set = pool->AllocateDescriptorSet(tessOwner, 2u);
                if (!s.TessSpace8Set || !s.TessSpace9Set) {
                    m_Diagnostic = "VISBUFFER_SWRASTER_INIT: failed allocating tessellation space8/space9 sets.";
                    return false;
                }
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
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER;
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
        m_ProgPrepared = false;
        m_TessPrepared = false;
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
            (m_Desc.EnableStats ? kVisSWRasterModeEnableStats : 0u) |
            (inputs.DisableEarlyZ ? kVisSWRasterModeDisableEarlyZ : 0u);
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
        const RHI::RHIBuffer& vgPagePoolBuf = (inputs.VGPagePool && inputs.VGPagePool->IsValid())
            ? *inputs.VGPagePool
            : *inputs.GeometryArena;
        const std::array<nri::Descriptor*, 6> s8SRVs = {
            inputs.Instances->GetSRV(),
            inputs.SelectedClusters->GetSRV(),
            inputs.GeometryArena->GetSRV(),
            queueBuf.GetSRV(),
            defArenaBuf.GetSRV(),
            vgPagePoolBuf.GetSRV()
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
        const bool hasDistinctVG = inputs.VGPagePool && inputs.VGPagePool->IsValid() &&
                                   inputs.VGPagePool != inputs.GeometryArena;
        m_ActiveVGPagePoolNative = hasDistinctVG ? inputs.VGPagePool->GetNative() : nullptr;
        m_ActiveVGPagePoolLease = hasDistinctVG ? inputs.VGPagePool->AcquireLease() : RHI::RHIResourceLease{};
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
        if (inputs.VGPagePool && inputs.VGPagePool->IsValid() && inputs.VGPagePool != inputs.GeometryArena) {
            if (!graph.DeclareBuffer(passName, inputs.VGPagePool->AcquireLease(),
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

} // namespace Kite
