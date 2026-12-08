#include "RTDebugViewPass.hpp"
#include <Kite/RHI/RHIMaterial.hpp>
#include <algorithm>
#include <array>

namespace Kite::Passes {
    using namespace RHI;

    namespace {
        uint32_t CountDwords(const nri::PipelineLayoutDesc& desc) {
            uint32_t d = desc.rootDescriptorNum * 2u;
            for (uint32_t i = 0u; i < desc.rootConstantNum; ++i) {
                d += (desc.rootConstants[i].size + 3u) / 4u;
            }
            d += desc.descriptorSetNum;
            return d;
        }
    } // namespace

    RHI::RHITexture* RTDebugViewPass::EnsureDebugTarget(uint32_t width, uint32_t height) {
        const uint32_t w = std::max(1u, width);
        const uint32_t h = std::max(1u, height);
        if (m_DebugOutTexture.IsValid() &&
            m_DebugOutTexture.GetWidth() == w &&
            m_DebugOutTexture.GetHeight() == h) {
            return &m_DebugOutTexture;
        }
        m_DebugOutTexture.Shutdown();
        auto desc = RHITextureDesc::StorageTexture2D(w, h, RHITextureFormat::RGBA16_FLOAT, "RTDebugViewOut");
        desc.Usage = desc.Usage | RHITextureUsage::CopySource;
        if (!m_DebugOutTexture.Init(desc)) {
            m_DebugOutTexture.Shutdown();
            return nullptr;
        }
        return &m_DebugOutTexture;
    }

    bool RTDebugViewPass::Init(const RHIDevice& device) {
        Shutdown();
        const auto& caps = device.GetCapabilities();
        if (!caps.SupportsComputeShaders || !caps.SupportsStorageTextures) {
            return false;
        }

        m_SupportsRayQuery = caps.IsRayTracingSupported && caps.SupportsRayQuery &&
                             caps.SupportsShaderModel66 && device.HasRayTracingInterface();

        RHISamplerDesc sampDesc = RHISamplerDesc::Trilinear(RHIAddressMode::ClampToEdge);
        sampDesc.DebugName = "RTDebugViewSampler";
        if (!m_LinearSampler.Init(sampDesc)) {
            Shutdown();
            return false;
        }

        if (!m_DDGIConstantBuffer.Init(RHIBufferDesc::Constant(
                sizeof(DDGIContract::DDGIShaderConstants), RHIMemoryLocation::HostUpload, "RTDebugDDGIConsts"))) {
            Shutdown();
            return false;
        }

        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("RTDebugView.hlsl", shaderPath, shaderSource, "RTDebugViewPass")) {
            Shutdown();
            return false;
        }

