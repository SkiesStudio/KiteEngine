#include "DDGIPass.hpp"
#include "SceneFrameState.hpp"
#include <Kite/GIService.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <Kite/ViewContext.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace Kite::Passes {
    using namespace RHI;
    static_assert(sizeof(DDGICaptureDraw{}.PushConstants) == sizeof(RHIObjectPushConstants),
        "DDGICaptureDraw push constant staging must match 128-byte RHIObjectPushConstants");

    bool DDGIPass::Init(const RHIDevice& device) {
        Shutdown();
        if (!m_Sampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge))) {
            KITE_CORE_WARN("DDGIPass: Failed to initialize Linear Clamp Sampler.");
            Shutdown();
            return false;
        }
        if (!CompileShaders(device) || !CreatePipelineLayout() || !CreatePipelines() || !InitRTResources(device)) {
            Shutdown();
            return false;
        }
        RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc.MaxDescriptorSets = 12;
        ringDesc.PoolDesc.MaxTextures = 16;
        ringDesc.PoolDesc.MaxSamplers = 8;
        ringDesc.PoolDesc.MaxStorageTextures = 8;
        ringDesc.PoolDesc.MaxStorageStructuredBuffers = 8;
        ringDesc.PoolDesc.MaxConstantBuffers = 8;
        ringDesc.MinSlots = 3;
        ringDesc.MaxSlots = 8;
        ringDesc.DebugName = "DDGIDescriptorRing";
        if (!m_DescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& sets) {
                sets.resize(3, nullptr);
                sets[0] = pool.AllocateDescriptorSet(m_PipelineLayout, 0);
                sets[1] = pool.AllocateDescriptorSet(m_PipelineLayout, 1);
                sets[2] = pool.AllocateDescriptorSet(m_PipelineLayout, 0);
                if (!sets[0] || !sets[1] || !sets[2]) return false;
                return pool.UpdateSampler(sets[0], 1, 0, m_Sampler.GetNative()) &&
                       pool.UpdateSampler(sets[2], 1, 0, m_Sampler.GetNative());
            })) {
            Shutdown();
            return false;
        }
        for (size_t i = 0; i < m_CaptureSceneNames.size(); ++i) {
            m_CaptureSceneNames[i] = "DDGICapScene_" + std::to_string(i);
            m_CaptureSkyNames[i] = "DDGICapSky_" + std::to_string(i);
        }
        for (auto& state : m_ViewDirtyStates) {
            state = {};
            state.DirtyQueue.reserve(256);
        }
        RHIBufferRingDesc constRingDesc{};
        constRingDesc.BufferDesc = RHIBufferDesc::Constant(
            sizeof(RHIDDGIConstants), RHIMemoryLocation::HostUpload, "DDGIConstantsBuffer");
        constRingDesc.MinSlots = 3;
        constRingDesc.MaxSlots = 8;
        const RHIDDGIConstants disabledConstants{};
        if (!m_ConstantRing.Init(constRingDesc, &disabledConstants) ||
            !m_DisabledConstantBuffer.Init(RHIBufferDesc::Constant(sizeof(RHIDDGIConstants), RHIMemoryLocation::HostUpload, "DisabledDDGIConstantsBuffer"))) {
            Shutdown();
            return false;
        }
        if (!m_DisabledConstantBuffer.UpdateData(&disabledConstants, sizeof(disabledConstants))) {
            Shutdown();
            return false;
        }
        if (m_MemoryTelemetryDomainId == UINT32_MAX) {
            m_MemoryTelemetryDomainId = MemoryTelemetryRegistry::Get().RegisterCustomDomain(
                "DDGICascadeAtlas", MemoryDomainKind::PhysicalBacking);
        }
        UpdateMemoryTelemetry(0ull);
        m_Initialized = true;
        return true;
    }

    bool DDGIPass::BeginFrame() {
        if (!m_Initialized || m_ConstantRing.AcquireIdle() == nullptr || !BeginRTFrame()) {
            return false;
        }
        if (m_LastRecordedReadbackSlot < m_RelocationReadbackRing.size()) {
            auto& stale = m_RelocationReadbackRing[m_LastRecordedReadbackSlot];
            if (!stale.Token) {
                stale.Pending = false;
                stale.Count = 0u;
            }
            m_LastRecordedReadbackSlot = UINT32_MAX;
        }
        return true;
    }

    void DDGIPass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();
        m_SeedPipeline = nullptr;
        m_IrradiancePipeline = nullptr;
        m_DistancePipeline = nullptr;
        m_RelocatePipeline = nullptr;
        m_CaptureColor.Shutdown();
        m_CaptureDepth.Shutdown();
        m_RelocationFeedbackGPU.Shutdown();
        for (auto& slot : m_RelocationReadbackRing) {
            slot.Buffer.Shutdown();
            slot.Token = {};
            slot.Pending = false;
            slot.Count = 0;
        }
        m_LastRecordedReadbackSlot = UINT32_MAX;
        for (auto& state : m_ViewDirtyStates) {
            state = {};
        }
        UpdateMemoryTelemetry(0ull);
        m_PipelineLayout.Shutdown();
        m_ConstantRing.Shutdown();
        m_DisabledConstantBuffer.Shutdown();
        m_DescriptorRing.Shutdown();
        m_Sampler.Shutdown();
        m_SeedShader = {};
        m_UpdateIrradianceShader = {};
        m_UpdateDistanceShader = {};
        m_RelocateShader = {};
        ShutdownRTResources();
        m_Initialized = false;
    }

    void DDGIPass::ResetMemoryTelemetry() {
        UpdateMemoryTelemetry(0ull);
    }

    void DDGIPass::UpdateMemoryTelemetry(uint64_t bytes) {
        if (m_MemoryTelemetryDomainId != UINT32_MAX) {
            MemoryTelemetryRegistry::Get().SetGauge(m_MemoryTelemetryDomainId, bytes);
        }
    }

    void DDGIPass::StampCompletion(RHI::RHICompletionToken token) {
        m_DescriptorRing.StampAllActiveInUse(token);
        m_ConstantRing.StampAllActiveInUse(token);
        StampRTCompletion(token);
        if (m_LastRecordedReadbackSlot < m_RelocationReadbackRing.size()) {
            m_RelocationReadbackRing[m_LastRecordedReadbackSlot].Token = token;
            m_LastRecordedReadbackSlot = UINT32_MAX;
        }
    }

    bool DDGIPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("DDGI.hlsl", shaderPath, shaderSource, "DDGIPass")) return false;
        return CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSSeedClear", RHIShaderStage::Compute,
                   m_SeedShader, "DDGIPass Seed CS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSUpdateIrradiance", RHIShaderStage::Compute,
                   m_UpdateIrradianceShader, "DDGIPass Irradiance CS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSUpdateDistanceMoments", RHIShaderStage::Compute,
                   m_UpdateDistanceShader, "DDGIPass Distance CS") &&
               CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSRelocateAndClassifyProbes", RHIShaderStage::Compute,
                   m_RelocateShader, "DDGIPass Relocate CS");
    }

    bool DDGIPass::CreatePipelineLayout() {
        nri::RootDescriptorDesc root{};
        root.registerIndex = 0;
        root.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        root.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc ranges[2]{};
        ranges[0].baseRegisterIndex = 0;
        ranges[0].descriptorNum = 2;
        ranges[0].descriptorType = nri::DescriptorType::TEXTURE;
        ranges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
        ranges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        ranges[1].baseRegisterIndex = 0;
        ranges[1].descriptorNum = 1;
        ranges[1].descriptorType = nri::DescriptorType::SAMPLER;
        ranges[1].shaderStages = nri::StageBits::COMPUTE_SHADER;
        ranges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorRangeDesc storageRanges[2]{};
        storageRanges[0].baseRegisterIndex = 0;
        storageRanges[0].descriptorNum = 2;
        storageRanges[0].descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
        storageRanges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
        storageRanges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        storageRanges[1].baseRegisterIndex = 2;
        storageRanges[1].descriptorNum = 1;
        storageRanges[1].descriptorType = nri::DescriptorType::STORAGE_STRUCTURED_BUFFER;
        storageRanges[1].shaderStages = nri::StageBits::COMPUTE_SHADER;
        storageRanges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        nri::DescriptorSetDesc sets[2]{};
        sets[0].registerSpace = 1;
        sets[0].ranges = ranges;
        sets[0].rangeNum = 2;
        sets[1].registerSpace = 2;
        sets[1].ranges = storageRanges;
        sets[1].rangeNum = 2;

        nri::PipelineLayoutDesc layout{};
        layout.rootRegisterSpace = 0;
        layout.rootDescriptors = &root;
        layout.rootDescriptorNum = 1;
        layout.descriptorSets = sets;
        layout.descriptorSetNum = 2;
        layout.shaderStages = nri::StageBits::COMPUTE_SHADER;
        return m_PipelineLayout.Init(layout);
    }

    bool DDGIPass::CreatePipelines() {
        auto createCS = [&](const RHIShaderBytecode& shader) {
            RHIComputePipelineDesc desc;
            desc.Layout = &m_PipelineLayout;
            desc.ComputeShader = shader;
            return RHIPipelineCache::Get().GetOrCreateComputePipeline(desc);
        };
        m_SeedPipeline = createCS(m_SeedShader);
        m_IrradiancePipeline = createCS(m_UpdateIrradianceShader);
        m_DistancePipeline = createCS(m_UpdateDistanceShader);
        m_RelocatePipeline = createCS(m_RelocateShader);
        return m_SeedPipeline != nullptr &&
               m_IrradiancePipeline != nullptr &&
               m_DistancePipeline != nullptr &&
               m_RelocatePipeline != nullptr;
    }

    bool DDGIPass::EnsureScratchTargets() {
        auto& device = RHIDevice::Get();
        if (!device.CanCreateResources()) {
            return false;
        }
        uint32_t maxCols = 0, maxRows = 0, maxWidth = 0, maxHeight = 0;
        DDGIContract::ComputeCaptureScratchLayout(
            DDGIContract::HardMaxProbesPerFrame, maxCols, maxRows, maxWidth, maxHeight);
        const uint64_t epoch = device.GetEpoch();

        if (!m_CaptureColor.IsValid() ||
            m_CaptureColor.GetWidth() != maxWidth ||
            m_CaptureColor.GetHeight() != maxHeight ||
            m_CaptureColor.GetHandle().Epoch != epoch) {
            if (!m_CaptureColor.Init(RHITextureDesc::RenderTarget2D(
                    maxWidth, maxHeight, RHITextureFormat::RGBA16_FLOAT, "DDGICaptureColor"))) {
                return false;
            }
        }
        if (!m_CaptureDepth.IsValid() ||
            m_CaptureDepth.GetWidth() != maxWidth ||
            m_CaptureDepth.GetHeight() != maxHeight ||
            m_CaptureDepth.GetHandle().Epoch != epoch) {
            if (!m_CaptureDepth.Init(RHITextureDesc::DepthStencil2D(
                    maxWidth, maxHeight, RHITextureFormat::D32_FLOAT, "DDGICaptureDepth"))) {
                return false;
            }
        }
        if (!m_RelocationFeedbackGPU.IsValid() ||
            m_RelocationFeedbackGPU.GetHandle().Epoch != epoch) {
            if (!m_RelocationFeedbackGPU.Init(RHIBufferDesc::Structured(
                    DDGIContract::HardMaxProbesPerFrame,
                    sizeof(glm::vec4),
                    true,
                    RHIMemoryLocation::Device,
                    "DDGIRelocationFeedbackGPU"))) {
                return false;
            }
        }
        for (size_t i = 0; i < m_RelocationReadbackRing.size(); ++i) {
            auto& slot = m_RelocationReadbackRing[i];
            if (!slot.Buffer.IsValid() || slot.Buffer.GetHandle().Epoch != epoch) {
                slot.Token = {};
                slot.Pending = false;
                slot.Count = 0;
                RHIBufferDesc rbDesc{};
                rbDesc.Size = static_cast<uint64_t>(DDGIContract::HardMaxProbesPerFrame) * sizeof(glm::vec4);
                rbDesc.Usage = RHIBufferUsage::None;
                rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
                rbDesc.DebugName = "DDGIRelocationReadback_" + std::to_string(i);
                if (!slot.Buffer.Init(rbDesc)) {
                    return false;
                }
            }
        }
        return m_CaptureColor.GetRTV() && m_CaptureColor.GetSRV() &&
               m_CaptureDepth.GetDSV() && m_CaptureDepth.GetSRV() &&
               m_RelocationFeedbackGPU.IsValid() && m_RelocationFeedbackGPU.GetUAV() &&
               EnsureRTRayPayloadBuffer();
    }

    bool DDGIPass::EnsureDescriptorSets(nri::Descriptor* irradUAV, nri::Descriptor* distUAV, nri::Descriptor* neutralSRV) {
        if (!m_Sampler.IsValid() || !m_CaptureColor.GetSRV() || !m_CaptureDepth.GetSRV() ||
            !irradUAV || !distUAV || !neutralSRV || !m_RelocationFeedbackGPU.GetUAV()) {
            return false;
        }
        if (!m_DescriptorRing.EnsureIdleSlot(false)) {
            return false;
        }
        auto* pool = m_DescriptorRing.GetActivePool();
        auto* textureSet = m_DescriptorRing.GetActiveSet(0);
        auto* storageSet = m_DescriptorRing.GetActiveSet(1);
        auto* seedTextureSet = m_DescriptorRing.GetActiveSet(2);
        if (!pool || !textureSet || !storageSet || !seedTextureSet) {
            return false;
        }

        return pool->UpdateTexture(textureSet, 0, 0, m_CaptureColor.GetSRV()) &&
               pool->UpdateTexture(textureSet, 0, 1, m_CaptureDepth.GetSRV()) &&
               pool->UpdateSampler(textureSet, 1, 0, m_Sampler.GetNative()) &&
               pool->UpdateTexture(seedTextureSet, 0, 0, neutralSRV) &&
               pool->UpdateTexture(seedTextureSet, 0, 1, neutralSRV) &&
               pool->UpdateSampler(seedTextureSet, 1, 0, m_Sampler.GetNative()) &&
               pool->UpdateStorageTexture(storageSet, 0, 0, irradUAV) &&
               pool->UpdateStorageTexture(storageSet, 0, 1, distUAV) &&
               pool->UpdateBufferRange(storageSet, 1, 0, { m_RelocationFeedbackGPU.GetUAV() });
    }

    RenderPassResult DDGIPass::Configure(const RenderPassContext& context) {
        if (!IsInitialized()) {
            return RenderPassResult::Failed("DDGIPass: GPU resources not initialized");
        }
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return {RenderPassStatus::Disabled, "DDGIPass: disabled"};
        }
        if (!context.Capabilities.Compute || !context.Capabilities.StorageTextures) {
            return RenderPassResult::Failed("DDGIPass: compute/storage capability unavailable");
        }
        return {};
    }

    void DDGIPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->Enabled || !m_Frame->Plan) return;
        if (m_Frame->Plan->EffectiveBackend == DDGIBackendMode::RTDDGI &&
            SupportsRayTracing() &&
            m_Frame->RTInputs.ASManager && m_Frame->RTInputs.ASManager->GetTLAS().IsValid()) {
            DeclareRT(graph, *m_Frame->Plan, m_Frame->IrradAtlas, m_Frame->DistAtlas);
            return;
        }
        auto shadowAtlas = m_Frame->ShadowAtlas;
        auto localAtlas = m_Frame->LocalShadowAtlas;
        bool hasCascade = m_Frame->HasCascadeAtlas;
        bool hasLocal = m_Frame->HasLocalAtlas;
        if (m_Frame->FrameState) {
            const auto& s = m_Frame->FrameState->Shadows;
            shadowAtlas = s.CascadeAtlas;
            localAtlas = s.LocalShadowAtlas;
            hasCascade = s.SampledCascadeAtlas != nullptr;
            hasLocal = s.SampledLocalAtlas != nullptr;
        }
        Declare(graph, *m_Frame->Plan,
                m_Frame->CaptureColor, m_Frame->CaptureDepth,
                m_Frame->IrradAtlas, m_Frame->DistAtlas,
                shadowAtlas, localAtlas,
                hasCascade, hasLocal);
    }

    RenderPassResult DDGIPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return RenderPassResult::Failed("DDGIPass: missing frame binding");
        }
        m_Recorder.Reset(&context);
        if (m_Frame->FrameState) {
            if (!m_Frame->FrameState->PrepareSceneQueues(*context.Graph) ||
                !m_Frame->FrameState->PrepareDDGI(*context.Graph, *this, m_Frame->CaptureInputs, m_Frame->GraphBindings)) {
                return RenderPassResult::Failed("DDGIPass: failed to prepare DDGI plan");
            }
            m_Frame->Plan = &m_Frame->FrameState->DDGIPlanData;
        }
        if (!m_Frame->Plan) {
            return RenderPassResult::Failed("DDGIPass: missing frame plan");
        }
        if (m_Frame->Plan->NeedsClearPass &&
            !m_Recorder.PrepareUniform("DDGISeed", sizeof(RHIDDGIConstants))) {
            return RenderPassResult::Failed("DDGIPass: failed to prepare seed uniform");
        }
        if (m_Frame->Plan->EffectiveBackend == DDGIBackendMode::RTDDGI &&
            SupportsRayTracing() &&
            !m_Recorder.PrepareUniform("DDGIRayTrace", sizeof(RHIDDGIConstants))) {
            return RenderPassResult::Failed("DDGIPass: failed to prepare RT raytrace uniform");
        }
        if (!m_Recorder.PrepareUniform("DDGIUpdate", sizeof(RHIDDGIConstants))) {
            return RenderPassResult::Failed("DDGIPass: failed to prepare update uniform");
        }
        if (!m_Frame->FrameState && context.Graph &&
            !PrepareGraphBindings(*context.Graph, *m_Frame->Plan, m_Frame->GraphBindings)) {
            return RenderPassResult::Failed("DDGIPass: failed to prepare graph bindings");
        }
        return {};
    }

    RenderPassResult DDGIPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value() || !m_Frame->Plan) {
            return RenderPassResult::Failed("DDGIPass: missing frame inputs");
        }
        m_Recorder.SetContext(&context);
        uint32_t localDraw = 0;
        uint32_t localDispatch = 0;
        uint32_t& drawRef = m_Frame->DrawCount ? *m_Frame->DrawCount : localDraw;
        uint32_t& dispatchRef = m_Frame->DispatchCount ? *m_Frame->DispatchCount : localDispatch;
        if (!RecordSeedIfNeeded(*context.Commands, *m_Frame->Plan, m_Recorder, dispatchRef)) {
            const std::string gErr = context.Graph ? context.Graph->GetError() : std::string{};
            KITE_CORE_ERROR("DDGIPass::Record failed in RecordSeedIfNeeded (graph='{}')", gErr);
            return RenderPassResult::Failed("DDGIPass: seed recording failed: " + gErr);
        }
        if (m_Frame->Plan->EffectiveBackend == DDGIBackendMode::RTDDGI &&
            SupportsRayTracing() &&
            m_Frame->RTInputs.ASManager && m_Frame->RTInputs.ASManager->GetTLAS().IsValid()) {
            if (!RecordRTTrace(*m_Frame->Plan, m_Recorder, dispatchRef)) {
                const std::string gErr = context.Graph ? context.Graph->GetError() : std::string{};
                KITE_CORE_ERROR("DDGIPass::Record failed in RecordRTTrace (graph='{}')", gErr);
                return RenderPassResult::Failed("DDGIPass: RT raytrace recording failed: " + gErr);
            }
            if (!RecordRTUpdate(*m_Frame->Plan, m_Recorder, dispatchRef)) {
                const std::string gErr = context.Graph ? context.Graph->GetError() : std::string{};
                KITE_CORE_ERROR("DDGIPass::Record failed in RecordRTUpdate (graph='{}')", gErr);
                return RenderPassResult::Failed("DDGIPass: RT update recording failed: " + gErr);
            }
            return {};
        }
        if (!RecordCapture(*context.Commands, *m_Frame->Plan, m_Frame->CaptureInputs, m_Recorder, drawRef)) {
            const std::string gErr = context.Graph ? context.Graph->GetError() : std::string{};
            KITE_CORE_ERROR("DDGIPass::Record failed in RecordCapture (graph='{}', draws={}, faces={})",
                            gErr, m_Frame->Plan->Draws.size(), m_Frame->Plan->Faces.size());
            return RenderPassResult::Failed("DDGIPass: capture recording failed: " + gErr);
        }
        if (!RecordUpdate(*context.Commands, *m_Frame->Plan, m_Recorder, dispatchRef)) {
            const std::string gErr = context.Graph ? context.Graph->GetError() : std::string{};
            KITE_CORE_ERROR("DDGIPass::Record failed in RecordUpdate (graph='{}')", gErr);
            return RenderPassResult::Failed("DDGIPass: update recording failed: " + gErr);
        }
        return {};
    }

    void DDGIPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
    }

    void DDGIPass::Declare(
        RenderGraph& graph,
        const DDGIPlan& plan,
        RenderGraph::Resource captureColor,
        RenderGraph::Resource captureDepth,
        RenderGraph::Resource irradAtlas,
        RenderGraph::Resource distAtlas,
        RenderGraph::Resource shadowAtlas,
        RenderGraph::Resource localShadowAtlas,
        bool hasCascadeAtlas,
        bool hasLocalAtlas) {
        if (!plan.Active) {
            return;
        }
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        if (plan.NeedsClearPass) {
            const Access clearAccess = plan.ResetSeed ? Access::Write : Access::ReadWrite;
            graph.AddPass("DDGISeed", {
                {irradAtlas, Layout::ShaderResourceStorage, clearAccess},
                {distAtlas, Layout::ShaderResourceStorage, clearAccess}
            });
        }

        std::vector<RenderGraph::Use> capUses{
            {captureColor, Layout::ColorAttachment, Access::Write, Load::Clear},
            {captureDepth, Layout::DepthStencilWrite, Access::Write, Load::Clear}
        };
        if (!plan.ResetSeed) {
            capUses.push_back({irradAtlas, Layout::ShaderResource});
            capUses.push_back({distAtlas, Layout::ShaderResource});
        }
        if (hasCascadeAtlas) {
            capUses.push_back({shadowAtlas, Layout::ShaderResource});
        }
        if (hasLocalAtlas) {
            capUses.push_back({localShadowAtlas, Layout::ShaderResource});
        }
        graph.AddPass("DDGICapture", std::move(capUses));

        graph.AddPass("DDGIUpdate", {
            {captureColor, Layout::ShaderResource},
            {captureDepth, Layout::ShaderResource},
            {irradAtlas, Layout::ShaderResourceStorage, Access::ReadWrite},
            {distAtlas, Layout::ShaderResourceStorage, Access::ReadWrite}
        });
    }

    bool DDGIPass::PrepareGraphBindings(
        RenderGraph& graph,
        const DDGIPlan& plan,
        const DDGIGraphBindingInputs& b) {
        if (!plan.Active) {
            return true;
        }
        if (plan.EffectiveBackend == DDGIBackendMode::RTDDGI && m_Frame.has_value() && SupportsRayTracing()) {
            return PrepareRTBindings(graph, plan, b, m_Frame->RTInputs);
        }
        auto* neutral = RHIMaterial::GetDefaultWhiteTexture().get();
        auto* irradAtlas = b.IrradianceAtlas;
        auto* distAtlas = b.DistanceAtlas;
        if (!IsInitialized() || !irradAtlas || !distAtlas ||
            !irradAtlas->GetUAV() || !distAtlas->GetUAV() ||
            !irradAtlas->GetSRV() || !distAtlas->GetSRV() || !neutral || !neutral->GetSRV() ||
            !m_CaptureColor.GetSRV() || !m_CaptureDepth.GetSRV() ||
            !b.ForwardDescriptorPool) {
            return false;
        }

        auto* activeCB = m_ConstantRing.GetActiveBuffer();
        if (!activeCB || !activeCB->UpdateData(&plan.Constants, sizeof(plan.Constants))) {
            return false;
        }
        if (!b.CaptureOcclusionSet || !b.ForwardOcclusionSet ||
            !b.ForwardDescriptorPool->UpdateTextureRange(b.CaptureOcclusionSet, 0, 7,
                {plan.HasHistory ? irradAtlas->GetSRV() : neutral->GetSRV(),
                 plan.HasHistory ? distAtlas->GetSRV() : neutral->GetSRV()}) ||
            !b.ForwardDescriptorPool->UpdateTextureRange(b.ForwardOcclusionSet, 0, 7,
                {irradAtlas->GetSRV(), distAtlas->GetSRV()})) {
            return false;
        }

        // Capture pass descriptor & buffer read declarations
        if (!plan.CaptureConstantsCB || !plan.CaptureConstantsCB->GetCBV() ||
            !graph.DeclareRead("DDGICapture", plan.CaptureConstantsCB->GetCBV()) ||
            !graph.DeclareRead("DDGICapture", b.CaptureOcclusionSet) ||
            !graph.DeclareRead("DDGICapture", b.ForwardFogFallbackSet) ||
            !graph.DeclareRead("DDGICapture", b.DisabledFogCBV) ||
            !graph.DeclareRead("DDGICapture", b.DefaultMaterialSet) ||
            (b.DefaultInstanceCBV && !graph.DeclareRead("DDGICapture", b.DefaultInstanceCBV)) ||
            (b.SkinningPaletteSet && !graph.DeclareRead("DDGICapture", b.SkinningPaletteSet)) ||
            (b.SkinDrawConstantsCBV && !graph.DeclareRead("DDGICapture", b.SkinDrawConstantsCBV)) ||
            (b.ClusteredLightFallbackSet && !graph.DeclareRead("DDGICapture", b.ClusteredLightFallbackSet)) ||
            (b.VSMFallbackSet && !graph.DeclareRead("DDGICapture", b.VSMFallbackSet)) ||
            (b.BindlessSpace9Set && !graph.DeclareRead("DDGICapture", b.BindlessSpace9Set))) {
            return false;
        }
        for (auto* cbv : {b.LightCBV, b.CascadeShadowCBV, b.LocalShadowCBV, b.ReflectionProbeCBV}) {
            if (!cbv || !graph.DeclareRead("DDGICapture", cbv)) {
                return false;
            }
        }
        for (auto* probeSRV : b.ActiveProbePrefilterSRVs) {
            if (probeSRV && !graph.DeclareRead("DDGICapture", probeSRV)) {
                return false;
            }
        }
        if (b.HasSkybox && b.SkyboxDescriptorSet &&
            !graph.DeclareRead("DDGICapture", b.SkyboxDescriptorSet)) {
            return false;
        }
        for (const auto& face : plan.Faces) {
            if (!face.SceneCB || !graph.DeclareRead("DDGICapture", face.SceneCB->GetCBV())) {
                return false;
            }
            if (face.SkyCB && !graph.DeclareRead("DDGICapture", face.SkyCB->GetCBV())) {
                return false;
            }
        }
        auto& resources = RHIDevice::Get().GetResources();
        for (const auto& draw : plan.Draws) {
            if (!draw.MaterialCBV || !draw.MaterialSet) {
                return false;
            }
            if (draw.IsSkinned) {
                if (!draw.SkinnedMesh || !draw.SkinnedMesh->IsValid() ||
                    !graph.DeclareBuffer("DDGICapture", resources.Acquire(draw.SkinnedMesh->GetVertexHandle()), RHIAccess::VertexBuffer) ||
                    !graph.DeclareBuffer("DDGICapture", resources.Acquire(draw.SkinnedMesh->GetIndexHandle()), RHIAccess::IndexBuffer)) {
                    return false;
                }
            } else {
                if (!draw.Mesh || !draw.Mesh->IsValid() ||
                    !graph.DeclareBuffer("DDGICapture", resources.Acquire(draw.Mesh->GetVertexHandle()), RHIAccess::VertexBuffer) ||
                    !graph.DeclareBuffer("DDGICapture", resources.Acquire(draw.Mesh->GetIndexHandle()), RHIAccess::IndexBuffer)) {
                    return false;
                }
            }
            if (!graph.DeclareRead("DDGICapture", draw.MaterialCBV) ||
                !graph.DeclareRead("DDGICapture", draw.MaterialSet)) {
                return false;
            }
        }

        if (!EnsureDescriptorSets(irradAtlas->GetUAV(), distAtlas->GetUAV(), neutral->GetSRV())) {
            return false;
        }

        auto* textureSet = m_DescriptorRing.GetActiveSet(0);
        auto* seedTextureSet = m_DescriptorRing.GetActiveSet(2);
        if (!textureSet || !seedTextureSet) {
            return false;
        }
        if (!m_RelocationFeedbackGPU.IsValid() ||
            !graph.DeclareBuffer("DDGIUpdate", m_RelocationFeedbackGPU.AcquireLease(),
                                 RHIAccess::ShaderResourceStorage | RHIAccess::CopySource,
                                 RenderGraph::Access::Write, false, "DDGIRelocationFeedbackGPU") ||
            (plan.NeedsClearPass &&
             !graph.DeclareBuffer("DDGISeed", m_RelocationFeedbackGPU.AcquireLease(),
                                  RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write,
                                  false, "DDGIRelocationFeedbackGPU"))) {
            return false;
        }
        if (plan.ReadbackSlotIndex < m_RelocationReadbackRing.size() &&
            plan.UpdateCount > 0u &&
            m_RelocationReadbackRing[plan.ReadbackSlotIndex].Buffer.IsValid() &&
            !graph.DeclareBuffer("DDGIUpdate",
                                 m_RelocationReadbackRing[plan.ReadbackSlotIndex].Buffer.AcquireLease(),
                                 RHIAccess::CopyDest, RenderGraph::Access::Write,
                                 false, "DDGIRelocationReadback")) {
            return false;
        }

        // Only declare SRV descriptor set reads via DeclareRead; DDGISeed uses neutral SRVs so it has no hazard with DDGICaptureDepth
        if (plan.NeedsClearPass && !graph.DeclareRead("DDGISeed", seedTextureSet)) {
            return false;
        }
        return graph.DeclareRead("DDGIUpdate", textureSet);
    }

    bool DDGIPass::RecordCapture(
        RHICommandBuffer& cmd,
        const DDGIPlan& plan,
        const DDGICaptureRecordInputs& inputs,
        PassRecorder& recorder,
        uint32_t& outDrawCount) {
        (void)cmd;
        if (!plan.Active) {
            return true;
        }
        if (!inputs.CapturePipeline || !inputs.ForwardPipelineLayout || !inputs.ForwardDescriptorPool ||
            !m_CaptureColor.IsValid() || !m_CaptureDepth.IsValid()) {
            KITE_CORE_ERROR("DDGIPass::RecordCapture missing prerequisites (pipe={}, layout={}, pool={})",
                            inputs.CapturePipeline != nullptr,
                            inputs.ForwardPipelineLayout != nullptr,
                            inputs.ForwardDescriptorPool != nullptr);
            return false;
        }
        if (!recorder.BeginPass("DDGICapture")) {
            KITE_CORE_ERROR("DDGIPass::RecordCapture BeginPass failed");
            return false;
        }
        RHICommandBuffer& activeCmd = recorder.Commands();

        nri::AttachmentDesc colorAttach{};
        colorAttach.descriptor = m_CaptureColor.GetRTV();
        colorAttach.loadOp = nri::LoadOp::CLEAR;
        colorAttach.storeOp = nri::StoreOp::STORE;
        colorAttach.clearValue.color.f = { 0.0f, 0.0f, 0.0f, 1.0f }; // Alpha 1.0 keeps sky/miss distinct from backface 0.0

        nri::AttachmentDesc depthAttach{};
        depthAttach.descriptor = m_CaptureDepth.GetDSV();
        depthAttach.loadOp = nri::LoadOp::CLEAR;
        depthAttach.storeOp = nri::StoreOp::STORE;
        depthAttach.clearValue.depthStencil.depth = 0.0f;

        nri::RenderingDesc renderDesc{};
        renderDesc.colors = &colorAttach;
        renderDesc.colorNum = 1;
        renderDesc.depth = depthAttach;
        recorder.BeginRendering(renderDesc);

        const float faceResF = static_cast<float>(DDGIContract::CaptureFaceResolution);
        const auto faceResI = static_cast<nri::Dim_t>(DDGIContract::CaptureFaceResolution);

        // Pass 1 across all probe face tiles: opaque geometry
        if (!plan.Draws.empty()) {
            activeCmd.SetPipeline(inputs.CapturePipeline);
            activeCmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, *inputs.ForwardPipelineLayout);
            activeCmd.SetRootDescriptor(1, inputs.LightCBV);
            activeCmd.SetRootDescriptor(3, inputs.CascadeShadowCBV);
            activeCmd.SetRootDescriptor(4, inputs.LocalShadowCBV);
            activeCmd.SetRootDescriptor(5, inputs.ReflectionProbeCBV);
            activeCmd.SetRootDescriptor(6, inputs.DisabledFogCBV);
            activeCmd.SetRootDescriptor(7, plan.CaptureConstantsCB->GetCBV());
            if (inputs.DefaultInstanceCBV) {
                activeCmd.SetRootDescriptor(8, inputs.DefaultInstanceCBV);
            }
            inputs.ForwardDescriptorPool->Bind(activeCmd.GetNative());
            if (!recorder.BindDescriptor(1, inputs.CaptureOcclusionSet, nri::BindPoint::GRAPHICS) ||
                !recorder.BindDescriptor(2, inputs.ForwardFogFallbackSet, nri::BindPoint::GRAPHICS) ||
                (inputs.ClusteredLightFallbackSet &&
                 !recorder.BindDescriptor(4, inputs.ClusteredLightFallbackSet, nri::BindPoint::GRAPHICS)) ||
                (inputs.VSMFallbackSet &&
                 !recorder.BindDescriptor(5, inputs.VSMFallbackSet, nri::BindPoint::GRAPHICS)) ||
                (inputs.BindlessSpace9Set &&
                 !recorder.BindDescriptor(6, inputs.BindlessSpace9Set, nri::BindPoint::GRAPHICS))) {
                recorder.EndRendering();
                return false;
            }
            if (inputs.SkinningPaletteSet &&
                !recorder.BindDescriptor(3, inputs.SkinningPaletteSet, nri::BindPoint::GRAPHICS)) {
                recorder.EndRendering();
                return false;
            }

            nri::Pipeline* boundPipeline = inputs.CapturePipeline;
            nri::Descriptor* boundInstanceCBV = inputs.DefaultInstanceCBV;
            uint32_t boundInstanceCBOffset = 0;
            nri::Descriptor* boundMaterialCBV = nullptr;
            nri::DescriptorSet* boundMaterialSet = nullptr;
            const RHIMeshView* boundMesh = nullptr;
            const RHISkinnedMeshView* boundSkinnedMesh = nullptr;
            for (const auto& face : plan.Faces) {
                activeCmd.SetViewport({ static_cast<float>(face.TileX) * faceResF,
                                        static_cast<float>(face.TileY) * faceResF,
                                        faceResF, faceResF, 0.0f, 1.0f });
                activeCmd.SetScissor({ static_cast<int16_t>(face.TileX * DDGIContract::CaptureFaceResolution),
                                       static_cast<int16_t>(face.TileY * DDGIContract::CaptureFaceResolution),
                                       faceResI, faceResI });
                activeCmd.SetRootDescriptor(0, face.SceneCB->GetCBV());

                for (const auto& draw : plan.Draws) {
                    if (draw.WorldBoundsRadius > 0.0f && face.CaptureMaxDist > 0.0f) {
                        const glm::vec3 d = draw.WorldBoundsCenter - face.ProbeWorldPos;
                        const float maxR = face.CaptureMaxDist + draw.WorldBoundsRadius;
                        if (glm::dot(d, d) > maxR * maxR) {
                            continue;
                        }
                    }
                    nri::Pipeline* desiredPipeline = draw.IsSkinned ? inputs.SkinnedCapturePipeline : inputs.CapturePipeline;
                    if (!desiredPipeline) {
                        recorder.EndRendering();
                        return false;
                    }
                    if (boundPipeline != desiredPipeline) {
                        activeCmd.SetPipeline(desiredPipeline);
                        boundPipeline = desiredPipeline;
                    }
                    if (draw.MaterialCBV != boundMaterialCBV) {
                        activeCmd.SetRootDescriptor(2, draw.MaterialCBV);
                        boundMaterialCBV = draw.MaterialCBV;
                    }
                    if (draw.MaterialSet != boundMaterialSet) {
                        if (!recorder.BindDescriptor(0, draw.MaterialSet, nri::BindPoint::GRAPHICS)) {
                            recorder.EndRendering();
                            return false;
                        }
                        boundMaterialSet = draw.MaterialSet;
                    }
                    if (draw.IsSkinned) {
                        if (!inputs.SkinDrawConstantsCBV) {
                            recorder.EndRendering();
                            return false;
                        }
                        if (boundInstanceCBV != inputs.SkinDrawConstantsCBV || boundInstanceCBOffset != draw.SkinDrawCBOffset) {
                            activeCmd.SetRootDescriptor(8, inputs.SkinDrawConstantsCBV, draw.SkinDrawCBOffset);
                            boundInstanceCBV = inputs.SkinDrawConstantsCBV;
                            boundInstanceCBOffset = draw.SkinDrawCBOffset;
                        }
                        activeCmd.SetRootConstants(0, draw.PushConstants.data(), static_cast<uint32_t>(sizeof(draw.PushConstants)));
                        if (draw.SkinnedMesh != boundSkinnedMesh) {
                            draw.SkinnedMesh->Bind(activeCmd);
                            boundSkinnedMesh = draw.SkinnedMesh;
                            boundMesh = nullptr;
                        }
                        draw.SkinnedMesh->DrawSubmesh(activeCmd, draw.SubmeshIndex, 1u);
                        ++outDrawCount;
                    } else {
                        if (boundInstanceCBV != inputs.DefaultInstanceCBV || boundInstanceCBOffset != 0) {
                            if (inputs.DefaultInstanceCBV) {
                                activeCmd.SetRootDescriptor(8, inputs.DefaultInstanceCBV, 0);
                            }
                            boundInstanceCBV = inputs.DefaultInstanceCBV;
                            boundInstanceCBOffset = 0;
                        }
                        activeCmd.SetRootConstants(0, draw.PushConstants.data(), static_cast<uint32_t>(sizeof(draw.PushConstants)));
                        if (draw.Mesh != boundMesh) {
                            draw.Mesh->Bind(activeCmd);
                            boundMesh = draw.Mesh;
                            boundSkinnedMesh = nullptr;
                        }
                        draw.Mesh->DrawLOD(activeCmd, draw.LODIndex);
                        outDrawCount += static_cast<uint32_t>(draw.Mesh->GetSubmeshCount());
                    }
                }
            }
        }

        // Pass 2 across all probe face tiles: procedural/HDR skybox fill at depth == 1.0
        if (plan.HasSkyboxDraw && inputs.SkyboxPipeline && inputs.SkyboxPipelineLayout && inputs.SkyboxDescriptorSet) {
            activeCmd.SetPipeline(inputs.SkyboxPipeline);
            activeCmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, *inputs.SkyboxPipelineLayout);
            inputs.ForwardDescriptorPool->Bind(activeCmd.GetNative());
            if (!recorder.BindDescriptor(0, inputs.SkyboxDescriptorSet, nri::BindPoint::GRAPHICS)) {
                recorder.EndRendering();
                return false;
            }

            for (const auto& face : plan.Faces) {
                if (!face.SkyCB) {
                    continue;
                }
                activeCmd.SetViewport({ static_cast<float>(face.TileX) * faceResF,
                                        static_cast<float>(face.TileY) * faceResF,
                                        faceResF, faceResF, 0.0f, 1.0f });
                activeCmd.SetScissor({ static_cast<int16_t>(face.TileX * DDGIContract::CaptureFaceResolution),
                                       static_cast<int16_t>(face.TileY * DDGIContract::CaptureFaceResolution),
                                       faceResI, faceResI });
                activeCmd.SetRootDescriptor(0, face.SkyCB->GetCBV());
                activeCmd.Draw(3, 1, 0, 0);
                ++outDrawCount;
            }
        }

        recorder.EndRendering();
        return activeCmd.IsRecording();
    }

    bool DDGIPass::RecordSeedIfNeeded(
        RHICommandBuffer& cmd,
        const DDGIPlan& plan,
        PassRecorder& recorder,
        uint32_t& outDispatchCount) {
        (void)cmd;
        if (!plan.Active || !plan.NeedsClearPass) {
            return true;
        }
        auto* poolPtr = m_DescriptorRing.GetActivePool();
        auto* textureSet = m_DescriptorRing.GetActiveSet(2);
        auto* storageSet = m_DescriptorRing.GetActiveSet(1);
        if (!IsInitialized() || !poolPtr || !textureSet || !storageSet) {
            return false;
        }
        auto& pool = *poolPtr;

        if (!recorder.BeginPass("DDGISeed") ||
            !recorder.Uniform().UpdateData(&plan.Constants, sizeof(plan.Constants))) {
            return false;
        }
        RHICommandBuffer& activeCmd = recorder.Commands();
        activeCmd.SetPipeline(m_SeedPipeline);
        activeCmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_PipelineLayout);
        activeCmd.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
        pool.Bind(activeCmd.GetNative());
        if (!recorder.BindDescriptor(0, textureSet, nri::BindPoint::COMPUTE) ||
            !recorder.BindDescriptor(1, storageSet, nri::BindPoint::COMPUTE)) {
            return false;
        }
        activeCmd.Dispatch((plan.AtlasExtent.DistanceWidth + 7u) / 8u,
                           (plan.AtlasExtent.DistanceHeight + 7u) / 8u, 1u);
        ++outDispatchCount;
        return activeCmd.IsRecording();
    }

    bool DDGIPass::RecordUpdate(
        RHICommandBuffer& cmd,
        const DDGIPlan& plan,
        PassRecorder& recorder,
        uint32_t& outDispatchCount) {
        (void)cmd;
        if (!plan.Active) {
            return true;
        }
        if (plan.EffectiveBackend == DDGIBackendMode::RTDDGI) {
            std::string rtFallback;
            if (DispatchRTDDGIUpdate(plan, &rtFallback)) {
                return recorder.Commands().IsRecording();
            }
        }
        auto* poolPtr = m_DescriptorRing.GetActivePool();
        auto* textureSet = m_DescriptorRing.GetActiveSet(0);
        auto* storageSet = m_DescriptorRing.GetActiveSet(1);
        if (!IsInitialized() || !poolPtr || !textureSet || !storageSet) {
            return false;
        }
        auto& pool = *poolPtr;

        if (!recorder.BeginPass("DDGIUpdate") ||
            !recorder.Uniform().UpdateData(&plan.Constants, sizeof(plan.Constants))) {
            return false;
        }
        RHICommandBuffer& activeCmd = recorder.Commands();
        activeCmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_PipelineLayout);
        activeCmd.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
        pool.Bind(activeCmd.GetNative());
        if (!recorder.BindDescriptor(0, textureSet, nri::BindPoint::COMPUTE) ||
            !recorder.BindDescriptor(1, storageSet, nri::BindPoint::COMPUTE)) {
            return false;
        }

        activeCmd.SetPipeline(m_IrradiancePipeline);
        activeCmd.Dispatch(plan.UpdateCount, 1u, 1u);
        ++outDispatchCount;

        activeCmd.SetPipeline(m_DistancePipeline);
        activeCmd.Dispatch(plan.UpdateCount, 1u, 1u);
        ++outDispatchCount;

        activeCmd.SetPipeline(m_RelocatePipeline);
        activeCmd.Dispatch(plan.UpdateCount, 1u, 1u);
        ++outDispatchCount;

        if (plan.ReadbackSlotIndex < m_RelocationReadbackRing.size() &&
            plan.UpdateCount > 0u &&
            m_RelocationFeedbackGPU.IsValid()) {
            auto& rb = m_RelocationReadbackRing[plan.ReadbackSlotIndex];
            if (rb.Buffer.IsValid()) {
                const uint64_t copyBytes = static_cast<uint64_t>(plan.UpdateCount) * sizeof(glm::vec4);
                activeCmd.KeepAlive(rb.Buffer.AcquireLease());
                activeCmd.TransitionBuffer(m_RelocationFeedbackGPU.GetNative(), RHIAccess::ShaderResourceStorage, RHIAccess::CopySource);
                activeCmd.CopyBuffer(*rb.Buffer.GetNative(), 0ull, *m_RelocationFeedbackGPU.GetNative(), 0ull, copyBytes);
                activeCmd.TransitionBuffer(m_RelocationFeedbackGPU.GetNative(), RHIAccess::CopySource, RHIAccess::ShaderResourceStorage);
                m_LastRecordedReadbackSlot = plan.ReadbackSlotIndex;
            }
        }

        return activeCmd.IsRecording();
    }
}
