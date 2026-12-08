#include "RTSVGFDenoiser.hpp"
#include <Kite/RHI/RHIMaterial.hpp>
#include <algorithm>
#include <array>

namespace Kite::Passes {
    using namespace RHI;

    namespace {
        bool InitViewTex(RHITexture& tex,
                         uint32_t width,
                         uint32_t height,
                         RHITextureFormat format,
                         const std::string& name) {
            auto desc = RHITextureDesc::StorageTexture2D(width, height, format, name);
            desc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage |
                         RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
            return tex.Init(desc);
        }

        uint32_t CountPipelineDwords(const nri::PipelineLayoutDesc& desc) {
            uint32_t dwords = desc.rootDescriptorNum * 2u;
            for (uint32_t i = 0u; i < desc.rootConstantNum; ++i) {
                dwords += (desc.rootConstants[i].size + 3u) / 4u;
            }
            dwords += desc.descriptorSetNum;
            return dwords;
        }
    } // namespace

    bool RTSVGFDenoiser::Init(const RHIDevice& device, std::string_view debugPrefix) {
        Shutdown();
        m_DebugPrefix = debugPrefix.empty() ? "RTSVGF" : std::string(debugPrefix);

        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("RTSVGFDenoise.hlsl", shaderPath, shaderSource, m_DebugPrefix)) {
            return false;
        }

        std::vector<SceneShaderBatchItem> items;
        items.push_back({ &shaderSource, shaderPath, "CSTemporal", RHIShaderStage::Compute, "6_0", {},
                          &m_TemporalShader, m_DebugPrefix + " Temporal CS" });
        items.push_back({ &shaderSource, shaderPath, "CSAtrous", RHIShaderStage::Compute, "6_0", {},
                          &m_AtrousShader, m_DebugPrefix + " Atrous CS" });
        if (!CompileSceneShaderBatch(device, items)) {
            Shutdown();
            return false;
        }

