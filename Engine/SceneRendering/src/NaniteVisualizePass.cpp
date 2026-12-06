#include <Kite/NaniteVisualizePass.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <algorithm>
#include <array>
#include <vector>

namespace Kite {

    NaniteVisualizePass::~NaniteVisualizePass() {
        Shutdown();
    }

    bool NaniteVisualizePass::IsValid() const {
        return m_Initialized &&
               m_VS.IsValid() &&
               m_PS.IsValid() &&
               m_DescriptorRing.IsValid() &&
               !m_Slots.empty() &&
               m_DummyOverdrawTex.IsValid() &&
               m_DummySceneDepthTex.IsValid() &&
               m_DummyVisDrawRecBuf.IsValid() &&
               m_DummySelectedClusterBuf.IsValid() &&
               m_DummyArenaBuf.IsValid() &&
               m_DummyInstanceBuf.IsValid() &&
               m_DummyPageStateBuf.IsValid() &&
               m_DummyVSMPageTableBuf.IsValid() &&
               m_DummyVSMViewsBuf.IsValid();
    }

    bool NaniteVisualizePass::Init(const NaniteVisualizePassDesc& desc) {
        Shutdown();
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources()) {
            m_Diagnostic = "NANITE_VISUALIZE_INIT: RHI device unavailable.";
            return false;
        }

        m_Desc = desc;
        m_Desc.FrameSlotCount = std::clamp(m_Desc.FrameSlotCount, 2u, 8u);

        if (!CreatePipeline() || !InitFallbacks() || !InitSlots()) {
            Shutdown();
            return false;
        }

