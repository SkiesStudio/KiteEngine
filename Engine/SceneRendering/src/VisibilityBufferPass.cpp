#include <Axle/VisibilityBufferPass.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIVertexLayout.hpp>
#include "VisBufferRasterSource.hpp"
#include "VisBufferResolveSource.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <unordered_set>

namespace Axle {
    namespace {
        uint64_t MakeRasterPSOKey(nri::Format depthFormat, CullMode cullMode, bool reverseWinding, bool indirectLookupStream) {
            uint64_t key = static_cast<uint64_t>(depthFormat);
            key |= (static_cast<uint64_t>(cullMode) << 16u);
            key |= (static_cast<uint64_t>(reverseWinding ? 1u : 0u) << 24u);
            key |= (static_cast<uint64_t>(indirectLookupStream ? 1u : 0u) << 25u);
            return key;
        }
    } // namespace

    VisibilityBufferPass::~VisibilityBufferPass() {
        Shutdown();
    }

    bool VisibilityBufferPass::IsValid() const {
        return m_Initialized &&
               m_RasterLayout.IsValid() &&
               m_ResolveLayout.IsValid() &&
               m_ResolvePSO != nullptr &&
               m_DescriptorRing.IsValid() &&
               !m_Slots.empty();
    }

    bool VisibilityBufferPass::Init(const VisibilityBufferPassDesc& desc) {
        Shutdown();
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources()) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: RHI device unavailable.";
            return false;
        }

        m_Desc = desc;
        m_Desc.FrameSlotCount = std::clamp(m_Desc.FrameSlotCount, 1u, 8u);
        m_Desc.MaxDrawRecords = std::clamp(m_Desc.MaxDrawRecords, 64u, kVisBufferMaxDrawRecords);

        auto& bindless = RHI::RHIBindlessRegistry::Get();
        m_Space9Budget = bindless.IsInitialized()
            ? bindless.GetTierBudget()
            : RHI::RHIBindlessRegistry::EvaluateTierBudget(device.GetCapabilities());
        if (!m_Space9Budget.Supported) {
            m_Space9Budget.MaxTextures2D = 256u;
            m_Space9Budget.MaxTexturesCube = 8u;
            m_Space9Budget.MaxSamplers = RHI::kBindlessMaxSamplers;
            m_Space9Budget.MaxMaterials = 64u;
        }

        if (!CreateFallbackResources() || !CreatePipelineLayouts() || !CompileShaders() || !InitSlots()) {
            Shutdown();
            return false;
        }

        m_DeviceEpoch = device.GetEpoch();
        m_Initialized = true;
        m_PreparedFrame = false;
        m_Diagnostic.clear();
        return true;
    }

    void VisibilityBufferPass::Shutdown() {
        m_PreparedFrame = false;
        m_PreparedRecordCount = 0u;
        m_ActiveInstancesLease.Reset();
        m_ActiveDrawRecordsLease.Reset();
        m_ActiveInstancesSRV = nullptr;

        m_Slots.clear();
        m_DescriptorRing.Shutdown();
        m_RasterPSOs.clear();
        m_ResolvePSO = nullptr;
        m_RasterVSDirect = {};
        m_RasterVSIndirect = {};
        m_RasterPS = {};
        m_ResolveCS = {};
        m_RasterLayout.Shutdown();
        m_ResolveLayout.Shutdown();

        m_FallbackSceneCB.Shutdown();
        m_FallbackLightCB.Shutdown();
        m_FallbackCascadeCB.Shutdown();
        m_FallbackLocalShadowCB.Shutdown();
        m_FallbackProbeCB.Shutdown();
        m_FallbackFroxelCB.Shutdown();
        m_FallbackDDGICB.Shutdown();
        m_FallbackZeroUIntBuf.Shutdown();
        m_FallbackFloatUAV.Shutdown();
        m_FallbackUIntSRV.Shutdown();
        m_FallbackUIntUAV.Shutdown();
        m_FallbackDepthSRV.Shutdown();

        m_Initialized = false;
        m_DeviceEpoch = 0ull;
    }

    bool VisibilityBufferPass::CreateFallbackResources() {
        constexpr uint32_t kFallbackCBSize = 4096u;
        constexpr uint32_t kFallbackStructuredCount = 64u;
        constexpr uint32_t kFallbackStructuredStride = 256u;
        std::vector<uint8_t> zeros(
            std::max<size_t>(kFallbackCBSize, static_cast<size_t>(kFallbackStructuredCount) * kFallbackStructuredStride),
            0u);
        auto makeCB = [&](RHI::RHIBuffer& buf, const char* name) {
            return buf.Init(RHI::RHIBufferDesc::Constant(kFallbackCBSize, RHI::RHIMemoryLocation::HostUpload, name), zeros.data());
        };
        if (!makeCB(m_FallbackSceneCB, "VisFallbackSceneCB") ||
            !makeCB(m_FallbackLightCB, "VisFallbackLightCB") ||
            !makeCB(m_FallbackCascadeCB, "VisFallbackCascadeCB") ||
            !makeCB(m_FallbackLocalShadowCB, "VisFallbackLocalShadowCB") ||
            !makeCB(m_FallbackProbeCB, "VisFallbackProbeCB") ||
            !makeCB(m_FallbackFroxelCB, "VisFallbackFroxelCB") ||
            !makeCB(m_FallbackDDGICB, "VisFallbackDDGICB") ||
            !m_FallbackZeroUIntBuf.Init(RHI::RHIBufferDesc::Structured(
                kFallbackStructuredCount, kFallbackStructuredStride, false, RHI::RHIMemoryLocation::HostUpload, "VisFallbackStructured"), zeros.data())) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating fallback constant/structured buffers.";
            return false;
        }

        RHI::RHITextureDesc floatUAVDesc = RHI::RHITextureDesc::StorageTexture2D(
            1u, 1u, RHI::RHITextureFormat::RGBA16_FLOAT, "VisFallbackFloatUAV");

        RHI::RHITextureDesc uintUAVDesc = RHI::RHITextureDesc::StorageTexture2D(
            1u, 1u, RHI::RHITextureFormat::R32_UINT, "VisFallbackUIntUAV");

        RHI::RHITextureDesc uintSRVDesc{};
        uintSRVDesc.Width = 1u;
        uintSRVDesc.Height = 1u;
        uintSRVDesc.Format = RHI::RHITextureFormat::R32_UINT;
        uintSRVDesc.Usage = RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopyDest;
        uintSRVDesc.DebugName = "VisFallbackUIntSRV";

        RHI::RHITextureDesc depthSRVDesc{};
        depthSRVDesc.Width = 1u;
        depthSRVDesc.Height = 1u;
        depthSRVDesc.Format = RHI::RHITextureFormat::D32_FLOAT;
        depthSRVDesc.Usage = RHI::RHITextureUsage::DepthStencil | RHI::RHITextureUsage::ShaderResource;
        depthSRVDesc.DebugName = "VisFallbackDepthSRV";

        if (!m_FallbackFloatUAV.Init(floatUAVDesc) ||
            !m_FallbackUIntUAV.Init(uintUAVDesc) ||
            !m_FallbackUIntSRV.Init(uintSRVDesc) ||
            !m_FallbackDepthSRV.Init(depthSRVDesc)) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating fallback textures.";
            return false;
        }

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed starting fallback transition cmd.";
            return false;
        }
        cmd.TransitionTexture(m_FallbackFloatUAV.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResourceStorage);
        cmd.TransitionTexture(m_FallbackUIntUAV.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResourceStorage);
        cmd.TransitionTexture(m_FallbackUIntSRV.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResource);
        cmd.TransitionTexture(m_FallbackDepthSRV.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !RHI::RHIDevice::Get().WaitIdle()) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed submitting fallback texture transitions.";
            return false;
        }

        return RHI::RHIMaterial::GetDefaultWhiteTexture() &&
               RHI::RHIMaterial::GetDefaultIrradianceCubemap() &&
               RHI::RHIMaterial::GetDefaultPrefilterCubemap() &&
               RHI::RHIMaterial::GetDefaultBRDFLUT() &&
               RHI::RHIMaterial::GetDefaultEmptyFroxelVolumeTexture();
    }

    bool VisibilityBufferPass::CreatePipelineLayouts() {
        // 1. Visibility Raster Graphics Layout (space0 + space8)
        {
            const nri::StageBits rasterStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
            nri::RootConstantDesc rootConst{ 0u, 16u, rasterStages };
            nri::RootDescriptorDesc rootCamCB{ 1u, nri::DescriptorType::CONSTANT_BUFFER, rasterStages };
            nri::DescriptorRangeDesc space8Range{ 0u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, rasterStages, nri::DescriptorRangeBits::NONE };
            nri::DescriptorSetDesc space8Set{ 8u, &space8Range, 1u };

            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootConstants = &rootConst;
            pl.rootConstantNum = 1u;
            pl.rootDescriptors = &rootCamCB;
            pl.rootDescriptorNum = 1u;
            pl.descriptorSets = &space8Set;
            pl.descriptorSetNum = 1u;
            pl.shaderStages = rasterStages;

            RHI::RHIAutoPipelineLayout autoCheck;
            autoCheck.ShaderStages = rasterStages;
            autoCheck.RootConstants.push_back(rootConst);
            autoCheck.RootDescriptors.push_back(rootCamCB);
            RHI::RHIAutoPipelineLayout::DescriptorSetStorage s8{};
            s8.RegisterSpace = 8u;
            s8.Ranges.push_back(space8Range);
            autoCheck.DescriptorSets.push_back(std::move(s8));
            m_RasterValidation = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::VisibilityRasterIndexed);
            if (!m_RasterValidation.Valid) {
                m_Diagnostic = "VIS_RASTER_LAYOUT_INVALID: " + m_RasterValidation.Diagnostic;
                return false;
            }
            if (!m_RasterLayout.Init(pl)) {
                m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating raster pipeline layout.";
                return false;
            }
        }

        // 2. Visibility Resolve Compute Layout (space0 root + sets 0..5 = space2,3,4,5,8,9)
        {
            const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
            nri::RootDescriptorDesc rootCBs[8]{};
            rootCBs[0] = { 0u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b0 VisResolveConstants
            rootCBs[1] = { 1u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b1 SceneConstants
            rootCBs[2] = { 2u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b2 MultiLightBuffer
            rootCBs[3] = { 4u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b4 CascadeReceiver
            rootCBs[4] = { 5u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b5 LocalShadowArrayBuffer
            rootCBs[5] = { 6u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b6 ReflectionProbeBuffer
            rootCBs[6] = { 7u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b7 FroxelFogBuffer
            rootCBs[7] = { 8u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b8 DDGIVolumeBuffer

            nri::RootSamplerDesc rootSamplers[4]{};
            rootSamplers[0] = { 0u, RHI::RHISamplerDesc::Anisotropic16x().ToNRIDesc(), cs };
            rootSamplers[1] = { 1u, RHI::RHISamplerDesc::Trilinear(RHI::RHIAddressMode::ClampToEdge).ToNRIDesc(), cs };
            rootSamplers[2] = { 2u, RHI::RHISamplerDesc::ShadowPCF().ToNRIDesc(), cs };
            rootSamplers[3] = { 3u, RHI::RHISamplerDesc::Trilinear(RHI::RHIAddressMode::ClampToEdge).ToNRIDesc(), cs };

            nri::DescriptorRangeDesc s2Ranges[2]{};
            s2Ranges[0] = { 0u, 5u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::NONE };
            s2Ranges[1] = { 5u, 5u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };

            nri::DescriptorRangeDesc s3Range{ 1u, 4u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            nri::DescriptorRangeDesc s4Range{ 0u, 9u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::PARTIALLY_BOUND };
            nri::DescriptorRangeDesc s5Range{ 0u, 2u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };

            nri::DescriptorRangeDesc s8Ranges[2]{};
            s8Ranges[0] = { 0u, 3u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };
            s8Ranges[1] = { 3u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

            std::array<nri::DescriptorRangeDesc, 4> s9Ranges{};
            RHI::RHIBindlessRegistry::FillSpace9DescriptorRanges(m_Space9Budget, s9Ranges, cs);

            nri::DescriptorSetDesc sets[6]{};
            sets[0] = { 2u, s2Ranges, 2u };
            sets[1] = { 3u, &s3Range, 1u };
            sets[2] = { 4u, &s4Range, 1u };
            sets[3] = { 5u, &s5Range, 1u };
            sets[4] = { 8u, s8Ranges, 2u };
            sets[5] = { 9u, s9Ranges.data(), static_cast<uint32_t>(s9Ranges.size()) };

            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootDescriptors = rootCBs;
            pl.rootDescriptorNum = 8u;
            pl.rootSamplers = rootSamplers;
            pl.rootSamplerNum = 4u;
            pl.descriptorSets = sets;
            pl.descriptorSetNum = 6u;
            pl.shaderStages = cs;

            RHI::RHIAutoPipelineLayout autoCheck;
            autoCheck.ShaderStages = cs;
            autoCheck.RootDescriptors.assign(rootCBs, rootCBs + 8u);
            autoCheck.RootSamplers.assign(rootSamplers, rootSamplers + 4u);
            for (const auto& ds : sets) {
                RHI::RHIAutoPipelineLayout::DescriptorSetStorage storage{};
                storage.RegisterSpace = ds.registerSpace;
                storage.Ranges.assign(ds.ranges, ds.ranges + ds.rangeNum);
                autoCheck.DescriptorSets.push_back(std::move(storage));
            }
            m_ResolveValidation = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::VisibilityResolveCompute);
            if (!m_ResolveValidation.Valid) {
                m_Diagnostic = "VIS_RESOLVE_LAYOUT_INVALID: " + m_ResolveValidation.Diagnostic;
                return false;
            }
            if (!m_ResolveLayout.Init(pl)) {
                m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating resolve pipeline layout.";
                return false;
            }
        }
        return true;
    }

    bool VisibilityBufferPass::CompileShaders() {
        auto& compiler = RHI::RHIShaderCompiler::Get();
        if (!compiler.Init()) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: shader compiler init failed.";
            return false;
        }
        const auto fmt = (RHI::RHIDevice::Get().GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;

        auto compile = [&](const char* src, const char* path, const char* entry, RHI::RHIShaderStage stage, RHI::RHIShaderBytecode& out) -> bool {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = src;
            cd.SourcePath = path;
            cd.EntryPoint = entry;
            cd.Stage = stage;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            cd.Macros.push_back({ "AXLE_BINDLESS_CUBE_CAPACITY", std::to_string(std::max(4u, m_Space9Budget.MaxTexturesCube)) });
            const auto res = compiler.Compile(cd);
            if (!res.Success) {
                m_Diagnostic = std::string("VIS_BUFFER_SHADER(") + path + ":" + entry + "): " + res.ErrorMessage;
                return false;
            }
            out = res.Bytecode;
            return out.IsValid();
        };

        if (!compile(kVisBufferRasterSource, "VisBufferRaster.hlsl", "VSMain", RHI::RHIShaderStage::Vertex, m_RasterVSDirect) ||
            !compile(kVisBufferRasterSource, "VisBufferRaster.hlsl", "VSIndirectMain", RHI::RHIShaderStage::Vertex, m_RasterVSIndirect) ||
            !compile(kVisBufferRasterSource, "VisBufferRaster.hlsl", "PSMain", RHI::RHIShaderStage::Fragment, m_RasterPS) ||
            !compile(kVisBufferResolveSource, "VisBufferResolve.hlsl", "CSMain", RHI::RHIShaderStage::Compute, m_ResolveCS)) {
            return false;
        }

        RHI::RHIComputePipelineDesc cp{};
        cp.Layout = &m_ResolveLayout;
        cp.ComputeShader = m_ResolveCS;
        m_ResolvePSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cp);
        if (!m_ResolvePSO) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed creating resolve compute pipeline.";
            return false;
        }
        return true;
    }

    bool VisibilityBufferPass::InitSlots() {
        RHI::RHIDescriptorRingDesc ringDesc{};
        ringDesc.MinSlots = m_Desc.FrameSlotCount;
        ringDesc.MaxSlots = m_Desc.FrameSlotCount;
        ringDesc.PoolDesc = RHI::RHIDescriptorPoolDesc::Tier2Bindless(
            m_Space9Budget.MaxTextures2D + m_Space9Budget.MaxTexturesCube + 64u,
            12u);
        ringDesc.PoolDesc.MaxStorageTextures = 16u;
        ringDesc.PoolDesc.MaxStructuredBuffers = 24u;
        ringDesc.PoolDesc.MaxSamplers = std::max(64u, m_Space9Budget.MaxSamplers + 16u);
        ringDesc.DebugName = m_Desc.DebugName + "_DescRing";
        if (!m_DescriptorRing.Init(ringDesc)) {
            m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed initializing descriptor ring.";
            return false;
        }

        m_Slots.resize(m_DescriptorRing.GetSlotCount());
        const uint32_t recCap = m_Desc.MaxDrawRecords;
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            if (!m_DescriptorRing.EnsureIdleSlot(i > 0u)) return false;
            auto* pool = m_DescriptorRing.GetActivePool();
            if (!pool) return false;
            auto& s = m_Slots[m_DescriptorRing.GetActiveSlotIndex()];
            if (!s.DrawRecordsBuffer.Init(RHI::RHIBufferDesc::Structured(
                    recCap, sizeof(VisDrawRecord), false, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_DrawRecords_" + std::to_string(i))) ||
                !s.RasterCameraCB.Init(RHI::RHIBufferDesc::Constant(
                    256u, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_RasterCamCB_" + std::to_string(i))) ||
                !s.ResolveCB.Init(RHI::RHIBufferDesc::Constant(
                    256u, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_ResolveCB_" + std::to_string(i)))) {
                m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed allocating per-slot buffers.";
                return false;
            }
            s.RasterSpace8Set = pool->AllocateDescriptorSet(m_RasterLayout, 0u);
            s.ResolveSpace2Set = pool->AllocateDescriptorSet(m_ResolveLayout, 0u);
            s.ResolveSpace3Set = pool->AllocateDescriptorSet(m_ResolveLayout, 1u);
            s.ResolveSpace4Set = pool->AllocateDescriptorSet(m_ResolveLayout, 2u);
            s.ResolveSpace5Set = pool->AllocateDescriptorSet(m_ResolveLayout, 3u);
            s.ResolveSpace8Set = pool->AllocateDescriptorSet(m_ResolveLayout, 4u);
            s.ResolveSpace9Set = pool->AllocateDescriptorSet(m_ResolveLayout, 5u);
            if (!s.RasterSpace8Set || !s.ResolveSpace2Set || !s.ResolveSpace3Set ||
                !s.ResolveSpace4Set || !s.ResolveSpace5Set || !s.ResolveSpace8Set || !s.ResolveSpace9Set) {
                m_Diagnostic = "VIS_BUFFER_PASS_INIT: failed allocating per-slot descriptor sets.";
                return false;
            }
        }
        return true;
    }

    bool VisibilityBufferPass::BeginFrame() {
        if (!IsValid()) return false;
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources() || device.GetEpoch() != m_DeviceEpoch) {
            m_Diagnostic = "VIS_BUFFER_BEGIN_FRAME: device unavailable or epoch changed.";
            return false;
        }
        if (!m_DescriptorRing.EnsureIdleSlot(true)) {
            m_Diagnostic = "VIS_BUFFER_BEGIN_FRAME: descriptor ring EnsureIdleSlot failed.";
            return false;
        }
        m_ActiveSlot = m_DescriptorRing.GetActiveSlotIndex();
        m_PreparedFrame = true;
        return m_ActiveSlot < m_Slots.size();
    }

    bool VisibilityBufferPass::PrepareDrawData(const glm::mat4& viewProjection,
                                               const glm::vec3& cameraPos,
                                               std::span<const VisDrawRecord> records,
                                               const RHI::RHIBuffer* instancesBuffer) {
        if (!m_PreparedFrame && !BeginFrame()) {
            return false;
        }
        if (records.size() > m_Desc.MaxDrawRecords || !instancesBuffer || !instancesBuffer->IsValid()) {
            m_Diagnostic = "VIS_BUFFER_PREPARE: invalid instances buffer or draw record count overflow.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        VisRasterCameraCB camCB{};
        camCB.ViewProjection = viewProjection;
        camCB.CameraPos = glm::vec4(cameraPos, 1.0f);
        if (!slot.RasterCameraCB.UpdateData(&camCB, sizeof(camCB))) {
            m_Diagnostic = "VIS_BUFFER_PREPARE: failed updating RasterCameraCB.";
            return false;
        }
        if (!records.empty()) {
            if (!slot.DrawRecordsBuffer.UpdateData(records.data(), records.size() * sizeof(VisDrawRecord))) {
                m_Diagnostic = "VIS_BUFFER_PREPARE: failed updating DrawRecordsBuffer.";
                return false;
            }
        }
        std::vector<nri::Descriptor*> space8SRVs = {
            instancesBuffer->GetSRV(),
            slot.DrawRecordsBuffer.GetSRV()
        };
        if (!pool->UpdateBufferRange(slot.RasterSpace8Set, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_BUFFER_PREPARE: failed updating RasterSpace8Set.";
            return false;
        }
        m_PreparedRecordCount = static_cast<uint32_t>(records.size());
        m_ActiveInstancesLease = instancesBuffer->AcquireLease();
        m_ActiveDrawRecordsLease = slot.DrawRecordsBuffer.AcquireLease();
        m_ActiveInstancesSRV = instancesBuffer->GetSRV();
        return true;
    }

    bool VisibilityBufferPass::PrepareIndirectDrawData(const glm::mat4& viewProjection,
                                                       const glm::vec3& cameraPos,
                                                       const RHI::RHIBuffer* instancesBuffer,
                                                       const RHI::RHIBuffer* gpuDrawRecordsBuffer) {
        if (!m_PreparedFrame && !BeginFrame()) {
            return false;
        }
        if (!instancesBuffer || !instancesBuffer->IsValid() ||
            !gpuDrawRecordsBuffer || !gpuDrawRecordsBuffer->IsValid()) {
            m_Diagnostic = "VIS_BUFFER_PREPARE_INDIRECT: invalid instances or GPU draw records buffer.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        VisRasterCameraCB camCB{};
        camCB.ViewProjection = viewProjection;
        camCB.CameraPos = glm::vec4(cameraPos, 1.0f);
        if (!slot.RasterCameraCB.UpdateData(&camCB, sizeof(camCB))) {
            m_Diagnostic = "VIS_BUFFER_PREPARE_INDIRECT: failed updating RasterCameraCB.";
            return false;
        }
        std::vector<nri::Descriptor*> space8SRVs = {
            instancesBuffer->GetSRV(),
            gpuDrawRecordsBuffer->GetSRV()
        };
        if (!pool->UpdateBufferRange(slot.RasterSpace8Set, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "VIS_BUFFER_PREPARE_INDIRECT: failed updating RasterSpace8Set.";
            return false;
        }
        m_PreparedRecordCount = m_Desc.MaxDrawRecords;
        m_ActiveInstancesLease = instancesBuffer->AcquireLease();
        m_ActiveDrawRecordsLease = gpuDrawRecordsBuffer->AcquireLease();
        m_ActiveInstancesSRV = instancesBuffer->GetSRV();
        return true;
    }

    nri::Pipeline* VisibilityBufferPass::GetOrCreateRasterPipeline(nri::Format depthFormat,
                                                                   CullMode cullMode,
                                                                   bool reverseWinding,
                                                                   bool indirectLookupStream) {
        if (!IsValid()) return nullptr;
        const uint64_t key = MakeRasterPSOKey(depthFormat, cullMode, reverseWinding, indirectLookupStream);
        if (auto it = m_RasterPSOs.find(key); it != m_RasterPSOs.end()) {
            return it->second;
        }

        RHI::RHIGraphicsPipelineDesc gfx{};
        gfx.Layout = &m_RasterLayout;
        gfx.Shaders = { indirectLookupStream ? m_RasterVSIndirect : m_RasterVSDirect, m_RasterPS };
        gfx.VertexInput.Streams.push_back({ 0u, static_cast<uint16_t>(sizeof(RHI::RHIVertex3D)), nri::VertexStreamStepRate::PER_VERTEX });
        gfx.VertexInput.Attributes = {
            { "POSITION", 0u, 0u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, Position)), nri::Format::RGB32_SFLOAT,    0u },
            { "NORMAL",   0u, 1u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, Normal)),   nri::Format::RGB32_SFLOAT,    0u },
            { "TANGENT",  0u, 2u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, Tangent)),  nri::Format::RGBA32_SFLOAT,   0u },
            { "TEXCOORD", 0u, 3u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, TexCoord)), nri::Format::RG32_SFLOAT,     0u },
            { "COLOR",    0u, 4u, static_cast<uint32_t>(offsetof(RHI::RHIVertex3D, Color)),    nri::Format::RGBA32_SFLOAT,   0u }
        };
        if (indirectLookupStream) {
            gfx.VertexInput.Streams.push_back({ 1u, static_cast<uint16_t>(sizeof(uint32_t)), nri::VertexStreamStepRate::PER_INSTANCE });
            gfx.VertexInput.Attributes.push_back({ "TEXCOORD", 5u, 5u, 0u, nri::Format::R32_UINT, 1u });
        }
        gfx.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfx.Rasterizer.CullMode = (cullMode == CullMode::Back) ? nri::CullMode::BACK :
                                  (cullMode == CullMode::Front) ? nri::CullMode::FRONT :
                                  nri::CullMode::NONE;
        gfx.Rasterizer.FrontCounterClockwise = !reverseWinding;
        gfx.DepthStencil.DepthTestEnable = true;
        gfx.DepthStencil.DepthWriteEnable = true;
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::LESS;
        gfx.DepthStencil.DepthStencilFormat = depthFormat;
        gfx.ColorAttachments = { RHI::RHIBlendAttachmentDesc::Opaque() };
        gfx.ColorAttachmentFormats = { RHI::ToNRIFormat(kVisBufferFormat) };
        gfx.SampleCount = 1u;

        nri::Pipeline* pso = RHI::RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
        if (pso) {
            m_RasterPSOs.emplace(key, pso);
        }
        return pso;
    }

    bool VisibilityBufferPass::DeclareRasterPass(RenderGraph& graph,
                                                 std::string_view passName,
                                                 const RHI::RHITexture& visBuffer,
                                                 const RHI::RHITexture& sceneDepth,
                                                 const RHI::RHIBuffer& geometryArena,
                                                 const RHI::RHIBuffer& instancesBuffer,
                                                 bool clearTargets) const {
        if (!IsValid() || !visBuffer.IsValid() || !sceneDepth.IsValid() || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        std::string err;
        if (!M23GraphContract::ValidateVisibilityTextureDesc(visBuffer.GetDesc(), &err)) {
            return false;
        }
        const auto visRes = M23GraphContract::ImportVisibilityAttachment(
            graph, std::string(passName) + "_VisTarget", visBuffer, !clearTargets, &err);
        const auto depthRes = graph.Import(std::string(passName) + "_DepthTarget", sceneDepth.GetNative(), !clearTargets);
        const RenderGraph::Load loadOp = clearTargets ? RenderGraph::Load::Clear : RenderGraph::Load::Load;
        graph.AddPass(std::string(passName), {
            { visRes, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, loadOp },
            { depthRes, RHI::RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, loadOp }
        });
        return DeclareRasterReads(graph, passName, geometryArena, instancesBuffer);
    }

    bool VisibilityBufferPass::DeclareRasterReads(RenderGraph& graph,
                                                  std::string_view passName,
                                                  const RHI::RHIBuffer& geometryArena,
                                                  const RHI::RHIBuffer& instancesBuffer) const {
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) return false;
        return graph.RequirePassFeatures(passName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::Phase1VisibilityRaster)) &&
               M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                   geometryArena.AcquireLease(), RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::IndexBuffer,
                                                   RenderGraph::Access::Read, true) &&
               M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                   instancesBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                   RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, m_Slots[m_ActiveSlot].DrawRecordsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
               graph.DeclareBuffer(passName, m_Slots[m_ActiveSlot].RasterCameraCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer);
    }

    bool VisibilityBufferPass::RecordRasterDraws(RHI::RHICommandBuffer& commands,
                                                 nri::Format depthFormat,
                                                 std::span<const VisRasterDrawItem> draws,
                                                 uint32_t viewportWidth,
                                                 uint32_t viewportHeight) {
        if (!IsValid() || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) return false;
        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_RasterLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.RasterSpace8Set, nri::BindPoint::GRAPHICS);
        commands.SetRootDescriptor(0u, slot.RasterCameraCB.GetCBV());
        commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(viewportWidth), static_cast<float>(viewportHeight), 0.0f, 1.0f });
        commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(viewportWidth), static_cast<nri::Dim_t>(viewportHeight) });

        nri::Pipeline* lastPSO = nullptr;
        for (const auto& d : draws) {
            nri::Pipeline* pso = GetOrCreateRasterPipeline(depthFormat, d.Cull, d.ReverseWinding, false);
            if (!pso) return false;
            if (pso != lastPSO) {
                commands.SetPipeline(pso);
                lastPSO = pso;
            }
            const uint32_t pushConsts[4] = { d.DrawRecordIndex, 0u, 0u, 0u };
            commands.SetRootConstants(0u, pushConsts, sizeof(pushConsts), nri::BindPoint::GRAPHICS);
            commands.DrawIndexed(d.IndexCount, std::max(1u, d.InstanceCount), d.FirstIndex, d.BaseVertex, 0u);
        }
        return true;
    }

    bool VisibilityBufferPass::DeclareIndirectRasterPass(RenderGraph& graph,
                                                         std::string_view passName,
                                                         const RHI::RHITexture& visBuffer,
                                                         const RHI::RHITexture& sceneDepth,
                                                         const RHI::RHIBuffer& geometryArena,
                                                         const RHI::RHIBuffer& instancesBuffer,
                                                         const RHI::RHIBuffer& gpuDrawRecordsBuffer,
                                                         const RHI::RHIIndirectCommandBatch& indirectBatch,
                                                         uint32_t batchSlot,
                                                         bool clearTargets) const {
        if (!IsValid() || !visBuffer.IsValid() || !sceneDepth.IsValid() || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        std::string err;
        if (!M23GraphContract::ValidateVisibilityTextureDesc(visBuffer.GetDesc(), &err)) {
            return false;
        }
        const auto visRes = M23GraphContract::ImportVisibilityAttachment(
            graph, std::string(passName) + "_VisTarget", visBuffer, !clearTargets, &err);
        const auto depthRes = graph.Import(std::string(passName) + "_DepthTarget", sceneDepth.GetNative(), !clearTargets);
        const RenderGraph::Load loadOp = clearTargets ? RenderGraph::Load::Clear : RenderGraph::Load::Load;
        graph.AddPass(std::string(passName), {
            { visRes, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, loadOp },
            { depthRes, RHI::RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, loadOp }
        });
        return DeclareIndirectRasterReads(graph, passName, geometryArena, instancesBuffer, gpuDrawRecordsBuffer, indirectBatch, batchSlot);
    }

    bool VisibilityBufferPass::DeclareIndirectRasterReads(RenderGraph& graph,
                                                          std::string_view passName,
                                                          const RHI::RHIBuffer& geometryArena,
                                                          const RHI::RHIBuffer& instancesBuffer,
                                                          const RHI::RHIBuffer& gpuDrawRecordsBuffer,
                                                          const RHI::RHIIndirectCommandBatch& indirectBatch,
                                                          uint32_t batchSlot) const {
        if (!IsValid() || m_ActiveSlot >= m_Slots.size() || !indirectBatch.IsValid() ||
            !indirectBatch.HasInstanceLookupBuffer() || batchSlot >= indirectBatch.GetFrameSlotCount()) {
            return false;
        }
        bool ok =
            graph.RequirePassFeatures(passName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::Phase1VisibilityRaster)) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                geometryArena.AcquireLease(), RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::IndexBuffer,
                                                RenderGraph::Access::Read, true) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                instancesBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                RenderGraph::Access::Read, true) &&
            graph.DeclareBuffer(passName, gpuDrawRecordsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
            graph.DeclareBuffer(passName, m_Slots[m_ActiveSlot].RasterCameraCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectArgumentBuffer,
                                                indirectBatch.AcquireArgumentLease(batchSlot), RHI::RHIAccess::ArgumentBuffer,
                                                RenderGraph::Access::Read, true) &&
            graph.DeclareBuffer(passName, indirectBatch.AcquireInstanceLookupLease(batchSlot), RHI::RHIAccess::VertexBuffer,
                                RenderGraph::Access::Read, true);
        if (ok && indirectBatch.UsesHardwareCountBuffer()) {
            ok = M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectCountBuffer,
                                                     indirectBatch.AcquireCountLease(batchSlot), RHI::RHIAccess::ArgumentBuffer,
                                                     RenderGraph::Access::Read, true);
        }
        return ok;
    }

    bool VisibilityBufferPass::RecordIndirectRaster(RHI::RHICommandBuffer& commands,
                                                    nri::Format depthFormat,
                                                    const RHI::RHIIndirectCommandBatch& indirectBatch,
                                                    uint32_t batchSlot,
                                                    uint32_t viewportWidth,
                                                    uint32_t viewportHeight,
                                                    CullMode cullMode,
                                                    bool reverseWinding,
                                                    uint32_t drawCapOverride) {
        if (!IsValid() || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size() ||
            !indirectBatch.IsValid() || !indirectBatch.HasInstanceLookupBuffer()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        const auto* lookupBuf = indirectBatch.GetInstanceLookupBuffer(batchSlot);
        if (!pool || !lookupBuf || !lookupBuf->IsValid()) return false;

        nri::Pipeline* pso = GetOrCreateRasterPipeline(depthFormat, cullMode, reverseWinding, true);
        if (!pso) return false;

        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(m_ActiveDrawRecordsLease);
        commands.KeepAlive(slot.RasterCameraCB.AcquireLease());
        commands.KeepAlive(indirectBatch.AcquireInstanceLookupLease(batchSlot));

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_RasterLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.RasterSpace8Set, nri::BindPoint::GRAPHICS);
        commands.SetRootDescriptor(0u, slot.RasterCameraCB.GetCBV());
        const uint32_t pushConsts[4] = { 0u, 1u, 0u, 0u };
        commands.SetRootConstants(0u, pushConsts, sizeof(pushConsts), nri::BindPoint::GRAPHICS);
        commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(viewportWidth), static_cast<float>(viewportHeight), 0.0f, 1.0f });
        commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(viewportWidth), static_cast<nri::Dim_t>(viewportHeight) });
        commands.SetVertexBuffer(1u, lookupBuf->GetNative(), 0ull, sizeof(uint32_t));
        commands.SetPipeline(pso);
        return indirectBatch.RecordDrawIndexed(commands, batchSlot, drawCapOverride);
    }

    bool VisibilityBufferPass::DeclareResolvePass(RenderGraph& graph,
                                                  std::string_view passName,
                                                  const VisResolveDispatchInputs& inputs,
                                                  const RHI::RHIBuffer* clusterHeaderBuf,
                                                  const RHI::RHIBuffer* clusterGridBuf,
                                                  const RHI::RHIBuffer* clusterIndicesBuf,
                                                  const RHI::RHIBuffer* clusterLightsBuf) const {
        if (!IsValid() || !inputs.VisBuffer || !inputs.SceneDepth || !inputs.GeometryArena ||
            !inputs.Instances || !inputs.OutHDRColor || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto visRes = graph.Import(std::string(passName) + "_VisSRV", inputs.VisBuffer->GetNative(), true);
        const auto depthRes = graph.Import(std::string(passName) + "_DepthSRV", inputs.SceneDepth->GetNative(), true);
        const bool preserveColor = (inputs.ResolveConstants.ConfigParams.y & kVisResolveFlagDepthOwnerCheck) != 0u;
        const auto hdrRes = graph.Import(std::string(passName) + "_HDR", inputs.OutHDRColor->GetNative(), preserveColor);

        std::vector<RenderGraph::Use> usages = {
            { visRes, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { depthRes, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { hdrRes, RHI::RHIResourceLayout::ShaderResourceStorage,
              preserveColor ? RenderGraph::Access::ReadWrite : RenderGraph::Access::Write, RenderGraph::Load::None }
        };
        std::unordered_set<nri::Texture*> declaredTextures;
        declaredTextures.insert(inputs.VisBuffer->GetNative());
        declaredTextures.insert(inputs.SceneDepth->GetNative());
        declaredTextures.insert(inputs.OutHDRColor->GetNative());

        auto addOptionalUAV = [&](const RHI::RHITexture* tex, const char* suffix) {
            const RHI::RHITexture* resolved = (tex && tex->IsValid()) ? tex : nullptr;
            if (resolved && declaredTextures.insert(resolved->GetNative()).second) {
                const auto r = graph.Import(std::string(passName) + suffix, resolved->GetNative(), false);
                usages.push_back({ r, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None });
            }
        };
        auto addFallbackUAVIfNeeded = [&](const RHI::RHITexture* tex, const RHI::RHITexture& fallback, const char* suffix) {
            const RHI::RHITexture* target = (tex && tex->IsValid()) ? tex : &fallback;
            if (target->IsValid() && declaredTextures.insert(target->GetNative()).second) {
                const auto r = graph.Import(std::string(passName) + suffix, target->GetNative(), false);
                usages.push_back({ r, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None });
            }
        };
        addFallbackUAVIfNeeded(inputs.OutReceiverNormal, m_FallbackFloatUAV, "_RecNrm");
        addFallbackUAVIfNeeded(inputs.OutReceiverMaterial, m_FallbackFloatUAV, "_RecMat");
        addFallbackUAVIfNeeded(inputs.OutReceiverMotionValidity, m_FallbackFloatUAV, "_RecMot");
        addFallbackUAVIfNeeded(inputs.OutCorrespondenceID, m_FallbackUIntUAV, "_CorrID");
        (void)addOptionalUAV;
        if (inputs.PrevCorrespondence && inputs.PrevCorrespondence->IsValid() &&
            declaredTextures.insert(inputs.PrevCorrespondence->GetNative()).second) {
            const auto prevR = graph.Import(std::string(passName) + "_PrevCorr", inputs.PrevCorrespondence->GetNative(), true);
            usages.push_back({ prevR, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
        }

        graph.AddPass(std::string(passName), usages);
        return DeclareResolveReads(graph, passName, inputs, clusterHeaderBuf, clusterGridBuf, clusterIndicesBuf, clusterLightsBuf);
    }

    bool VisibilityBufferPass::DeclareResolveReads(RenderGraph& graph,
                                                   std::string_view passName,
                                                   const VisResolveDispatchInputs& inputs,
                                                   const RHI::RHIBuffer* clusterHeaderBuf,
                                                   const RHI::RHIBuffer* clusterGridBuf,
                                                   const RHI::RHIBuffer* clusterIndicesBuf,
                                                   const RHI::RHIBuffer* clusterLightsBuf) const {
        if (!IsValid() || !inputs.GeometryArena || !inputs.Instances || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& recordsBuf = inputs.DrawRecords ? *inputs.DrawRecords : m_Slots[m_ActiveSlot].DrawRecordsBuffer;
        bool ok = graph.RequirePassFeatures(passName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::VisibilityResolve)) &&
                  M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                      inputs.GeometryArena->AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                      RenderGraph::Access::Read, true) &&
                  M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                      inputs.Instances->AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                      RenderGraph::Access::Read, true) &&
                  graph.DeclareBuffer(passName, recordsBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
                  graph.DeclareBuffer(passName, m_Slots[m_ActiveSlot].ResolveCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer);

        auto white = RHI::RHIMaterial::GetDefaultWhiteTexture();
        auto irr = inputs.IrradianceSRV ? inputs.IrradianceSRV : RHI::RHIMaterial::GetDefaultIrradianceCubemap()->GetSRV();
        auto pref = inputs.PrefilterSRV ? inputs.PrefilterSRV : RHI::RHIMaterial::GetDefaultPrefilterCubemap()->GetSRV();
        auto lut = inputs.BRDFLUTSRV ? inputs.BRDFLUTSRV : RHI::RHIMaterial::GetDefaultBRDFLUT()->GetSRV();
        auto casDepth = inputs.CascadeDepthSRV ? inputs.CascadeDepthSRV : m_FallbackDepthSRV.GetSRV();
        auto locDepth = inputs.LocalShadowDepthSRV ? inputs.LocalShadowDepthSRV : m_FallbackDepthSRV.GetSRV();
        auto froxel = RHI::RHIMaterial::GetDefaultEmptyFroxelVolumeTexture()->GetSRV();
        auto ltc = inputs.AreaLightLTCSRV ? inputs.AreaLightLTCSRV : white->GetSRV();
        auto prevCorrSRV = (inputs.PrevCorrespondence && inputs.PrevCorrespondence->IsValid())
            ? inputs.PrevCorrespondence->GetSRV() : m_FallbackUIntSRV.GetSRV();

        const nri::Descriptor* readDescs[] = {
            inputs.SceneCBV ? inputs.SceneCBV : m_FallbackSceneCB.GetCBV(),
            inputs.MultiLightCBV ? inputs.MultiLightCBV : m_FallbackLightCB.GetCBV(),
            inputs.CascadeReceiverCBV ? inputs.CascadeReceiverCBV : m_FallbackCascadeCB.GetCBV(),
            inputs.LocalShadowCBV ? inputs.LocalShadowCBV : m_FallbackLocalShadowCB.GetCBV(),
            inputs.ReflectionProbeCBV ? inputs.ReflectionProbeCBV : m_FallbackProbeCB.GetCBV(),
            inputs.FroxelFogCBV ? inputs.FroxelFogCBV : m_FallbackFroxelCB.GetCBV(),
            inputs.DDGICBV ? inputs.DDGICBV : m_FallbackDDGICB.GetCBV(),
            irr, pref, lut, casDepth, locDepth,
            inputs.ClusterHeaderSRV ? inputs.ClusterHeaderSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusterGridSRV ? inputs.ClusterGridSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusterIndicesSRV ? inputs.ClusterIndicesSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusteredLightsSRV ? inputs.ClusteredLightsSRV : m_FallbackZeroUIntBuf.GetSRV(),
            white->GetSRV(), ltc, froxel, prevCorrSRV
        };
        for (const nri::Descriptor* d : readDescs) {
            if (d) ok = ok && graph.DeclareRead(passName, d);
        }
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (bindless.IsInitialized()) {
            ok = ok && graph.DeclareBuffer(passName, bindless.GetMaterialHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            for (nri::Descriptor* texSRV : bindless.CollectActiveTextureSRVs()) {
                if (texSRV) ok = ok && graph.DeclareRead(passName, texSRV);
            }
        }

        if (clusterHeaderBuf && clusterHeaderBuf->IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, clusterHeaderBuf->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        if (clusterGridBuf && clusterGridBuf->IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, clusterGridBuf->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        if (clusterIndicesBuf && clusterIndicesBuf->IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, clusterIndicesBuf->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        if (clusterLightsBuf && clusterLightsBuf->IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, clusterLightsBuf->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        return ok;
    }

    bool VisibilityBufferPass::RecordResolve(RHI::RHICommandBuffer& commands,
                                             const VisResolveDispatchInputs& inputs,
                                             RHI::RHIBindlessRegistry& bindless) {
        if (!IsValid() || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) return false;
        if (!m_PreparedFrame && !BeginFrame()) return false;
        if (!inputs.VisBuffer || !inputs.SceneDepth || !inputs.GeometryArena ||
            !inputs.Instances || !inputs.OutHDRColor || !bindless.IsInitialized()) {
            m_Diagnostic = "VIS_BUFFER_RESOLVE: missing required resolve input or uninitialized bindless registry.";
            return false;
        }

        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        if (!slot.ResolveCB.UpdateData(&inputs.ResolveConstants, sizeof(VisResolveConstants))) {
            m_Diagnostic = "VIS_BUFFER_RESOLVE: failed uploading VisResolveConstants.";
            return false;
        }

        auto white = RHI::RHIMaterial::GetDefaultWhiteTexture();
        auto irr = inputs.IrradianceSRV ? inputs.IrradianceSRV : RHI::RHIMaterial::GetDefaultIrradianceCubemap()->GetSRV();
        auto pref = inputs.PrefilterSRV ? inputs.PrefilterSRV : RHI::RHIMaterial::GetDefaultPrefilterCubemap()->GetSRV();
        auto lut = inputs.BRDFLUTSRV ? inputs.BRDFLUTSRV : RHI::RHIMaterial::GetDefaultBRDFLUT()->GetSRV();
        auto casDepth = inputs.CascadeDepthSRV ? inputs.CascadeDepthSRV : m_FallbackDepthSRV.GetSRV();
        auto locDepth = inputs.LocalShadowDepthSRV ? inputs.LocalShadowDepthSRV : m_FallbackDepthSRV.GetSRV();
        auto froxel = RHI::RHIMaterial::GetDefaultEmptyFroxelVolumeTexture()->GetSRV();
        auto ltc = inputs.AreaLightLTCSRV ? inputs.AreaLightLTCSRV : white->GetSRV();
        const auto& recBuf = inputs.DrawRecords ? *inputs.DrawRecords : slot.DrawRecordsBuffer;

        std::vector<nri::Descriptor*> space2UAVs = {
            inputs.OutHDRColor->GetUAV(),
            (inputs.OutReceiverNormal && inputs.OutReceiverNormal->IsValid()) ? inputs.OutReceiverNormal->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReceiverMaterial && inputs.OutReceiverMaterial->IsValid()) ? inputs.OutReceiverMaterial->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReceiverMotionValidity && inputs.OutReceiverMotionValidity->IsValid()) ? inputs.OutReceiverMotionValidity->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutCorrespondenceID && inputs.OutCorrespondenceID->IsValid()) ? inputs.OutCorrespondenceID->GetUAV() : m_FallbackUIntUAV.GetUAV()
        };
        std::vector<nri::Descriptor*> space2SRVs = { irr, pref, lut, casDepth, locDepth };
        std::vector<nri::Descriptor*> space3SRVs = {
            inputs.ClusterHeaderSRV ? inputs.ClusterHeaderSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusterGridSRV ? inputs.ClusterGridSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusterIndicesSRV ? inputs.ClusterIndicesSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusteredLightsSRV ? inputs.ClusteredLightsSRV : m_FallbackZeroUIntBuf.GetSRV()
        };
        std::vector<nri::Descriptor*> space4SRVs = {
            white->GetSRV(), white->GetSRV(),
            pref, pref, pref, pref,
            ltc,
            white->GetSRV(), white->GetSRV()
        };
        std::vector<nri::Descriptor*> space5SRVs = { froxel, froxel };
        std::vector<nri::Descriptor*> space8TexSRVs = {
            inputs.VisBuffer->GetSRV(),
            inputs.SceneDepth->GetSRV(),
            (inputs.PrevCorrespondence && inputs.PrevCorrespondence->IsValid()) ? inputs.PrevCorrespondence->GetSRV() : m_FallbackUIntSRV.GetSRV()
        };
        std::vector<nri::Descriptor*> space8BufSRVs = {
            inputs.GeometryArena->GetSRV(),
            inputs.Instances->GetSRV(),
            recBuf.GetSRV()
        };

        if (!pool->UpdateTextureRange(slot.ResolveSpace2Set, 0u, 0u, space2UAVs) ||
            !pool->UpdateTextureRange(slot.ResolveSpace2Set, 1u, 0u, space2SRVs) ||
            !pool->UpdateBufferRange(slot.ResolveSpace3Set, 0u, 0u, space3SRVs) ||
            !pool->UpdateTextureRange(slot.ResolveSpace4Set, 0u, 0u, space4SRVs) ||
            !pool->UpdateTextureRange(slot.ResolveSpace5Set, 0u, 0u, space5SRVs) ||
            !pool->UpdateTextureRange(slot.ResolveSpace8Set, 0u, 0u, space8TexSRVs) ||
            !pool->UpdateBufferRange(slot.ResolveSpace8Set, 1u, 0u, space8BufSRVs) ||
            !bindless.PopulateSpace9DescriptorSet(*pool, slot.ResolveSpace9Set)) {
            m_Diagnostic = "VIS_BUFFER_RESOLVE: failed updating resolve descriptor sets.";
            return false;
        }

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_ResolveLayout);
        commands.SetPipeline(m_ResolvePSO);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.ResolveSpace2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.ResolveSpace3Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 2u, slot.ResolveSpace4Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 3u, slot.ResolveSpace5Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 4u, slot.ResolveSpace8Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 5u, slot.ResolveSpace9Set, nri::BindPoint::COMPUTE);

        commands.SetRootDescriptor(0u, slot.ResolveCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(1u, inputs.SceneCBV ? inputs.SceneCBV : m_FallbackSceneCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(2u, inputs.MultiLightCBV ? inputs.MultiLightCBV : m_FallbackLightCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(3u, inputs.CascadeReceiverCBV ? inputs.CascadeReceiverCBV : m_FallbackCascadeCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(4u, inputs.LocalShadowCBV ? inputs.LocalShadowCBV : m_FallbackLocalShadowCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(5u, inputs.ReflectionProbeCBV ? inputs.ReflectionProbeCBV : m_FallbackProbeCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(6u, inputs.FroxelFogCBV ? inputs.FroxelFogCBV : m_FallbackFroxelCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(7u, inputs.DDGICBV ? inputs.DDGICBV : m_FallbackDDGICB.GetCBV(), 0u, nri::BindPoint::COMPUTE);

        const uint32_t w = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.x));
        const uint32_t h = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.y));
        commands.Dispatch((w + 7u) / 8u, (h + 7u) / 8u, 1u);
        return true;
    }

    void VisibilityBufferPass::StampCompletion(RHI::RHICompletionToken token) {
        if (m_DescriptorRing.IsValid()) {
            m_DescriptorRing.StampActiveCompletion(token);
        }
        m_PreparedFrame = false;
    }

} // namespace Axle