        if (!m_LinearSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge))) {
            Shutdown();
            return false;
        }

        nri::RootDescriptorDesc rootCB{};
        rootCB.registerIndex = 0u;
        rootCB.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootCB.shaderStages = nri::StageBits::COMPUTE_SHADER;

        std::array<nri::DescriptorRangeDesc, 2> s1Ranges{};
        s1Ranges[0] = { 0u, 8u, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::PARTIALLY_BOUND };
        s1Ranges[1] = { 0u, 1u, nri::DescriptorType::SAMPLER, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::NONE };

        nri::DescriptorRangeDesc s2Range{
            0u, 4u, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::COMPUTE_SHADER, nri::DescriptorRangeBits::PARTIALLY_BOUND
        };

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

        m_RootSignatureDwords = CountPipelineDwords(layoutDesc);
        if (m_RootSignatureDwords > 64u || !m_PipelineLayout.Init(layoutDesc)) {
            Shutdown();
            return false;
        }

        auto& cache = RHIPipelineCache::Get();
        RHIComputePipelineDesc tempPsoDesc{ &m_PipelineLayout, m_TemporalShader };
        RHIComputePipelineDesc atrousPsoDesc{ &m_PipelineLayout, m_AtrousShader };
        m_TemporalPipeline = cache.GetOrCreateComputePipeline(tempPsoDesc);
        m_AtrousPipeline = cache.GetOrCreateComputePipeline(atrousPsoDesc);
        if (!m_TemporalPipeline || !m_AtrousPipeline) {
            Shutdown();
            return false;
        }

        RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc.MaxDescriptorSets = 16u;
        ringDesc.PoolDesc.MaxTextures = 64u;
        ringDesc.PoolDesc.MaxSamplers = 16u;
        ringDesc.PoolDesc.MaxStorageTextures = 32u;
        ringDesc.MinSlots = 3u;
        ringDesc.MaxSlots = 8u;
        ringDesc.DebugName = m_DebugPrefix + "_DescRing";
        if (!m_DescriptorRing.Init(ringDesc, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& outSets) {
                outSets.resize(8u, nullptr);
                for (uint32_t pass = 0u; pass < 4u; ++pass) {
                    outSets[pass * 2u + 0u] = pool.AllocateDescriptorSet(m_PipelineLayout, 0u);
                    outSets[pass * 2u + 1u] = pool.AllocateDescriptorSet(m_PipelineLayout, 1u);
                    if (!outSets[pass * 2u + 0u] || !outSets[pass * 2u + 1u]) return false;
                    if (!pool.UpdateSampler(outSets[pass * 2u + 0u], 1u, 0u, m_LinearSampler.GetNative())) {
                        return false;
                    }
                }
                return true;
            })) {
            Shutdown();
            return false;
        }

        m_Initialized = true;
        return true;
    }

    void RTSVGFDenoiser::Shutdown() {
        m_Views.clear();
        m_DescriptorRing.Shutdown();
        m_TemporalPipeline = nullptr;
        m_AtrousPipeline = nullptr;
        m_PipelineLayout.Shutdown();
        m_LinearSampler.Shutdown();
        m_TemporalShader = {};
        m_AtrousShader = {};
        m_RootSignatureDwords = 0u;
        m_Initialized = false;
    }

    bool RTSVGFDenoiser::AllocateViewTextures(ViewState& state, uint32_t width, uint32_t height, uint64_t epoch) {
        const std::string prefix = m_DebugPrefix + "_V" + std::to_string(state.LastUsedFrame);
        bool ok =
            InitViewTex(state.RawSignal, width, height, RHITextureFormat::RGBA16_FLOAT, prefix + "_Raw") &&
            InitViewTex(state.SignalPing, width, height, RHITextureFormat::RGBA16_FLOAT, prefix + "_Ping") &&
            InitViewTex(state.SignalPong, width, height, RHITextureFormat::RGBA16_FLOAT, prefix + "_Pong") &&
            InitViewTex(state.MomentsPing, width, height, RHITextureFormat::RGBA16_FLOAT, prefix + "_MomPing") &&
            InitViewTex(state.MomentsPong, width, height, RHITextureFormat::RGBA16_FLOAT, prefix + "_MomPong");
        for (uint32_t i = 0u; i < 2u && ok; ++i) {
            const std::string sIdx = std::to_string(i);
            ok = InitViewTex(state.HistorySignal[i], width, height, RHITextureFormat::RGBA16_FLOAT, prefix + "_HistSig" + sIdx) &&
                 InitViewTex(state.HistoryMoments[i], width, height, RHITextureFormat::RGBA16_FLOAT, prefix + "_HistMom" + sIdx) &&
                 InitViewTex(state.HistoryDepth[i], width, height, RHITextureFormat::R32_FLOAT, prefix + "_HistDepth" + sIdx) &&
                 InitViewTex(state.HistoryNormal[i], width, height, RHITextureFormat::RGBA16_FLOAT, prefix + "_HistNorm" + sIdx);
        }
        if (!ok) return false;
        state.Width = width;
        state.Height = height;
        state.Epoch = epoch;
        state.WriteIndex = 0u;
        state.HasValidHistory = false;
        return true;
    }

    void RTSVGFDenoiser::EvictExcessViews() {
        while (m_Views.size() > kMaxCachedViews) {
            auto oldest = m_Views.begin();
            for (auto it = m_Views.begin(); it != m_Views.end(); ++it) {
                if (it->second.LastUsedFrame < oldest->second.LastUsedFrame) {
                    oldest = it;
                }
            }
            m_Views.erase(oldest);
        }
    }

    RTSVGFDenoiser::ViewState* RTSVGFDenoiser::EnsureViewState(uint64_t viewKey,
                                                               uint32_t width,
                                                               uint32_t height,
                                                               uint64_t frameIndex) {
        if (!IsInitialized() || width == 0u || height == 0u) return nullptr;
        const uint64_t curEpoch = RHIDevice::Get().GetEpoch();
        auto& state = m_Views[viewKey];
        state.LastUsedFrame = frameIndex;
        if (state.Width != width || state.Height != height || state.Epoch != curEpoch ||
            !state.SignalPing.IsValid() || state.SignalPing.GetHandle().Epoch != curEpoch) {
            if (!AllocateViewTextures(state, width, height, curEpoch)) {
                m_Views.erase(viewKey);
                return nullptr;
            }
            EvictExcessViews();
        }
        return &state;
    }

    RTSVGFDenoiser::FrameResources RTSVGFDenoiser::Declare(RenderGraph& graph,
                                                           ViewState& view,
                                                           const RTSVGFDeclareInputs& inputs) const {
        FrameResources res{};
        const uint32_t wIdx = view.WriteIndex & 1u;
        const uint32_t rIdx = 1u - wIdx;

        res.RawSignal = inputs.UseExternalRawSignal
            ? inputs.ExternalRawSignal
            : graph.Import((m_DebugPrefix + "_Raw").c_str(), view.RawSignal.GetNative(), false);
        auto pingRes = graph.Import((m_DebugPrefix + "_SigPing").c_str(), view.SignalPing.GetNative(), false);
        auto pongRes = graph.Import((m_DebugPrefix + "_SigPong").c_str(), view.SignalPong.GetNative(), false);
        auto momPingRes = graph.Import((m_DebugPrefix + "_MomPing").c_str(), view.MomentsPing.GetNative(), false);
        auto momPongRes = graph.Import((m_DebugPrefix + "_MomPong").c_str(), view.MomentsPong.GetNative(), false);

        auto histSigWrite = graph.Import((m_DebugPrefix + "_HistSigW").c_str(), view.HistorySignal[wIdx].GetNative(), false);
        auto histMomWrite = graph.Import((m_DebugPrefix + "_HistMomW").c_str(), view.HistoryMoments[wIdx].GetNative(), false);
        auto histDepthWrite = graph.Import((m_DebugPrefix + "_HistDepthW").c_str(), view.HistoryDepth[wIdx].GetNative(), false);
        auto histNormWrite = graph.Import((m_DebugPrefix + "_HistNormW").c_str(), view.HistoryNormal[wIdx].GetNative(), false);

        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;

        std::vector<RenderGraph::Use> tempUses;
        tempUses.push_back({ res.RawSignal, Layout::ShaderResource });
        tempUses.push_back({ inputs.SceneDepth, Layout::ShaderResource });
        if (inputs.SceneNormal != UINT32_MAX) {
            tempUses.push_back({ inputs.SceneNormal, Layout::ShaderResource });
        }
        if (inputs.HasVelocity && inputs.Velocity != UINT32_MAX) {
            tempUses.push_back({ inputs.Velocity, Layout::ShaderResource });
        }
        if (view.HasValidHistory) {
            tempUses.push_back({ graph.Import((m_DebugPrefix + "_HistSigR").c_str(), view.HistorySignal[rIdx].GetNative(), true), Layout::ShaderResource });
            tempUses.push_back({ graph.Import((m_DebugPrefix + "_HistMomR").c_str(), view.HistoryMoments[rIdx].GetNative(), true), Layout::ShaderResource });
            tempUses.push_back({ graph.Import((m_DebugPrefix + "_HistDepthR").c_str(), view.HistoryDepth[rIdx].GetNative(), true), Layout::ShaderResource });
            tempUses.push_back({ graph.Import((m_DebugPrefix + "_HistNormR").c_str(), view.HistoryNormal[rIdx].GetNative(), true), Layout::ShaderResource });
        }
        tempUses.push_back({ histSigWrite, Layout::ShaderResourceStorage, Access::Write });
        tempUses.push_back({ histMomWrite, Layout::ShaderResourceStorage, Access::Write });
        tempUses.push_back({ histDepthWrite, Layout::ShaderResourceStorage, Access::Write });
        tempUses.push_back({ histNormWrite, Layout::ShaderResourceStorage, Access::Write });
        graph.AddPass(inputs.Passes.Temporal.c_str(), std::move(tempUses));

        std::vector<RenderGraph::Use> a0Uses{
            { histSigWrite, Layout::ShaderResource },
            { histMomWrite, Layout::ShaderResource },
            { inputs.SceneDepth, Layout::ShaderResource },
            { pingRes, Layout::ShaderResourceStorage, Access::Write },
            { momPingRes, Layout::ShaderResourceStorage, Access::Write },
            { histDepthWrite, Layout::ShaderResourceStorage, Access::Write },
            { histNormWrite, Layout::ShaderResourceStorage, Access::Write }
        };
        if (inputs.SceneNormal != UINT32_MAX) a0Uses.push_back({ inputs.SceneNormal, Layout::ShaderResource });
        graph.AddPass(inputs.Passes.Atrous0.c_str(), std::move(a0Uses));

        std::vector<RenderGraph::Use> a1Uses{
            { pingRes, Layout::ShaderResource },
            { momPingRes, Layout::ShaderResource },
            { inputs.SceneDepth, Layout::ShaderResource },
            { pongRes, Layout::ShaderResourceStorage, Access::Write },
            { momPongRes, Layout::ShaderResourceStorage, Access::Write },
            { histDepthWrite, Layout::ShaderResourceStorage, Access::Write },
            { histNormWrite, Layout::ShaderResourceStorage, Access::Write }
        };
        if (inputs.SceneNormal != UINT32_MAX) a1Uses.push_back({ inputs.SceneNormal, Layout::ShaderResource });
        graph.AddPass(inputs.Passes.Atrous1.c_str(), std::move(a1Uses));

        std::vector<RenderGraph::Use> a2Uses{
            { pongRes, Layout::ShaderResource },
            { momPongRes, Layout::ShaderResource },
            { inputs.SceneDepth, Layout::ShaderResource },
            { pingRes, Layout::ShaderResourceStorage, Access::Write },
            { momPingRes, Layout::ShaderResourceStorage, Access::Write },
            { histDepthWrite, Layout::ShaderResourceStorage, Access::Write },
            { histNormWrite, Layout::ShaderResourceStorage, Access::Write }
        };
        if (inputs.SceneNormal != UINT32_MAX) a2Uses.push_back({ inputs.SceneNormal, Layout::ShaderResource });
        graph.AddPass(inputs.Passes.Atrous2.c_str(), std::move(a2Uses));

        res.ResolvedSignal = pingRes;
        res.ResolvedMoments = momPingRes;
        return res;
    }

    bool RTSVGFDenoiser::Prepare(PassRecorder& recorder, const RTSVGFPassNames& passes) const {
        if (!recorder.PrepareUniform(passes.Temporal, sizeof(RTSVGFConstants)) ||
            !recorder.PrepareUniform(passes.Atrous0, sizeof(RTSVGFConstants)) ||
            !recorder.PrepareUniform(passes.Atrous1, sizeof(RTSVGFConstants)) ||
            !recorder.PrepareUniform(passes.Atrous2, sizeof(RTSVGFConstants))) {
            return false;
        }
        auto* graph = recorder.GetContext() ? recorder.GetContext()->Graph : nullptr;
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        if (graph && blackTex && blackTex->IsValid() && blackTex->GetSRV()) {
            nri::Descriptor* blackSRV = blackTex->GetSRV();
            if (!graph->DeclareRead(passes.Temporal, blackSRV) ||
                !graph->DeclareRead(passes.Atrous0, blackSRV) ||
                !graph->DeclareRead(passes.Atrous1, blackSRV) ||
                !graph->DeclareRead(passes.Atrous2, blackSRV)) {
                return false;
            }
        }
        return true;
    }

    bool RTSVGFDenoiser::Record(const RTSVGFRecordInputs& inputs, ViewState& view, PassRecorder& recorder) {
        if (!IsInitialized() || !inputs.SceneDepth || !inputs.SceneDepth->IsValid() ||
            inputs.Width == 0u || inputs.Height == 0u) {
            return false;
        }
        if (!m_DescriptorRing.EnsureIdleSlot(false)) return false;

        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        const uint32_t wIdx = view.WriteIndex & 1u;
        const uint32_t rIdx = 1u - wIdx;
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        if (!blackTex || !blackTex->IsValid()) return false;

        const RHITexture* rawTex = (inputs.ExternalRawSignal && inputs.ExternalRawSignal->IsValid())
            ? inputs.ExternalRawSignal : &view.RawSignal;
        if (!rawTex->IsValid()) return false;

        nri::Descriptor* currDepthSRV = inputs.SceneDepth->GetSRV();
        nri::Descriptor* currNormalSRV = (inputs.SceneNormal && inputs.SceneNormal->IsValid())
            ? inputs.SceneNormal->GetSRV() : blackTex->GetSRV();
        nri::Descriptor* velSRV = (inputs.Velocity && inputs.Velocity->IsValid())
            ? inputs.Velocity->GetSRV() : blackTex->GetSRV();

        const bool useHist = view.HasValidHistory && !inputs.ResetHistory;
        nri::Descriptor* prevSigSRV = useHist ? view.HistorySignal[rIdx].GetSRV() : blackTex->GetSRV();
        nri::Descriptor* prevMomSRV = useHist ? view.HistoryMoments[rIdx].GetSRV() : blackTex->GetSRV();
        nri::Descriptor* prevDepthSRV = useHist ? view.HistoryDepth[rIdx].GetSRV() : currDepthSRV;
        nri::Descriptor* prevNormalSRV = useHist ? view.HistoryNormal[rIdx].GetSRV() : currNormalSRV;

        RTSVGFConstants baseConsts{};
        baseConsts.InvViewProj = inputs.InvViewProj;
        baseConsts.PrevViewProj = useHist ? view.PrevUnjitteredViewProj : inputs.CurrentUnjitteredViewProj;
        baseConsts.ScreenSize = glm::vec4(
            static_cast<float>(inputs.Width), static_cast<float>(inputs.Height),
            1.0f / static_cast<float>(inputs.Width), 1.0f / static_cast<float>(inputs.Height));
        baseConsts.Params = glm::vec4(
            static_cast<float>(static_cast<uint8_t>(inputs.Mode)),
            1.0f,
            std::max(1.0f, inputs.MaxHistoryFrames),
            std::clamp(inputs.TemporalAlphaMin, 0.02f, 1.0f));
        baseConsts.EdgeParams = glm::vec4(
            std::max(0.005f, inputs.DepthSigma),
            std::clamp(inputs.NormalPower, 4.0f, 128.0f),
            (inputs.Velocity && inputs.Velocity->IsValid()) ? 1.0f : 0.0f,
            useHist ? 1.0f : 0.0f);
        baseConsts.ProjLinearize = glm::vec4(
            inputs.ProjectionZO[2][2],
            inputs.ProjectionZO[3][2],
            inputs.ProjectionZO[2][3],
            std::max(0.25f, inputs.PhiLuminance));
        baseConsts.ClampParams = glm::vec4(std::max(1.0f, inputs.ClampSigma), 0.08f, 0.75f, 0.0f);

        const uint32_t gx = (inputs.Width + 7u) / 8u;
        const uint32_t gy = (inputs.Height + 7u) / 8u;

        // 1. Temporal accumulation + depth/normal history snapshot
        {
            auto* srvSet = m_DescriptorRing.GetActiveSet(0u);
            auto* uavSet = m_DescriptorRing.GetActiveSet(1u);
            if (!srvSet || !uavSet) return false;
            const std::array<nri::Descriptor*, 8> srvs{
                rawTex->GetSRV(), prevSigSRV, prevMomSRV, prevDepthSRV,
                currDepthSRV, currNormalSRV, prevNormalSRV, velSRV
            };
            if (!pool->UpdateTextureRange(srvSet, 0u, 0u, srvs) ||
                !pool->UpdateStorageTexture(uavSet, 0u, 0u, view.HistorySignal[wIdx].GetUAV()) ||
                !pool->UpdateStorageTexture(uavSet, 0u, 1u, view.HistoryMoments[wIdx].GetUAV()) ||
                !pool->UpdateStorageTexture(uavSet, 0u, 2u, view.HistoryDepth[wIdx].GetUAV()) ||
                !pool->UpdateStorageTexture(uavSet, 0u, 3u, view.HistoryNormal[wIdx].GetUAV())) {
                return false;
            }
            if (!recorder.BeginPass(inputs.Passes.Temporal) ||
                !recorder.Uniform().UpdateData(&baseConsts, sizeof(baseConsts))) {
                return false;
            }
            auto& cmd = recorder.Commands();
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_PipelineLayout);
            cmd.SetPipeline(m_TemporalPipeline);
            cmd.SetRootDescriptor(0u, recorder.Uniform().GetCBV(), 0u, nri::BindPoint::COMPUTE);
            pool->Bind(cmd.GetNative());
            if (!recorder.BindDescriptor(0u, srvSet, nri::BindPoint::COMPUTE) ||
                !recorder.BindDescriptor(1u, uavSet, nri::BindPoint::COMPUTE)) {
                return false;
            }
            cmd.Dispatch(gx, gy, 1u);
            if (inputs.DispatchCount) ++(*inputs.DispatchCount);
        }

        // 2. Three A-Trous spatial wavelet iterations (step widths 1, 2, 4)
        const std::array<std::string_view, 3> passNames{
            inputs.Passes.Atrous0, inputs.Passes.Atrous1, inputs.Passes.Atrous2
        };
        const std::array<float, 3> stepWidths{ 1.0f, 2.0f, 4.0f };
        RHITexture* srcSig[3] = { &view.HistorySignal[wIdx], &view.SignalPing, &view.SignalPong };
        RHITexture* srcMom[3] = { &view.HistoryMoments[wIdx], &view.MomentsPing, &view.MomentsPong };
        RHITexture* dstSig[3] = { &view.SignalPing, &view.SignalPong, &view.SignalPing };
        RHITexture* dstMom[3] = { &view.MomentsPing, &view.MomentsPong, &view.MomentsPing };

        for (uint32_t it = 0u; it < 3u; ++it) {
            auto* srvSet = m_DescriptorRing.GetActiveSet((it + 1u) * 2u + 0u);
            auto* uavSet = m_DescriptorRing.GetActiveSet((it + 1u) * 2u + 1u);
            if (!srvSet || !uavSet) return false;
            const std::array<nri::Descriptor*, 8> srvs{
                srcSig[it]->GetSRV(), srcSig[it]->GetSRV(), srcMom[it]->GetSRV(), currDepthSRV,
                currDepthSRV, currNormalSRV, currNormalSRV, blackTex->GetSRV()
            };
            if (!pool->UpdateTextureRange(srvSet, 0u, 0u, srvs) ||
                !pool->UpdateStorageTexture(uavSet, 0u, 0u, dstSig[it]->GetUAV()) ||
                !pool->UpdateStorageTexture(uavSet, 0u, 1u, dstMom[it]->GetUAV()) ||
                !pool->UpdateStorageTexture(uavSet, 0u, 2u, view.HistoryDepth[wIdx].GetUAV()) ||
                !pool->UpdateStorageTexture(uavSet, 0u, 3u, view.HistoryNormal[wIdx].GetUAV())) {
                return false;
            }
            RTSVGFConstants atrousConsts = baseConsts;
            atrousConsts.Params.y = stepWidths[it];
            if (!recorder.BeginPass(passNames[it]) ||
                !recorder.Uniform().UpdateData(&atrousConsts, sizeof(atrousConsts))) {
                return false;
            }
            auto& cmd = recorder.Commands();
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_PipelineLayout);
            cmd.SetPipeline(m_AtrousPipeline);
            cmd.SetRootDescriptor(0u, recorder.Uniform().GetCBV(), 0u, nri::BindPoint::COMPUTE);
            pool->Bind(cmd.GetNative());
            if (!recorder.BindDescriptor(0u, srvSet, nri::BindPoint::COMPUTE) ||
                !recorder.BindDescriptor(1u, uavSet, nri::BindPoint::COMPUTE)) {
                return false;
            }
            cmd.Dispatch(gx, gy, 1u);
            if (inputs.DispatchCount) ++(*inputs.DispatchCount);
        }

        view.PrevUnjitteredViewProj = inputs.CurrentUnjitteredViewProj;
        view.WriteIndex = 1u - wIdx;
        view.HasValidHistory = true;
        return recorder.Commands().IsRecording();
    }

    void RTSVGFDenoiser::StampCompletion(RHICompletionToken token) {
        m_DescriptorRing.StampAllActiveInUse(token);
    }

    RHITexture* RTSVGFDenoiser::GetRawSignalTexture(uint64_t viewKey) const {
        if (auto it = m_Views.find(viewKey); it != m_Views.end() && it->second.RawSignal.IsValid()) {
            return const_cast<RHITexture*>(&it->second.RawSignal);
        }
        return nullptr;
    }

    RHITexture* RTSVGFDenoiser::GetResolvedSignalTexture(uint64_t viewKey) const {
        if (auto it = m_Views.find(viewKey); it != m_Views.end() && it->second.SignalPing.IsValid()) {
            return const_cast<RHITexture*>(&it->second.SignalPing);
        }
        return nullptr;
    }

    RHITexture* RTSVGFDenoiser::GetResolvedMomentsTexture(uint64_t viewKey) const {
        if (auto it = m_Views.find(viewKey); it != m_Views.end() && it->second.MomentsPing.IsValid()) {
            return const_cast<RHITexture*>(&it->second.MomentsPing);
        }
        return nullptr;
    }

} // namespace Kite::Passes