        m_DeviceEpoch = device.GetEpoch();
        m_Initialized = true;
        m_Prepared = false;
        m_Diagnostic.clear();
        return true;
    }

    void NaniteVisualizePass::Shutdown() {
        m_Prepared = false;
        m_ActiveSlot = 0u;
        m_DeviceEpoch = 0ull;
        m_Initialized = false;

        m_ActiveVisBufferLease.Reset();
        m_ActiveOverdrawLease.Reset();
        m_ActiveSceneDepthLease.Reset();
        m_ActiveDrawRecLease.Reset();
        m_ActiveSelectedClusterLease.Reset();
        m_ActiveArenaLease.Reset();
        m_ActiveInstancesLease.Reset();
        m_ActivePageStatesLease.Reset();
        m_ActiveDeformedArenaLease.Reset();
        m_ActiveVGPagePoolLease.Reset();
        m_ActiveVSMPageTableLease.Reset();
        m_ActiveVSMViewsLease.Reset();

        m_Slots.clear();
        m_DescriptorRing.Shutdown();
        m_PSOs.clear();
        m_VS = {};
        m_PS = {};
        m_Layout.Shutdown();
        m_LayoutValidation = {};

        m_DummyOverdrawTex.Shutdown();
        m_DummySceneDepthTex.Shutdown();
        m_DummyVisDrawRecBuf.Shutdown();
        m_DummySelectedClusterBuf.Shutdown();
        m_DummyArenaBuf.Shutdown();
        m_DummyInstanceBuf.Shutdown();
        m_DummyPageStateBuf.Shutdown();
        m_DummyVSMPageTableBuf.Shutdown();
        m_DummyVSMViewsBuf.Shutdown();
    }

    bool NaniteVisualizePass::CreatePipeline() {
        const nri::StageBits ps = nri::StageBits::FRAGMENT_SHADER;
        const nri::StageBits gfxStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;

        nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, ps }; // b0, space0 (2 DWORDs)
        std::array<nri::DescriptorRangeDesc, 4> s8Ranges{};
        s8Ranges[0] = { 0u, 2u, nri::DescriptorType::TEXTURE, ps, nri::DescriptorRangeBits::NONE };
        s8Ranges[1] = { 2u, 8u, nri::DescriptorType::STRUCTURED_BUFFER, ps, nri::DescriptorRangeBits::NONE };
        s8Ranges[2] = { 10u, 1u, nri::DescriptorType::TEXTURE, ps, nri::DescriptorRangeBits::NONE };
        s8Ranges[3] = { 11u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, ps, nri::DescriptorRangeBits::NONE };
        nri::DescriptorSetDesc s8Set{ 8u, s8Ranges.data(), static_cast<uint32_t>(s8Ranges.size()), nri::DescriptorSetBits::NONE };

        nri::PipelineLayoutDesc pl{};
        pl.rootRegisterSpace = 0u;
        pl.rootDescriptors = &rootCB;
        pl.rootDescriptorNum = 1u;
        pl.descriptorSets = &s8Set;
        pl.descriptorSetNum = 1u;
        pl.shaderStages = gfxStages;

        RHI::RHIAutoPipelineLayout autoCheck;
        autoCheck.ShaderStages = gfxStages;
        autoCheck.RootDescriptors.push_back(rootCB);
        autoCheck.DescriptorSets.push_back({ 8u, { s8Ranges[0], s8Ranges[1], s8Ranges[2], s8Ranges[3] } });
        m_LayoutValidation = ValidateM23PipelineRootSignature(
            autoCheck, M23PipelineFamily::VisibilityRasterIndexed);
        if (!m_LayoutValidation.Valid) {
            m_Diagnostic = "NANITE_VISUALIZE_LAYOUT: " + m_LayoutValidation.Diagnostic;
            return false;
        }
        if (!m_Layout.Init(pl)) {
            m_Diagnostic = "NANITE_VISUALIZE_INIT: failed creating pipeline layout.";
            return false;
        }

        auto& compiler = RHI::RHIShaderCompiler::Get();
        if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) {
            m_Diagnostic = "NANITE_VISUALIZE_INIT: shader compiler init failed.";
            return false;
        }
        const auto fmt = (RHI::RHIDevice::Get().GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;

        RHI::LoadedShaderSource shaderSrc;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("NaniteVisualize.hlsl", shaderSrc, &loadErr)) {
            m_Diagnostic = "NANITE_VISUALIZE_INIT: failed loading NaniteVisualize.hlsl: " + loadErr;
            return false;
        }

        auto compileStage = [&](const char* entry, RHI::RHIShaderStage stage, RHI::RHIShaderBytecode& outBytecode) -> bool {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = shaderSrc.Source;
            cd.SourcePath = "NaniteVisualize.hlsl";
            cd.IncludeDirs = shaderSrc.IncludeDirs;
            cd.EntryPoint = entry;
            cd.Stage = stage;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            cd.Optimization = true;
            cd.EnableVulkanDXLayout = true;
            cd.VulkanTargetEnv = "vulkan1.2";
            const auto res = compiler.Compile(cd);
            if (!res.Success || !res.Bytecode.IsValid()) {
                m_Diagnostic = std::string("NANITE_VISUALIZE_SHADER(") + entry + "): " + res.ErrorMessage;
                return false;
            }
            outBytecode = res.Bytecode;
            outBytecode.SourceName = "NaniteVisualize.hlsl";
            return true;
        };

        return compileStage("VSMain", RHI::RHIShaderStage::Vertex, m_VS) &&
               compileStage("PSMain", RHI::RHIShaderStage::Fragment, m_PS);
    }

    bool NaniteVisualizePass::InitFallbacks() {
        RHI::RHITextureDesc texDesc{};
        texDesc.Width = 1u;
        texDesc.Height = 1u;
        texDesc.Format = RHI::RHITextureFormat::R32_UINT;
        texDesc.Usage = RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopyDest;
        texDesc.DebugName = m_Desc.DebugName + "_DummyOverdrawTex";
        if (!m_DummyOverdrawTex.Init(texDesc)) {
            m_Diagnostic = "NANITE_VISUALIZE_INIT: failed creating dummy overdraw texture.";
            return false;
        }

        uint32_t zeroVal = 0u;
        nri::TextureSubresourceUploadDesc sub{};
        sub.slices = &zeroVal;
        sub.sliceNum = 1u;
        sub.rowPitch = sizeof(uint32_t);
        sub.slicePitch = sizeof(uint32_t);
        nri::TextureUploadDesc upload{};
        upload.subresources = &sub;
        upload.texture = m_DummyOverdrawTex.GetNative();
        upload.planes = nri::PlaneBits::COLOR;
        upload.after.access = nri::AccessBits::SHADER_RESOURCE;
        upload.after.layout = nri::Layout::SHADER_RESOURCE;
        upload.after.stages = nri::StageBits::FRAGMENT_SHADER;
        if (RHI::RHIDevice::Get().UploadData(&upload, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
            m_Diagnostic = "NANITE_VISUALIZE_INIT: failed uploading zero dummy overdraw texture.";
            return false;
        }

        RHI::RHITextureDesc depthDummyDesc = texDesc;
        depthDummyDesc.Format = RHI::RHITextureFormat::R32_FLOAT;
        depthDummyDesc.DebugName = m_Desc.DebugName + "_DummySceneDepthTex";
        if (!m_DummySceneDepthTex.Init(depthDummyDesc)) {
            m_Diagnostic = "NANITE_VISUALIZE_INIT: failed creating dummy scene depth texture.";
            return false;
        }
        float oneDepth = 1.0f;
        nri::TextureSubresourceUploadDesc depthSub{};
        depthSub.slices = &oneDepth;
        depthSub.sliceNum = 1u;
        depthSub.rowPitch = sizeof(float);
        depthSub.slicePitch = sizeof(float);
        nri::TextureUploadDesc depthUpload{};
        depthUpload.subresources = &depthSub;
        depthUpload.texture = m_DummySceneDepthTex.GetNative();
        depthUpload.planes = nri::PlaneBits::COLOR;
        depthUpload.after.access = nri::AccessBits::SHADER_RESOURCE;
        depthUpload.after.layout = nri::Layout::SHADER_RESOURCE;
        depthUpload.after.stages = nri::StageBits::FRAGMENT_SHADER;
        if (RHI::RHIDevice::Get().UploadData(&depthUpload, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
            m_Diagnostic = "NANITE_VISUALIZE_INIT: failed uploading dummy scene depth texture.";
            return false;
        }

        const std::vector<uint8_t> zeros(std::max<size_t>({ sizeof(GPUInstanceData), sizeof(VSMViewDesc), 256u }), 0u);
        RHI::RHIBufferDesc dummyArenaDesc{};
        dummyArenaDesc.Size = 64u;
        dummyArenaDesc.Usage = RHI::RHIBufferUsage::ShaderResource;
        dummyArenaDesc.MemoryLocation = RHI::RHIMemoryLocation::HostUpload;
        dummyArenaDesc.ByteAddress = true;
        dummyArenaDesc.DebugName = m_Desc.DebugName + "_DummyArena";
        if (!m_DummyVisDrawRecBuf.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(VisDrawRecord), false, RHI::RHIMemoryLocation::HostUpload,
                m_Desc.DebugName + "_DummyDrawRec"), zeros.data()) ||
            !m_DummySelectedClusterBuf.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(GPUSelectedCluster), false, RHI::RHIMemoryLocation::HostUpload,
                m_Desc.DebugName + "_DummySelCluster"), zeros.data()) ||
            !m_DummyArenaBuf.Init(dummyArenaDesc, zeros.data()) ||
            !m_DummyInstanceBuf.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(GPUInstanceData), false, RHI::RHIMemoryLocation::HostUpload,
                m_Desc.DebugName + "_DummyInstances"), zeros.data()) ||
            !m_DummyPageStateBuf.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(uint32_t), false, RHI::RHIMemoryLocation::HostUpload,
                m_Desc.DebugName + "_DummyPageStates"), zeros.data()) ||
            !m_DummyVSMPageTableBuf.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(uint32_t), false, RHI::RHIMemoryLocation::HostUpload,
                m_Desc.DebugName + "_DummyVSMPageTable"), zeros.data()) ||
            !m_DummyVSMViewsBuf.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(VSMViewDesc), false, RHI::RHIMemoryLocation::HostUpload,
                m_Desc.DebugName + "_DummyVSMViews"), zeros.data())) {
            m_Diagnostic = "NANITE_VISUALIZE_INIT: failed creating dummy fallback buffers.";
            return false;
        }
        return true;
    }

    bool NaniteVisualizePass::InitSlots() {
        const uint32_t slotCount = m_Desc.FrameSlotCount;
        RHI::RHIDescriptorRingDesc ringDesc{};
        ringDesc.MinSlots = slotCount;
        ringDesc.MaxSlots = std::max(slotCount, 6u);
        ringDesc.PoolDesc.MaxDescriptorSets = 8u;
        ringDesc.PoolDesc.MaxTextures = 24u;
        ringDesc.PoolDesc.MaxBuffers = 32u;
        ringDesc.DebugName = m_Desc.DebugName + "_DescRing";
        if (!m_DescriptorRing.Init(ringDesc)) {
            m_Diagnostic = "NANITE_VISUALIZE_INIT: failed initializing descriptor ring.";
            return false;
        }

        m_Slots.resize(m_DescriptorRing.GetSlotCount());
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            if (!m_DescriptorRing.EnsureIdleSlot(i > 0u)) {
                m_Diagnostic = "NANITE_VISUALIZE_INIT: failed priming descriptor slot.";
                return false;
            }
            const size_t idx = m_DescriptorRing.GetActiveSlotIndex();
            auto* pool = m_DescriptorRing.GetActivePool();
            auto& slot = m_Slots[idx];
            if (!slot.ConstantsBuffer.Init(RHI::RHIBufferDesc::Constant(
                    sizeof(NaniteVisualizeConstants), RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_CB_" + std::to_string(idx)))) {
                m_Diagnostic = "NANITE_VISUALIZE_INIT: failed creating constant buffer.";
                return false;
            }
            slot.Space8Set = pool ? pool->AllocateDescriptorSet(m_Layout, 0u) : nullptr;
            if (!slot.Space8Set) {
                m_Diagnostic = "NANITE_VISUALIZE_INIT: failed allocating space8 descriptor set.";
                return false;
            }
        }
        m_ActiveSlot = m_DescriptorRing.GetActiveSlotIndex();
        return true;
    }

    nri::Pipeline* NaniteVisualizePass::GetOrCreatePipeline(nri::Format colorFormat) {
        if (!IsValid() || colorFormat == nri::Format::UNKNOWN) return nullptr;
        const uint32_t key = static_cast<uint32_t>(colorFormat);
        if (auto it = m_PSOs.find(key); it != m_PSOs.end()) {
            return it->second;
        }
        RHI::RHIGraphicsPipelineDesc gfx{};
        gfx.Layout = &m_Layout;
        gfx.Shaders = { m_VS, m_PS };
        gfx.Rasterizer.CullMode = nri::CullMode::NONE;
        gfx.DepthStencil.DepthTestEnable = false;
        gfx.DepthStencil.DepthWriteEnable = false;
        gfx.ColorAttachments = { RHI::RHIBlendAttachmentDesc::AlphaBlend() };
        gfx.ColorAttachmentFormats = { colorFormat };
        gfx.SampleCount = 1u;
        nri::Pipeline* pso = RHI::RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
        if (pso) {
            m_PSOs.emplace(key, pso);
        }
        return pso;
    }

    bool NaniteVisualizePass::BeginFrame() {
        auto& device = RHI::RHIDevice::Get();
        if (!IsValid() || !device.CanCreateResources() || device.GetEpoch() != m_DeviceEpoch) {
            m_Diagnostic = "NANITE_VISUALIZE_BEGIN_FRAME: invalid pass or stale device epoch.";
            return false;
        }
        if (!m_DescriptorRing.EnsureIdleSlot(true)) {
            m_Diagnostic = "NANITE_VISUALIZE_BEGIN_FRAME: descriptor ring exhausted.";
            return false;
        }
        m_ActiveSlot = m_DescriptorRing.GetActiveSlotIndex();
        m_Prepared = false;
        return m_ActiveSlot < m_Slots.size();
    }

    bool NaniteVisualizePass::Prepare(const NaniteVisualizeDispatchInputs& inputs) {
        KITE_PROFILE_SCOPE("NaniteVisualizePass::Prepare");
        auto& device = RHI::RHIDevice::Get();
        if (!IsValid() || !device.CanCreateResources() || device.GetEpoch() != m_DeviceEpoch ||
            m_ActiveSlot >= m_Slots.size()) {
            m_Diagnostic = "NANITE_VISUALIZE_PREPARE: pass not initialized for current epoch.";
            return false;
        }
        if (inputs.Mode == NaniteVisualizeMode::None || inputs.Width == 0u || inputs.Height == 0u) {
            m_Diagnostic = "NANITE_VISUALIZE_PREPARE: invalid mode or viewport dimensions.";
            return false;
        }
        if (!inputs.VisBuffer || !inputs.VisBuffer->IsValid() || !inputs.VisBuffer->GetSRV()) {
            m_Diagnostic = "NANITE_VISUALIZE_PREPARE: VisBuffer SRV is invalid.";
            return false;
        }

        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool || !slot.Space8Set) {
            m_Diagnostic = "NANITE_VISUALIZE_PREPARE: descriptor pool/set unavailable.";
            return false;
        }

        const bool hasAtomicOverdraw = inputs.OverdrawTexture && inputs.OverdrawTexture->IsValid() && inputs.OverdrawTexture->GetSRV();
        const bool hasSceneDepth = inputs.SceneDepth && inputs.SceneDepth->IsValid() && inputs.SceneDepth->GetSRV();
        const bool hasDeformedArena = inputs.DeformedArena && inputs.DeformedArena->IsValid() && inputs.DeformedArena->GetSRV();
        const bool hasVSM = hasSceneDepth &&
                            inputs.VSMPageTable && inputs.VSMPageTable->IsValid() && inputs.VSMPageTable->GetSRV() &&
                            inputs.VSMViews && inputs.VSMViews->IsValid() && inputs.VSMViews->GetSRV() &&
                            inputs.VSMTotalViewCount > 0u && inputs.VSMPageTableEntryCount > 0u;
        const RHI::RHITexture* overdrawTex = hasAtomicOverdraw ? inputs.OverdrawTexture : &m_DummyOverdrawTex;
        const RHI::RHITexture* sceneDepthTex = hasSceneDepth ? inputs.SceneDepth : &m_DummySceneDepthTex;
        const RHI::RHIBuffer* drawRecBuf = (inputs.VisDrawRecords && inputs.VisDrawRecords->IsValid() && inputs.VisDrawRecords->GetSRV())
            ? inputs.VisDrawRecords : &m_DummyVisDrawRecBuf;
        const RHI::RHIBuffer* selClusterBuf = (inputs.SelectedClusters && inputs.SelectedClusters->IsValid() && inputs.SelectedClusters->GetSRV())
            ? inputs.SelectedClusters : &m_DummySelectedClusterBuf;
        const RHI::RHIBuffer* arenaBuf = (inputs.GeometryArena && inputs.GeometryArena->IsValid() && inputs.GeometryArena->GetSRV())
            ? inputs.GeometryArena : &m_DummyArenaBuf;
        const RHI::RHIBuffer* instBuf = (inputs.Instances && inputs.Instances->IsValid() && inputs.Instances->GetSRV())
            ? inputs.Instances : &m_DummyInstanceBuf;
        const RHI::RHIBuffer* pageStateBuf = (inputs.PageStates && inputs.PageStates->IsValid() && inputs.PageStates->GetSRV())
            ? inputs.PageStates : &m_DummyPageStateBuf;
        const RHI::RHIBuffer* deformedArenaBuf = hasDeformedArena ? inputs.DeformedArena : &m_DummyArenaBuf;
        const RHI::RHIBuffer* vgPagePoolBuf = (inputs.VGPagePool && inputs.VGPagePool->IsValid() && inputs.VGPagePool->GetSRV())
            ? inputs.VGPagePool : arenaBuf;
        const RHI::RHIBuffer* vsmPageTableBuf = hasVSM ? inputs.VSMPageTable : &m_DummyVSMPageTableBuf;
        const RHI::RHIBuffer* vsmViewsBuf = hasVSM ? inputs.VSMViews : &m_DummyVSMViewsBuf;

        NaniteVisualizeConstants cb{};
        cb.Width = inputs.Width;
        cb.Height = inputs.Height;
        cb.Mode = static_cast<uint32_t>(inputs.Mode);
        cb.Flags = (hasAtomicOverdraw ? kNaniteVisFlagHasAtomicOverdraw : 0u) |
                   (inputs.ShowBorders ? kNaniteVisFlagShowBorders : 0u) |
                   (inputs.LinearOutput ? kNaniteVisFlagLinearOutput : 0u) |
                   (hasVSM ? kNaniteVisFlagHasVSM : 0u) |
                   (hasDeformedArena ? kNaniteVisFlagHasDeformedArena : 0u);
        cb.DrawRecordCount = (inputs.VisDrawRecords && inputs.VisDrawRecords->IsValid()) ? inputs.DrawRecordCount : 0u;
        cb.SelectedClusterCount = (inputs.SelectedClusters && inputs.SelectedClusters->IsValid()) ? inputs.SelectedClusterCount : 0u;
        cb.InstanceCount = (inputs.Instances && inputs.Instances->IsValid()) ? inputs.InstanceCount : 0u;
        cb.ArenaTotalBytes = (inputs.GeometryArena && inputs.GeometryArena->IsValid())
            ? ((inputs.ArenaTotalBytes > 0u) ? inputs.ArenaTotalBytes : static_cast<uint32_t>(inputs.GeometryArena->GetSize()))
            : 0u;
        cb.PageStateCount = (inputs.PageStates && inputs.PageStates->IsValid()) ? inputs.PageStateCount : 0u;
        cb.ClustersPerPage = std::max(inputs.ClustersPerPage, 1u);
        cb.OverdrawScale = std::max(inputs.OverdrawScale, 1.0f);
        cb.BackgroundDim = std::clamp(inputs.BackgroundDim, 0.0f, 1.0f);
        cb.InvViewProjection = inputs.InvViewProjection;
        cb.DeformedArenaTotalBytes = hasDeformedArena
            ? ((inputs.DeformedArenaTotalBytes > 0u) ? inputs.DeformedArenaTotalBytes : static_cast<uint32_t>(inputs.DeformedArena->GetSize()))
            : 0u;
        cb.VSMDirectionalViewCount = hasVSM ? inputs.VSMDirectionalViewCount : 0u;
        cb.VSMTotalViewCount = hasVSM ? inputs.VSMTotalViewCount : 0u;
        cb.VSMPageTableEntryCount = hasVSM ? inputs.VSMPageTableEntryCount : 0u;

        if (!slot.ConstantsBuffer.UpdateData(&cb, sizeof(cb))) {
            m_Diagnostic = "NANITE_VISUALIZE_PREPARE: failed updating NaniteVisualizeConstants.";
            return false;
        }

        const std::array<nri::Descriptor*, 2> texSRVs = {
            inputs.VisBuffer->GetSRV(),
            overdrawTex->GetSRV()
        };
        const std::array<nri::Descriptor*, 8> bufSRVs = {
            drawRecBuf->GetSRV(),
            selClusterBuf->GetSRV(),
            arenaBuf->GetSRV(),
            instBuf->GetSRV(),
            pageStateBuf->GetSRV(),
            deformedArenaBuf->GetSRV(),
            vsmPageTableBuf->GetSRV(),
            vsmViewsBuf->GetSRV()
        };
        const std::array<nri::Descriptor*, 1> sceneDepthSRV = {
            sceneDepthTex->GetSRV()
        };
        const std::array<nri::Descriptor*, 1> vgPagePoolSRV = {
            vgPagePoolBuf->GetSRV()
        };
        if (!pool->UpdateTextureRange(slot.Space8Set, 0u, 0u, texSRVs) ||
            !pool->UpdateBufferRange(slot.Space8Set, 1u, 0u, bufSRVs) ||
            !pool->UpdateTextureRange(slot.Space8Set, 2u, 0u, sceneDepthSRV) ||
            !pool->UpdateBufferRange(slot.Space8Set, 3u, 0u, vgPagePoolSRV)) {
            m_Diagnostic = "NANITE_VISUALIZE_PREPARE: failed updating space8 descriptors.";
            return false;
        }

        m_ActiveVisBufferLease = inputs.VisBuffer->AcquireLease();
        m_ActiveOverdrawLease = overdrawTex->AcquireLease();
        m_ActiveSceneDepthLease = sceneDepthTex->AcquireLease();
        m_ActiveDrawRecLease = drawRecBuf->AcquireLease();
        m_ActiveSelectedClusterLease = selClusterBuf->AcquireLease();
        m_ActiveArenaLease = arenaBuf->AcquireLease();
        m_ActiveInstancesLease = instBuf->AcquireLease();
        m_ActivePageStatesLease = pageStateBuf->AcquireLease();
        m_ActiveDeformedArenaLease = deformedArenaBuf->AcquireLease();
        m_ActiveVGPagePoolLease = vgPagePoolBuf->AcquireLease();
        m_ActiveVSMPageTableLease = vsmPageTableBuf->AcquireLease();
        m_ActiveVSMViewsLease = vsmViewsBuf->AcquireLease();
        m_Prepared = true;
        return true;
    }

    bool NaniteVisualizePass::DeclareReads(RenderGraph& graph,
                                           std::string_view passName,
                                           const NaniteVisualizeDispatchInputs& inputs) const {
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) return false;
        const auto& slot = m_Slots[m_ActiveSlot];
        const RHI::RHIBuffer* drawRecBuf = (inputs.VisDrawRecords && inputs.VisDrawRecords->IsValid())
            ? inputs.VisDrawRecords : &m_DummyVisDrawRecBuf;
        const RHI::RHIBuffer* selClusterBuf = (inputs.SelectedClusters && inputs.SelectedClusters->IsValid())
            ? inputs.SelectedClusters : &m_DummySelectedClusterBuf;
        const RHI::RHIBuffer* arenaBuf = (inputs.GeometryArena && inputs.GeometryArena->IsValid())
            ? inputs.GeometryArena : &m_DummyArenaBuf;
        const RHI::RHIBuffer* instBuf = (inputs.Instances && inputs.Instances->IsValid())
            ? inputs.Instances : &m_DummyInstanceBuf;
        const RHI::RHIBuffer* pageStateBuf = (inputs.PageStates && inputs.PageStates->IsValid())
            ? inputs.PageStates : &m_DummyPageStateBuf;
        const RHI::RHIBuffer* deformedArenaBuf = (inputs.DeformedArena && inputs.DeformedArena->IsValid())
            ? inputs.DeformedArena : &m_DummyArenaBuf;
        const RHI::RHIBuffer* vgPagePoolBuf = (inputs.VGPagePool && inputs.VGPagePool->IsValid())
            ? inputs.VGPagePool : arenaBuf;
        const RHI::RHIBuffer* vsmPageTableBuf = (inputs.VSMPageTable && inputs.VSMPageTable->IsValid() && inputs.VSMTotalViewCount > 0u)
            ? inputs.VSMPageTable : &m_DummyVSMPageTableBuf;
        const RHI::RHIBuffer* vsmViewsBuf = (inputs.VSMViews && inputs.VSMViews->IsValid() && inputs.VSMTotalViewCount > 0u)
            ? inputs.VSMViews : &m_DummyVSMViewsBuf;

        return graph.DeclareBuffer(passName, slot.ConstantsBuffer.AcquireLease(),
                                   RHI::RHIAccess::ConstantBuffer, RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, drawRecBuf->AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, selClusterBuf->AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, arenaBuf->AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, instBuf->AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, pageStateBuf->AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, deformedArenaBuf->AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, vgPagePoolBuf->AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, vsmPageTableBuf->AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, vsmViewsBuf->AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
               graph.DeclareRead(passName, slot.Space8Set);
    }

    bool NaniteVisualizePass::DeclarePass(RenderGraph& graph,
                                          std::string_view passName,
                                          RenderGraph::Resource visBufferRes,
                                          RenderGraph::Resource targetColorRes,
                                          const NaniteVisualizeDispatchInputs& inputs,
                                          RenderGraph::Resource overdrawRes,
                                          std::vector<std::string> dependencies) const {
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) return false;
        std::vector<RenderGraph::Use> uses = {
            { visBufferRes, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { targetColorRes, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Load }
        };
        if (overdrawRes != UINT32_MAX && inputs.OverdrawTexture && inputs.OverdrawTexture->IsValid()) {
            uses.push_back({ overdrawRes, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
        }
        graph.AddPass(std::string(passName), std::move(uses), std::move(dependencies));
        return DeclareReads(graph, passName, inputs);
    }

    bool NaniteVisualizePass::Record(RHI::RHICommandBuffer& commands,
                                     const NaniteVisualizeDispatchInputs& inputs,
                                     bool manageRenderingPass) {
        KITE_PROFILE_SCOPE("NaniteVisualizePass::Record");
        if (!IsValid() || !m_Prepared || m_ActiveSlot >= m_Slots.size() || !commands.IsRecording()) {
            m_Diagnostic = "NANITE_VISUALIZE_RECORD: pass not prepared or command buffer inactive.";
            return false;
        }
        nri::Descriptor* rtv = inputs.TargetColorRTVOverride
            ? inputs.TargetColorRTVOverride
            : ((inputs.TargetColor && inputs.TargetColor->IsValid()) ? inputs.TargetColor->GetRTV() : nullptr);
        if (!rtv) {
            m_Diagnostic = "NANITE_VISUALIZE_RECORD: target RTV is invalid.";
            return false;
        }
        nri::Format fmt = inputs.TargetColorFormat;
        if (fmt == nri::Format::UNKNOWN && inputs.TargetColor && inputs.TargetColor->IsValid()) {
            fmt = RHI::ToNRIFormat(inputs.TargetColor->GetFormat());
        }
        nri::Pipeline* pso = GetOrCreatePipeline(fmt);
        if (!pso) {
            m_Diagnostic = "NANITE_VISUALIZE_RECORD: failed creating graphics pipeline for target format.";
            return false;
        }

        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool || !slot.Space8Set) return false;

        commands.KeepAlive(slot.ConstantsBuffer.AcquireLease());
        commands.KeepAlive(m_ActiveVisBufferLease);
        commands.KeepAlive(m_ActiveOverdrawLease);
        commands.KeepAlive(m_ActiveSceneDepthLease);
        commands.KeepAlive(m_ActiveDrawRecLease);
        commands.KeepAlive(m_ActiveSelectedClusterLease);
        commands.KeepAlive(m_ActiveArenaLease);
        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(m_ActivePageStatesLease);
        commands.KeepAlive(m_ActiveDeformedArenaLease);
        commands.KeepAlive(m_ActiveVGPagePoolLease);
        commands.KeepAlive(m_ActiveVSMPageTableLease);
        commands.KeepAlive(m_ActiveVSMViewsLease);
        if (inputs.TargetColor && inputs.TargetColor->IsValid()) {
            commands.KeepAlive(inputs.TargetColor->AcquireLease());
        }

        const bool insideValidatedGraph = RHI::RHIDevice::Get().GetResources().HasAccessValidator(commands.GetNative());
        if (!insideValidatedGraph) {
            if (manageRenderingPass && inputs.TargetColor && inputs.TargetColor->IsValid()) {
                commands.TransitionTexture(inputs.TargetColor->GetNative(),
                                           RHI::RHIResourceLayout::Undefined,
                                           RHI::RHIResourceLayout::ColorAttachment);
            }
        }

        if (manageRenderingPass) {
            nri::AttachmentDesc col{};
            col.descriptor = rtv;
            col.loadOp = nri::LoadOp::LOAD;
            col.storeOp = nri::StoreOp::STORE;
            nri::RenderingDesc rd{};
            rd.colors = &col;
            rd.colorNum = 1u;
            commands.BeginRendering(rd);
        }

        pool->Bind(commands.GetNative());
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Layout);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space8Set, nri::BindPoint::GRAPHICS);
        commands.SetRootDescriptor(0u, slot.ConstantsBuffer.GetCBV(), 0u, nri::BindPoint::GRAPHICS);
        commands.SetViewport({
            0.0f, 0.0f,
            static_cast<float>(inputs.Width),
            static_cast<float>(inputs.Height),
            0.0f, 1.0f
        });
        commands.SetScissor({
            0, 0,
            static_cast<nri::Dim_t>(inputs.Width),
            static_cast<nri::Dim_t>(inputs.Height)
        });
        commands.SetPipeline(pso);
        commands.Draw(3u, 1u, 0u, 0u);

        if (manageRenderingPass) {
            commands.EndRendering();
        }
        return true;
    }

    void NaniteVisualizePass::StampCompletion(RHI::RHICompletionToken token) {
        if (m_DescriptorRing.IsValid()) {
            m_DescriptorRing.StampActiveCompletion(token);
        }
        m_Prepared = false;
    }

} // namespace Kite