        const std::vector<RHIShaderMacro> screenMacros = { { "KITE_RT_DEBUG_RAYQUERY", "0" } };
        if (!CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSDebugScreenBuffers",
                                     RHIShaderStage::Compute, m_ScreenShader, "RTDebugView Screen CS",
                                     screenMacros, nullptr, "6_0")) {
            Shutdown();
            return false;
        }

        // ScreenBuffers layout: b0, space1 (6 textures + 1 sampler), space2 (1 storage tex)
        {
            nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER };
            std::array<nri::DescriptorRangeDesc, 2> s1Ranges{};
            s1Ranges[0] = { 0u, 6u, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::PARTIALLY_BOUND };
            s1Ranges[1] = { 0u, 1u, nri::DescriptorType::SAMPLER, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };
            nri::DescriptorRangeDesc s2Range{ 0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };

            std::array<nri::DescriptorSetDesc, 2> sets{};
            sets[0] = { 1u, s1Ranges.data(), static_cast<uint32_t>(s1Ranges.size()), nri::DescriptorSetBits::NONE };
            sets[1] = { 2u, &s2Range, 1u, nri::DescriptorSetBits::NONE };

            nri::PipelineLayoutDesc layoutDesc{};
            layoutDesc.rootRegisterSpace = 0u;
            layoutDesc.rootDescriptors = &rootCB;
            layoutDesc.rootDescriptorNum = 1u;
            layoutDesc.descriptorSets = sets.data();
            layoutDesc.descriptorSetNum = static_cast<uint32_t>(sets.size());
            layoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;

            m_RootSignatureDwords = std::max(m_RootSignatureDwords, CountDwords(layoutDesc));
            if (CountDwords(layoutDesc) > 64u || !m_ScreenLayout.Init(layoutDesc)) {
                Shutdown();
                return false;
            }
            RHIComputePipelineDesc psoDesc{ &m_ScreenLayout, m_ScreenShader };
            m_ScreenPipeline = RHIPipelineCache::Get().GetOrCreateComputePipeline(psoDesc);
            if (!m_ScreenPipeline) {
                Shutdown();
                return false;
            }
            RHIDescriptorRingDesc ringDesc{};
            ringDesc.PoolDesc.MaxTextures = 16u;
            ringDesc.PoolDesc.MaxSamplers = 4u;
            ringDesc.PoolDesc.MaxStorageTextures = 4u;
            ringDesc.PoolDesc.MaxDescriptorSets = 4u;
            ringDesc.MinSlots = 3u;
            ringDesc.MaxSlots = 8u;
            ringDesc.DebugName = "RTDebugScreen_DescRing";
            if (!m_ScreenDescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& out) {
                    out.resize(2u, nullptr);
                    out[0] = pool.AllocateDescriptorSet(m_ScreenLayout, 0u);
                    out[1] = pool.AllocateDescriptorSet(m_ScreenLayout, 1u);
                    return out[0] != nullptr && out[1] != nullptr;
                })) {
                Shutdown();
                return false;
            }
        }

        if (m_SupportsRayQuery) {
            const std::vector<RHIShaderMacro> rqMacros = { { "KITE_RT_DEBUG_RAYQUERY", "1" } };
            if (CompileSceneShaderEntry(device, shaderSource, shaderPath, "CSDebugRayQuery",
                                        RHIShaderStage::Compute, m_RayQueryShader, "RTDebugView RayQuery CS",
                                        rqMacros, nullptr, "6_6")) {
                std::array<nri::RootDescriptorDesc, 2> rootCBs{};
                rootCBs[0] = { 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER };
                rootCBs[1] = { 1u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER };

                std::array<nri::DescriptorRangeDesc, 4> s1Ranges{};
                s1Ranges[0] = { 0u, 6u, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::PARTIALLY_BOUND };
                s1Ranges[1] = { 0u, 1u, nri::DescriptorType::SAMPLER, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };
                s1Ranges[2] = { 6u, 1u, nri::DescriptorType::ACCELERATION_STRUCTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };
                s1Ranges[3] = { 7u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };
                nri::DescriptorRangeDesc s2Range{ 0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };

                std::array<nri::DescriptorSetDesc, 2> sets{};
                sets[0] = { 1u, s1Ranges.data(), static_cast<uint32_t>(s1Ranges.size()), nri::DescriptorSetBits::NONE };
                sets[1] = { 2u, &s2Range, 1u, nri::DescriptorSetBits::NONE };

                nri::PipelineLayoutDesc layoutDesc{};
                layoutDesc.rootRegisterSpace = 0u;
                layoutDesc.rootDescriptors = rootCBs.data();
                layoutDesc.rootDescriptorNum = static_cast<uint32_t>(rootCBs.size());
                layoutDesc.descriptorSets = sets.data();
                layoutDesc.descriptorSetNum = static_cast<uint32_t>(sets.size());
                layoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;

                m_RootSignatureDwords = std::max(m_RootSignatureDwords, CountDwords(layoutDesc));
                if (CountDwords(layoutDesc) <= 64u && m_RayQueryLayout.Init(layoutDesc)) {
                    RHIComputePipelineDesc psoDesc{ &m_RayQueryLayout, m_RayQueryShader };
                    m_RayQueryPipeline = RHIPipelineCache::Get().GetOrCreateComputePipeline(psoDesc);
                    if (m_RayQueryPipeline) {
                        RHIDescriptorRingDesc ringDesc{};
                        ringDesc.PoolDesc.MaxTextures = 16u;
                        ringDesc.PoolDesc.MaxSamplers = 4u;
                        ringDesc.PoolDesc.MaxStructuredBuffers = 4u;
                        ringDesc.PoolDesc.MaxAccelerationStructures = 4u;
                        ringDesc.PoolDesc.MaxStorageTextures = 4u;
                        ringDesc.PoolDesc.MaxDescriptorSets = 4u;
                        ringDesc.MinSlots = 3u;
                        ringDesc.MaxSlots = 8u;
                        ringDesc.DebugName = "RTDebugRQ_DescRing";
                        if (!m_RayQueryDescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& out) {
                                out.resize(2u, nullptr);
                                out[0] = pool.AllocateDescriptorSet(m_RayQueryLayout, 0u);
                                out[1] = pool.AllocateDescriptorSet(m_RayQueryLayout, 1u);
                                return out[0] != nullptr && out[1] != nullptr;
                            })) {
                            m_RayQueryDescriptorRing.Shutdown();
                            m_RayQueryPipeline = nullptr;
                        }
                    }
                }
            }
        }

        m_Initialized = true;
        return true;
    }

    void RTDebugViewPass::Shutdown() {
        m_Frame = {};
        m_Recorder.Reset();
        m_RayQueryDescriptorRing.Shutdown();
        m_ScreenDescriptorRing.Shutdown();
        m_RayQueryPipeline = nullptr;
        m_ScreenPipeline = nullptr;
        m_RayQueryLayout.Shutdown();
        m_ScreenLayout.Shutdown();
        m_RayQueryShader = {};
        m_ScreenShader = {};
        m_DDGIConstantBuffer.Shutdown();
        m_LinearSampler.Shutdown();
        m_DebugOutTexture.Shutdown();
        m_RootSignatureDwords = 0u;
        m_SupportsRayQuery = false;
        m_Initialized = false;
    }

    void RTDebugViewPass::SetFrameInputs(const RTDebugViewBinding& binding) {
        m_Frame = binding;
    }

    RenderPassResult RTDebugViewPass::Configure(const RenderPassContext& context) {
        if (!IsInitialized() || !m_Frame.Enabled || m_Frame.Mode == RTDebugViewMode::None) {
            return { RenderPassStatus::Disabled, "RTDebugView: inactive" };
        }
        if (!context.Capabilities.Compute || !context.Capabilities.StorageTextures ||
            !m_Frame.SceneDepthTex || !m_Frame.SceneDepthTex->IsValid() ||
            m_Frame.DebugOutRes == UINT32_MAX || !m_DebugOutTexture.IsValid()) {
            return RenderPassResult::Failed("RTDebugView: missing required resources");
        }
        return {};
    }

    void RTDebugViewPass::Declare(RenderGraph& graph) {
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;

        std::vector<RenderGraph::Use> uses;
        if (m_Frame.SceneDepthRes != UINT32_MAX) {
            uses.push_back({ m_Frame.SceneDepthRes, Layout::ShaderResource });
        }
        if (m_Frame.HDRSceneRes != UINT32_MAX) {
            uses.push_back({ m_Frame.HDRSceneRes, Layout::ShaderResource });
        }
        if (m_Frame.RTShadowMaskRes != UINT32_MAX) {
            uses.push_back({ m_Frame.RTShadowMaskRes, Layout::ShaderResource });
        }
        if (m_Frame.RTReflectionRes != UINT32_MAX) {
            uses.push_back({ m_Frame.RTReflectionRes, Layout::ShaderResource });
        }
        if (m_Frame.DDGIIrradianceRes != UINT32_MAX && m_Frame.DDGIDistanceRes != UINT32_MAX) {
            uses.push_back({ m_Frame.DDGIIrradianceRes, Layout::ShaderResource });
            uses.push_back({ m_Frame.DDGIDistanceRes, Layout::ShaderResource });
        }
        uses.push_back({ m_Frame.DebugOutRes, Layout::ShaderResourceStorage, Access::Write });
        graph.AddPass(GetName(), std::move(uses));

        const bool tlasReady = m_RayQueryPipeline != nullptr &&
                               m_Frame.ASManager && m_Frame.ASManager->HasValidTLAS() &&
                               m_Frame.ASManager->GetInstanceMetaBuffer().IsValid();
        const bool useRQ = tlasReady &&
            (m_Frame.Mode == RTDebugViewMode::ASBounds ||
             m_Frame.Mode == RTDebugViewMode::RayHitDist ||
             m_Frame.Mode == RTDebugViewMode::DDGI);
        if (useRQ) {
            graph.DeclareAccelerationStructure(GetName(), m_Frame.ASManager->GetTLAS().AcquireLease(),
                                               RHIAccess::AccelerationStructureRead, Access::Read, false, "RayTracingTLAS");
            graph.DeclareBuffer(GetName(), m_Frame.ASManager->GetInstanceMetaBuffer().AcquireLease(),
                                RHIAccess::ShaderResourceRead, Access::Read, true, "RTInstanceMeta");
        }
    }

    RenderPassResult RTDebugViewPass::Prepare(const RenderPassContext& context) {
        m_Recorder.Reset();
        m_Recorder.SetContext(&context);
        if (!context.Graph) {
            return RenderPassResult::Failed("RTDebugView: missing render graph");
        }
        if (!m_Recorder.PrepareUniform(GetName(), sizeof(RTDebugViewConstants))) {
            return RenderPassResult::Failed("RTDebugView: failed preparing pass uniform");
        }
        auto declareTexRead = [&](RHITexture* tex) -> bool {
            return !tex || !tex->IsValid() || !tex->GetSRV() || context.Graph->DeclareRead(GetName(), tex->GetSRV());
        };
        if (!declareTexRead(m_Frame.SceneDepthTex) ||
            !declareTexRead(m_Frame.HDRSceneTex) ||
            !declareTexRead(m_Frame.RTShadowMaskTex) ||
            !declareTexRead(m_Frame.RTReflectionTex) ||
            !declareTexRead(m_Frame.DDGIIrradianceTex) ||
            !declareTexRead(m_Frame.DDGIDistanceTex)) {
            return RenderPassResult::Failed("RTDebugView: texture declare failed: " + context.Graph->GetError());
        }
        if (auto* fallbackBlack = RHIMaterial::GetDefaultTransparentBlackTexture().get();
            fallbackBlack && fallbackBlack->GetSRV() &&
            !context.Graph->DeclareRead(GetName(), fallbackBlack->GetSRV())) {
            return RenderPassResult::Failed("RTDebugView: fallback declare failed");
        }

        const bool tlasReady = m_RayQueryPipeline != nullptr &&
                               m_Frame.ASManager && m_Frame.ASManager->HasValidTLAS() &&
                               m_Frame.ASManager->GetInstanceMetaBuffer().IsValid();
        const bool useRQ = tlasReady &&
            (m_Frame.Mode == RTDebugViewMode::ASBounds ||
             m_Frame.Mode == RTDebugViewMode::RayHitDist ||
             m_Frame.Mode == RTDebugViewMode::DDGI);
        if (useRQ) {
            if (!context.Graph->DeclareBuffer(GetName(), m_DDGIConstantBuffer.AcquireLease(), RHIAccess::ConstantBuffer) ||
                !context.Graph->DeclareRead(GetName(), m_DDGIConstantBuffer.GetCBV())) {
                return RenderPassResult::Failed("RTDebugView: CBV declare failed: " + context.Graph->GetError());
            }
        }
        return {};
    }

    RenderPassResult RTDebugViewPass::Record(const RenderPassContext& context) {
        if (!m_Frame.Camera || !m_Frame.Settings) {
            return RenderPassResult::Failed("RTDebugView: missing camera or settings");
        }
        RHITexture* fallbackBlack = RHIMaterial::GetDefaultTransparentBlackTexture().get();
        if (!fallbackBlack || !fallbackBlack->GetSRV()) {
            return RenderPassResult::Failed("RTDebugView: missing default fallback texture");
        }

        const bool tlasReady = m_RayQueryPipeline != nullptr &&
                               m_Frame.ASManager && m_Frame.ASManager->HasValidTLAS() &&
                               m_Frame.ASManager->GetInstanceMetaBuffer().IsValid();
        const bool useRQ = tlasReady &&
            (m_Frame.Mode == RTDebugViewMode::ASBounds ||
             m_Frame.Mode == RTDebugViewMode::RayHitDist ||
             m_Frame.Mode == RTDebugViewMode::DDGI);

        RHIDescriptorRing& ring = useRQ ? m_RayQueryDescriptorRing : m_ScreenDescriptorRing;
        if (!ring.EnsureIdleSlot(false)) {
            return RenderPassResult::Failed("RTDebugView: descriptor ring busy");
        }
        m_Recorder.SetContext(&context);

        glm::vec3 tlOffset(0.0f);
        glm::vec3 camPosTLAS = m_Frame.Camera->GetPosition();
        if (m_Frame.World) {
            tlOffset = m_Frame.World->HasViewOrigin ? glm::vec3(0.0f) : glm::vec3(m_Frame.World->ViewOriginD);
            camPosTLAS = (m_Frame.World->HasViewOrigin
                ? m_Frame.Camera->MakeRelativeToOrigin(m_Frame.World->ViewOriginD).GetPosition()
                : m_Frame.Camera->GetPosition()) - tlOffset;
        }

        RTDebugViewConstants consts{};
        consts.InvViewProj = glm::inverse(m_Frame.ViewProjectionZO);
        consts.ScreenSize = glm::vec4(
            static_cast<float>(m_Frame.Width), static_cast<float>(m_Frame.Height),
            1.0f / static_cast<float>(std::max(1u, m_Frame.Width)),
            1.0f / static_cast<float>(std::max(1u, m_Frame.Height)));
        consts.CamPosAndMode = glm::vec4(
            camPosTLAS,
            static_cast<float>(static_cast<uint8_t>(m_Frame.Mode)));
        consts.TLASOriginAndMaxDist = glm::vec4(tlOffset, std::max(1.0f, m_Frame.Settings->RayTracingMaxDistance));
        consts.ActiveFlags = glm::uvec4(
            tlasReady ? 1u : 0u,
            (m_Frame.RTShadowMaskTex && m_Frame.RTShadowMaskTex->IsValid()) ? 1u : 0u,
            (m_Frame.RTReflectionTex && m_Frame.RTReflectionTex->IsValid()) ? 1u : 0u,
            (m_Frame.DDGIValid && m_Frame.DDGIIrradianceTex && m_Frame.DDGIIrradianceTex->IsValid() &&
             m_Frame.DDGIDistanceTex && m_Frame.DDGIDistanceTex->IsValid()) ? 1u : 0u);

        nri::Descriptor* hdrSRV = (m_Frame.HDRSceneTex && m_Frame.HDRSceneTex->IsValid())
            ? m_Frame.HDRSceneTex->GetSRV() : fallbackBlack->GetSRV();
        nri::Descriptor* shadSRV = (m_Frame.RTShadowMaskTex && m_Frame.RTShadowMaskTex->IsValid())
            ? m_Frame.RTShadowMaskTex->GetSRV() : fallbackBlack->GetSRV();
        nri::Descriptor* reflSRV = (m_Frame.RTReflectionTex && m_Frame.RTReflectionTex->IsValid())
            ? m_Frame.RTReflectionTex->GetSRV() : fallbackBlack->GetSRV();
        nri::Descriptor* irradSRV = (m_Frame.DDGIIrradianceTex && m_Frame.DDGIIrradianceTex->IsValid())
            ? m_Frame.DDGIIrradianceTex->GetSRV() : fallbackBlack->GetSRV();
        nri::Descriptor* distSRV = (m_Frame.DDGIDistanceTex && m_Frame.DDGIDistanceTex->IsValid())
            ? m_Frame.DDGIDistanceTex->GetSRV() : fallbackBlack->GetSRV();

        const std::array<nri::Descriptor*, 6> texSRVs = {
            m_Frame.SceneDepthTex->GetSRV(),
            shadSRV,
            reflSRV,
            irradSRV,
            distSRV,
            hdrSRV
        };

        auto* pool = ring.GetActivePool();
        auto* srvSet = ring.GetActiveSet(0);
        auto* uavSet = ring.GetActiveSet(1);
        if (!pool || !pool->IsValid() || !srvSet || !uavSet) {
            return RenderPassResult::Failed("RTDebugView: missing active descriptor set");
        }

        if (!pool->UpdateTextureRange(srvSet, 0u, 0u, texSRVs) ||
            !pool->UpdateSampler(srvSet, 1u, 0u, m_LinearSampler.GetNative()) ||
            !pool->UpdateStorageTexture(uavSet, 0u, 0u, m_DebugOutTexture.GetUAV())) {
            return RenderPassResult::Failed("RTDebugView: base descriptor update failed");
        }

        if (useRQ) {
            static const DDGIContract::DDGIShaderConstants kZeroDDGIConstants{};
            const DDGIContract::DDGIShaderConstants* ddgiConsts =
                m_Frame.DDGIConstants ? m_Frame.DDGIConstants : &kZeroDDGIConstants;
            if (!m_DDGIConstantBuffer.UpdateData(ddgiConsts, sizeof(*ddgiConsts)) ||
                !pool->UpdateAccelerationStructure(srvSet, 2u, 0u, m_Frame.ASManager->GetTLAS().GetSRV()) ||
                !pool->UpdateStructuredBuffer(srvSet, 3u, 0u, m_Frame.ASManager->GetInstanceMetaBuffer().GetSRV())) {
                return RenderPassResult::Failed("RTDebugView: RayQuery descriptor update failed");
            }
        }

        if (!m_Recorder.BeginPass(GetName()) ||
            !m_Recorder.Uniform().UpdateData(&consts, sizeof(consts))) {
            return RenderPassResult::Failed("RTDebugView: BeginPass/Uniform update failed");
        }

        auto& cmd = m_Recorder.Commands();
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, useRQ ? m_RayQueryLayout : m_ScreenLayout);
        cmd.SetPipeline(useRQ ? m_RayQueryPipeline : m_ScreenPipeline);
        cmd.SetRootDescriptor(0u, m_Recorder.Uniform().GetCBV(), 0u, nri::BindPoint::COMPUTE);
        if (useRQ) {
            cmd.SetRootDescriptor(1u, m_DDGIConstantBuffer.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        }
        pool->Bind(cmd.GetNative());
        if (!m_Recorder.BindDescriptor(0u, srvSet, nri::BindPoint::COMPUTE) ||
            !m_Recorder.BindDescriptor(1u, uavSet, nri::BindPoint::COMPUTE)) {
            return RenderPassResult::Failed("RTDebugView: descriptor binding failed: " + context.Graph->GetError());
        }
        cmd.Dispatch((m_Frame.Width + 7u) / 8u, (m_Frame.Height + 7u) / 8u, 1u);
        if (m_Frame.DispatchCount) ++(*m_Frame.DispatchCount);
        return {};
    }

    void RTDebugViewPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
        m_Frame = {};
    }

    void RTDebugViewPass::StampCompletion(RHICompletionToken token) {
        m_ScreenDescriptorRing.StampAllActiveInUse(token);
        m_RayQueryDescriptorRing.StampAllActiveInUse(token);
    }

} // namespace Kite::Passes
