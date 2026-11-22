#include "FroxelFogPass.hpp"
#include "SceneFrameState.hpp"
#include <Axle/RenderContracts.hpp>
#include <Axle/ScenePassConstants.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <Axle/RHI/RHIViewTargets.hpp>
#include <cmath>
#include <utility>
#include <vector>

namespace Axle::Passes {
    using namespace RHI;

    bool FroxelFogPass::Init(const RHIDevice& device) {
        Shutdown();
        {
            ScopedRHIOperation operation("FogShadowSampler");
            if (!m_FogShadowSampler.Init(RHISamplerDesc::ShadowPCF())) {
                AXLE_CORE_WARN("FroxelFogPass: Failed to initialize Shadow PCF Sampler; froxel fog shadow injection disabled.");
            }
        }
        if (!CompileShaders(device) || !CreatePipelineLayouts() || !CreatePipelines()) {
            Shutdown();
            return false;
        }
        if (!m_FogSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge))) {
            AXLE_CORE_WARN("FroxelFogPass: Failed to initialize Linear Clamp Sampler.");
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    void FroxelFogPass::Shutdown() {
        m_Frame.reset();
        m_Recorder.Reset();
        m_InjectPipeline = nullptr;
        m_ReprojectPipeline = nullptr;
        m_IntegratePipeline = nullptr;
        m_ApplyPipelineSDR = nullptr;
        m_ApplyPipelineHDR = nullptr;
        m_InjectPipelineLayout.Shutdown();
        m_ReprojectPipelineLayout.Shutdown();
        m_IntegratePipelineLayout.Shutdown();
        m_ApplyPipelineLayout.Shutdown();
        m_InjectShader = {};
        m_ReprojectShader = {};
        m_IntegrateShader = {};
        m_ApplyVertexShader = {};
        m_ApplyPixelShader = {};
        m_FogInjectTextureSet = nullptr;
        m_FogInjectStorageSet = nullptr;
        m_FogReprojectTextureSet = nullptr;
        m_FogReprojectStorageSet = nullptr;
        m_FogIntegrateTextureSet = nullptr;
        m_FogIntegrateStorageSet = nullptr;
        m_FogApplyDescriptorSet = nullptr;
        m_FogDescriptorPool.Shutdown();
        m_FogShadowSampler.Shutdown();
        m_FogSampler.Shutdown();
        m_Initialized = false;
    }

    bool FroxelFogPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("VolumetricFog.hlsl", shaderPath, shaderSource, "FroxelFogPass")) return false;

        auto& compiler = RHIShaderCompiler::Get();
        if (!compiler.IsInitialized()) {
            compiler.Init();
        }
        const RHIShaderFormat format = (device.GetCapabilities().ActiveBackend == RHIType::Vulkan)
            ? RHIShaderFormat::SPIRV
            : RHIShaderFormat::DXIL;
        const bool fogShadowsDisabled = !m_FogShadowSampler.IsValid();
        auto compileEntry = [&](const char* entryPoint, RHIShaderStage stage, RHIShaderBytecode& outBytecode) -> bool {
            RHIShaderCompileDesc desc;
            desc.Source = shaderSource;
            desc.SourcePath = PathToUtf8(shaderPath);
            desc.EntryPoint = entryPoint;
            desc.Stage = stage;
            desc.HLSLVersion = "2021";
            desc.ShaderModel = "6_0";
            desc.Format = format;
            desc.Optimization = true;
            if (fogShadowsDisabled) {
                desc.Macros.push_back({"AXLE_FOG_SHADOWS_DISABLED", "1"});
            }
            const auto res = compiler.Compile(desc);
            if (!res.Success) {
                AXLE_CORE_ERROR("FroxelFogPass: Failed to compile VolumetricFog {0}: {1}", entryPoint, res.ErrorMessage);
                return false;
            }
            outBytecode = res.Bytecode;
            return true;
        };

        if (!compileEntry("CSInjectMedia", RHIShaderStage::Compute, m_InjectShader) ||
            !compileEntry("CSIntegrate", RHIShaderStage::Compute, m_IntegrateShader) ||
            !compileEntry("VSMain", RHIShaderStage::Vertex, m_ApplyVertexShader) ||
            !compileEntry("PSMain", RHIShaderStage::Fragment, m_ApplyPixelShader)) {
            return false;
        }
        compileEntry("CSReproject", RHIShaderStage::Compute, m_ReprojectShader);
        return true;
    }

    bool FroxelFogPass::CreatePipelineLayouts() {
        auto makeRange = [](uint32_t baseRegister, nri::DescriptorType type, nri::StageBits stages) {
            nri::DescriptorRangeDesc range{};
            range.baseRegisterIndex = baseRegister;
            range.descriptorNum = 1;
            range.descriptorType = type;
            range.shaderStages = stages;
            range.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
            return range;
        };

        nri::RootDescriptorDesc compRootDesc{};
        compRootDesc.registerIndex = 0;
        compRootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        compRootDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;

        auto makeRootCBV = [](uint32_t registerIndex) {
            nri::RootDescriptorDesc desc{};
            desc.registerIndex = registerIndex;
            desc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
            desc.shaderStages = nri::StageBits::COMPUTE_SHADER;
            return desc;
        };
        nri::RootDescriptorDesc injectRoots[] = {
            makeRootCBV(0),
            makeRootCBV(ConstantBufferContract::LightConstantsRegister),
            makeRootCBV(4),
            makeRootCBV(5),
        };
        nri::DescriptorRangeDesc injectTexRanges[] = {
            makeRange(4, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER),
            makeRange(5, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER),
            makeRange(1, nri::DescriptorType::SAMPLER, nri::StageBits::COMPUTE_SHADER),
        };
        nri::DescriptorRangeDesc injectStorageRange = makeRange(0, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::COMPUTE_SHADER);
        nri::DescriptorSetDesc injectDescSets[2]{};
        injectDescSets[0].registerSpace = 1;
        injectDescSets[0].ranges = injectTexRanges;
        injectDescSets[0].rangeNum = std::size(injectTexRanges);
        injectDescSets[1].registerSpace = 2;
        injectDescSets[1].ranges = &injectStorageRange;
        injectDescSets[1].rangeNum = 1;

        nri::PipelineLayoutDesc injectLayoutDesc{};
        const bool injectShadows = m_FogShadowSampler.IsValid();
        injectLayoutDesc.rootRegisterSpace = 0;
        injectLayoutDesc.rootDescriptors = injectRoots;
        injectLayoutDesc.rootDescriptorNum = injectShadows ? std::size(injectRoots) : 2;
        injectLayoutDesc.descriptorSets = injectShadows ? injectDescSets : &injectDescSets[1];
        injectLayoutDesc.descriptorSetNum = injectShadows ? std::size(injectDescSets) : 1;
        injectLayoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        if (!m_InjectPipelineLayout.Init(injectLayoutDesc)) return false;

        nri::DescriptorRangeDesc integrateTexRange = makeRange(2, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER);
        nri::DescriptorRangeDesc integrateStorageRange = makeRange(0, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::COMPUTE_SHADER);
        nri::DescriptorSetDesc integrateDescSets[2]{};
        integrateDescSets[0].registerSpace = 1;
        integrateDescSets[0].ranges = &integrateTexRange;
        integrateDescSets[0].rangeNum = 1;
        integrateDescSets[1].registerSpace = 2;
        integrateDescSets[1].ranges = &integrateStorageRange;
        integrateDescSets[1].rangeNum = 1;

        nri::PipelineLayoutDesc integrateLayoutDesc{};
        integrateLayoutDesc.rootRegisterSpace = 0;
        integrateLayoutDesc.rootDescriptors = &compRootDesc;
        integrateLayoutDesc.rootDescriptorNum = 1;
        integrateLayoutDesc.descriptorSets = integrateDescSets;
        integrateLayoutDesc.descriptorSetNum = 2;
        integrateLayoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        if (!m_IntegratePipelineLayout.Init(integrateLayoutDesc)) return false;

        nri::DescriptorRangeDesc reprojectTexRanges[] = {
            integrateTexRange,
            makeRange(3, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER),
            makeRange(0, nri::DescriptorType::SAMPLER, nri::StageBits::COMPUTE_SHADER),
        };
        nri::DescriptorSetDesc reprojectSets[] = {integrateDescSets[0], integrateDescSets[1]};
        reprojectSets[0].ranges = reprojectTexRanges;
        reprojectSets[0].rangeNum = std::size(reprojectTexRanges);
        auto reprojectLayout = integrateLayoutDesc;
        reprojectLayout.descriptorSets = reprojectSets;
        if (m_ReprojectShader.IsValid()) {
            ScopedRHIOperation operation("FogReprojectLayout");
            m_ReprojectPipelineLayout.Init(reprojectLayout);
        }

        nri::RootDescriptorDesc applyRootDesc{};
        applyRootDesc.registerIndex = 0;
        applyRootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        applyRootDesc.shaderStages = nri::StageBits::ALL;

        nri::DescriptorRangeDesc applyRanges[] = {
            makeRange(0, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER),
            makeRange(1, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER),
            makeRange(2, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER),
            makeRange(3, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER),
            makeRange(0, nri::DescriptorType::SAMPLER, nri::StageBits::FRAGMENT_SHADER),
        };
        nri::DescriptorSetDesc applyDescSet{};
        applyDescSet.registerSpace = 1;
        applyDescSet.ranges = applyRanges;
        applyDescSet.rangeNum = std::size(applyRanges);

        nri::PipelineLayoutDesc applyLayoutDesc{};
        applyLayoutDesc.rootRegisterSpace = 0;
        applyLayoutDesc.rootDescriptors = &applyRootDesc;
        applyLayoutDesc.rootDescriptorNum = 1;
        applyLayoutDesc.descriptorSets = &applyDescSet;
        applyLayoutDesc.descriptorSetNum = 1;
        applyLayoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        return m_ApplyPipelineLayout.Init(applyLayoutDesc);
    }

    nri::Pipeline* FroxelFogPass::GetOrCreateApplyPipeline(nri::Format colorFormat) {
        if (colorFormat == nri::Format::RGBA8_UNORM && m_ApplyPipelineSDR) return m_ApplyPipelineSDR;
        if (colorFormat == nri::Format::RGBA16_SFLOAT && m_ApplyPipelineHDR) return m_ApplyPipelineHDR;
        if (!m_ApplyPipelineLayout.IsValid() || !m_ApplyVertexShader.IsValid() || !m_ApplyPixelShader.IsValid()) {
            return nullptr;
        }
        auto gfxDesc = BuildFullscreenGraphicsPipelineDesc(
            &m_ApplyPipelineLayout, m_ApplyVertexShader, m_ApplyPixelShader, colorFormat);
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    bool FroxelFogPass::CreatePipelines() {
        auto& cache = RHIPipelineCache::Get();

        RHIComputePipelineDesc injectDesc;
        injectDesc.Layout = &m_InjectPipelineLayout;
        injectDesc.ComputeShader = m_InjectShader;
        m_InjectPipeline = cache.GetOrCreateComputePipeline(injectDesc);

        if (m_ReprojectPipelineLayout.IsValid()) {
            RHIComputePipelineDesc reprojectDesc;
            reprojectDesc.Layout = &m_ReprojectPipelineLayout;
            reprojectDesc.ComputeShader = m_ReprojectShader;
            m_ReprojectPipeline = cache.GetOrCreateComputePipeline(reprojectDesc);
        }

        RHIComputePipelineDesc integrateDesc;
        integrateDesc.Layout = &m_IntegratePipelineLayout;
        integrateDesc.ComputeShader = m_IntegrateShader;
        m_IntegratePipeline = cache.GetOrCreateComputePipeline(integrateDesc);

        m_ApplyPipelineSDR = GetOrCreateApplyPipeline(nri::Format::RGBA8_UNORM);
        m_ApplyPipelineHDR = GetOrCreateApplyPipeline(nri::Format::RGBA16_SFLOAT);

        return m_InjectPipeline != nullptr &&
               m_IntegratePipeline != nullptr &&
               m_ApplyPipelineSDR != nullptr &&
               m_ApplyPipelineHDR != nullptr;
    }

    bool FroxelFogPass::EnsureDescriptorSets() {
        if (!m_FogSampler.IsValid()) {
            return false;
        }
        const bool injectShadows = m_FogShadowSampler.IsValid();
        auto& resources = RHIDevice::Get().GetResources();
        const bool hasAllSets = (!injectShadows || m_FogInjectTextureSet) && m_FogInjectStorageSet &&
                                (!m_ReprojectPipeline || (m_FogReprojectTextureSet && m_FogReprojectStorageSet)) &&
                                m_FogIntegrateTextureSet && m_FogIntegrateStorageSet && m_FogApplyDescriptorSet;
        if (hasAllSets && m_FogDescriptorPool.IsValid()) {
            bool anyInUse = false;
            for (nri::DescriptorSet* set : { m_FogInjectTextureSet, m_FogInjectStorageSet,
                                             m_FogReprojectTextureSet, m_FogReprojectStorageSet,
                                             m_FogIntegrateTextureSet, m_FogIntegrateStorageSet, m_FogApplyDescriptorSet }) {
                if (!set) continue;
                auto lease = resources.AcquireNative(set);
                if (!lease.IsLive() || resources.IsInUse(lease)) {
                    anyInUse = true;
                    break;
                }
            }
            if (!anyInUse) {
                return true;
            }
        }

        RHIDescriptorPoolDesc fogPoolDesc;
        fogPoolDesc.DebugName = "FogDescriptorPool";
        fogPoolDesc.MaxDescriptorSets = 16;
        fogPoolDesc.MaxTextures = 64;
        fogPoolDesc.MaxSamplers = 16;
        fogPoolDesc.MaxStorageTextures = 16;
        fogPoolDesc.MaxConstantBuffers = 16;
        RHIDescriptorPool candidate;
        if (!candidate.Init(fogPoolDesc)) return false;

        auto* injectTexture = injectShadows ? candidate.AllocateDescriptorSet(m_InjectPipelineLayout, 0) : nullptr;
        auto* injectStorage = candidate.AllocateDescriptorSet(m_InjectPipelineLayout, injectShadows ? 1 : 0);
        auto* integrateInput = candidate.AllocateDescriptorSet(m_IntegratePipelineLayout, 0);
        auto* integrateOutput = candidate.AllocateDescriptorSet(m_IntegratePipelineLayout, 1);
        auto* apply = candidate.AllocateDescriptorSet(m_ApplyPipelineLayout, 0);
        if (!injectStorage || !integrateInput || !integrateOutput || !apply ||
            (injectShadows && (!injectTexture ||
                !candidate.UpdateSampler(injectTexture, 2, 0, m_FogShadowSampler.GetNative()))) ||
            !candidate.UpdateSampler(apply, 4, 0, m_FogSampler.GetNative())) {
            candidate.Shutdown();
            return false;
        }
        nri::DescriptorSet* reprojectInput = nullptr;
        nri::DescriptorSet* reprojectOutput = nullptr;
        if (m_ReprojectPipeline) {
            reprojectInput = candidate.AllocateDescriptorSet(m_ReprojectPipelineLayout, 0);
            reprojectOutput = candidate.AllocateDescriptorSet(m_ReprojectPipelineLayout, 1);
            if (!reprojectInput || !reprojectOutput ||
                !candidate.UpdateSampler(reprojectInput, 2, 0, m_FogSampler.GetNative())) {
                reprojectInput = nullptr;
                reprojectOutput = nullptr;
            }
        }

        m_FogDescriptorPool = std::move(candidate);
        m_FogInjectTextureSet = injectTexture;
        m_FogInjectStorageSet = injectStorage;
        m_FogReprojectTextureSet = reprojectInput;
        m_FogReprojectStorageSet = reprojectOutput;
        m_FogIntegrateTextureSet = integrateInput;
        m_FogIntegrateStorageSet = integrateOutput;
        m_FogApplyDescriptorSet = apply;
        return true;
    }

    RenderPassResult FroxelFogPass::Configure(const RenderPassContext& context) {
        if (!IsInitialized()) {
            return RenderPassResult::Failed("FroxelFogPass: GPU resources not initialized");
        }
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return {RenderPassStatus::Disabled, "FroxelFogPass: disabled"};
        }
        if (!context.Capabilities.Compute || !context.Capabilities.StorageTextures) {
            return RenderPassResult::Failed("FroxelFogPass: compute/storage capability unavailable");
        }
        return {};
    }

    void FroxelFogPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) return;
        FroxelFogResources res = m_Frame->Resources;
        if (m_Frame->FrameState) {
            const auto& s = m_Frame->FrameState->Shadows;
            res.CascadeAtlas = s.CascadeAtlas;
            res.LocalShadowAtlas = s.LocalShadowAtlas;
            res.UseCascadeAtlas = SupportsShadowInjection() && s.SampledCascadeAtlas != nullptr;
            res.UseLocalShadowAtlas = SupportsShadowInjection() && s.SampledLocalAtlas != nullptr;
        }
        Declare(graph, res);
    }

    RenderPassResult FroxelFogPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return RenderPassResult::Failed("FroxelFogPass: missing frame binding");
        }
        m_Recorder.Reset(&context);
        if (!EnsureDescriptorSets() || !GetOrCreateApplyPipeline(m_Frame->SceneTargetFormat)) {
            return RenderPassResult::Failed("FroxelFogPass: failed to prepare descriptor sets or pipeline");
        }
        if (!m_Recorder.PrepareUniform("FogInject", sizeof(RHIVolumetricFogConstants)) ||
            !m_Recorder.PrepareUniform("FogIntegrate", sizeof(RHIVolumetricFogConstants)) ||
            !m_Recorder.PrepareUniform("FogApply", sizeof(RHIVolumetricFogConstants))) {
            return RenderPassResult::Failed("FroxelFogPass: failed to prepare fog uniforms");
        }
        if (m_Frame->Resources.Reproject &&
            !m_Recorder.PrepareUniform("FogReproject", sizeof(RHIVolumetricFogConstants))) {
            return RenderPassResult::Failed("FroxelFogPass: failed to prepare reprojection uniform");
        }
        if (context.Graph) {
            if (!m_Frame->LightCBV || !context.Graph->DeclareRead("FogInject", m_Frame->LightCBV)) {
                return RenderPassResult::Failed("FroxelFogPass: missing light constants");
            }
            if (SupportsShadowInjection()) {
                if (!m_Frame->CascadeCBV || !m_Frame->LocalShadowCBV ||
                    !context.Graph->DeclareRead("FogInject", m_Frame->CascadeCBV) ||
                    !context.Graph->DeclareRead("FogInject", m_Frame->LocalShadowCBV)) {
                    return RenderPassResult::Failed("FroxelFogPass: missing shadow constants");
                }
            }
        }
        return {};
    }

    RenderPassResult FroxelFogPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Frame.has_value()) {
            return RenderPassResult::Failed("FroxelFogPass: missing frame inputs");
        }
        if (m_Frame->FrameState) {
            m_Frame->FrameState->ObserveMaterialGenerationOnce();
        }
        m_Recorder.SetContext(&context);
        uint32_t localDispatch = 0;
        uint32_t& dispatchRef = m_Frame->DispatchCount ? *m_Frame->DispatchCount : localDispatch;
        auto constants = m_Frame->Constants;
        const RHI::RHITexture* historyRead = m_Frame->HistoryRead;
        if (m_Frame->FrameState && m_Frame->FrameState->ViewCtx) {
            const bool reuseFog = historyRead && m_Frame->FrameState->ViewCtx->GetFroxelHistory().Valid;
            if (!reuseFog) {
                constants.TemporalParams.x = 0.0f;
                historyRead = nullptr;
            }
        }
        RHI::RHITexture* cascadeAtlas = m_Frame->CascadeAtlas;
        RHI::RHITexture* localAtlas = m_Frame->LocalShadowAtlas;
        if (m_Frame->FrameState) {
            cascadeAtlas = m_Frame->FrameState->Shadows.SampledCascadeAtlas;
            localAtlas = m_Frame->FrameState->Shadows.SampledLocalAtlas;
        }
        const FroxelFogRecordInputs inputs{
            constants, m_Frame->Targets,
            historyRead, m_Frame->HistoryWrite,
            m_Frame->SceneTarget, m_Frame->SceneDepthTarget, m_Frame->SceneTargetRTV,
            m_Frame->SceneTargetFormat, m_Frame->Width, m_Frame->Height, dispatchRef,
            m_Frame->OpaqueColor, m_Frame->OpaqueDepth,
            m_Frame->LightCBV, m_Frame->CascadeCBV, m_Frame->LocalShadowCBV,
            cascadeAtlas, localAtlas};
        return Record(*context.Commands, inputs, m_Recorder)
            ? RenderPassResult{}
            : RenderPassResult::Failed("FroxelFogPass: recording failed");
    }

    void FroxelFogPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
    }

    FroxelFogContract::FroxelShaderConstants FroxelFogPass::BuildConstants(
        const FroxelFogContract::FroxelMediaState& media,
        const PerspectiveCamera& camera,
        const glm::mat4& projectionZO,
        const RHI::RHIViewTargets* targets,
        const FroxelHistoryFrame& previous,
        bool hasHistoryRead,
        float historyWeight,
        uint32_t width,
        uint32_t height) {
        FroxelFogContract::FroxelShaderConstants constants{};
        const auto* scattering = targets ? targets->GetFroxelScattering() : nullptr;
        const uint32_t gridW = scattering ? scattering->GetWidth() : 0u;
        const uint32_t gridH = scattering ? scattering->GetHeight() : 0u;
        const uint32_t gridD = scattering ? scattering->GetDepth() : 0u;

        constants.InvView = glm::inverse(camera.GetViewMatrix());
        constants.InvProjection = glm::inverse(projectionZO);
        constants.ScreenSize = glm::vec4(static_cast<float>(width), static_cast<float>(height),
            width > 0u ? 1.0f / static_cast<float>(width) : 0.0f,
            height > 0u ? 1.0f / static_cast<float>(height) : 0.0f);
        constants.SunDirectionIntensity = glm::vec4(media.SunDirectionToLight, media.HasDirectionalSun ? 1.0f : 0.0f);
        constants.SunRadiance = glm::vec4(media.SunRadiance, 0.0f);
        constants.FogParams = glm::vec4(media.EffectiveBaseDensity, media.HeightFalloff, media.ScatteringAsymmetry, 0.0f);
        constants.FogAlbedo = glm::vec4(media.Albedo, 0.0f);
        constants.FroxelGridParams = glm::vec4(static_cast<float>(gridW), static_cast<float>(gridH),
            static_cast<float>(gridD), camera.IsOrthographic() ? 1.0f : 0.0f);
        constants.AmbientRadiance = glm::vec4(media.AmbientRadiance, 0.0f);
        const float logRatio = (media.NearDistance > 0.0f && media.MaxDistance > media.NearDistance)
            ? std::log(media.MaxDistance / media.NearDistance) : 0.0f;
        constants.FroxelDepthParams = glm::vec4(logRatio, media.NearDistance, media.MaxDistance, 0.0f);

        if (hasHistoryRead) {
            constants.PrevViewProjection = previous.ViewProjection;
            constants.PrevViewDepthRow = previous.ViewDepthRow;
            constants.TemporalParams.x = historyWeight;
        }
        return constants;
    }

    void FroxelFogPass::Declare(RenderGraph& graph, const FroxelFogResources& r) {
        using Layout = RHI::RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;
        graph.AddPass("FogCopy", {
            {r.SceneColor, Layout::CopySource},
            {r.Input, Layout::CopyDest, Access::Write},
            {r.SceneDepth, Layout::CopySource},
            {r.Depth, Layout::CopyDest, Access::Write}});
        std::vector<RenderGraph::Use> injectUsages;
        injectUsages.reserve(3);
        if (r.UseCascadeAtlas) {
            injectUsages.push_back({r.CascadeAtlas, Layout::ShaderResource});
        }
        if (r.UseLocalShadowAtlas) {
            injectUsages.push_back({r.LocalShadowAtlas, Layout::ShaderResource});
        }
        injectUsages.push_back({r.FroxelScattering, Layout::ShaderResourceStorage, Access::Write});
        graph.AddPass("FogInject", std::move(injectUsages));
        if (r.Reproject) {
            std::vector<RenderGraph::Use> reprojectUsages{
                {r.FroxelScattering, Layout::ShaderResource},
                {r.HistoryWrite, Layout::ShaderResourceStorage, Access::Write}};
            if (r.HasHistory) reprojectUsages.push_back({r.HistoryRead, Layout::ShaderResource});
            graph.AddPass("FogReproject", std::move(reprojectUsages));
        }
        const auto media = r.Reproject ? r.HistoryWrite : r.FroxelScattering;
        graph.AddPass("FogIntegrate", {
            {media, Layout::ShaderResource},
            {r.FroxelIntegrated, Layout::ShaderResourceStorage, Access::Write}});
        graph.AddPass("FogApply", {
            {r.Input, Layout::ShaderResource},
            {r.Depth, Layout::ShaderResource},
            {r.FroxelIntegrated, Layout::ShaderResource},
            {media, Layout::ShaderResource},
            {r.SceneColor, Layout::ColorAttachment, Access::Write, Load::Clear}});
    }

    bool FroxelFogPass::Record(RHICommandBuffer& commands, const FroxelFogRecordInputs& i,
                               PassRecorder& recorder) {
        auto* color = i.OpaqueColor;
        auto* depth = i.OpaqueDepth;
        auto* scattering = i.Targets ? i.Targets->GetFroxelScattering() : nullptr;
        auto* integrated = i.Targets ? i.Targets->GetFroxelIntegrated() : nullptr;
        if (!IsInitialized() || !color || !depth || !scattering || !integrated ||
            !color->IsValid() || !depth->IsValid() || !scattering->IsValid() || !integrated->IsValid() ||
            !scattering->GetUAV() || !scattering->GetSRV() || !integrated->GetUAV() || !integrated->GetSRV() ||
            !i.SceneTarget || !i.SceneDepthTarget || !i.SceneTargetRTV || i.Width == 0 || i.Height == 0) {
            return false;
        }

        const uint32_t gridW = scattering->GetWidth();
        const uint32_t gridH = scattering->GetHeight();
        const uint32_t gridD = scattering->GetDepth();
        if (gridW == 0 || gridH == 0 || gridD == 0 ||
            integrated->GetWidth() != gridW || integrated->GetHeight() != gridH || integrated->GetDepth() != gridD) {
            return false;
        }

        const auto& constants = i.Constants;

        if (!recorder.BeginPass("FogCopy")) return false;
        commands.CopyTexture(*color->GetNative(), nullptr, *i.SceneTarget, nullptr);
        commands.CopyTexture(*depth->GetNative(), nullptr, *i.SceneDepthTarget, nullptr);

        auto& pool = m_FogDescriptorPool;
        nri::Descriptor* lightCBV = i.LightCBV;
        if (!lightCBV || !m_FogInjectStorageSet) {
            return false;
        }

        if (!recorder.BeginPass("FogInject") || !recorder.Uniform().UpdateData(&constants, sizeof(constants)) ||
            !pool.UpdateStorageTexture(m_FogInjectStorageSet, 0, 0, scattering->GetUAV())) {
            return false;
        }
        commands.SetPipeline(m_InjectPipeline);
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_InjectPipelineLayout);
        commands.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(1, lightCBV, 0, nri::BindPoint::COMPUTE);
        pool.Bind(commands.GetNative());
        const bool injectShadows = m_FogShadowSampler.IsValid();
        if (injectShadows) {
            auto* cascadeCBV = i.CascadeCBV;
            auto* localShadowCBV = i.LocalShadowCBV;
            auto* cascadeAtlas = i.CascadeAtlas;
            auto* localAtlas = i.LocalShadowAtlas;
            if (!cascadeCBV || !localShadowCBV || !cascadeAtlas || !localAtlas ||
                !pool.UpdateTexture(m_FogInjectTextureSet, 0, 0, cascadeAtlas->GetSRV()) ||
                !pool.UpdateTexture(m_FogInjectTextureSet, 1, 0, localAtlas->GetSRV()) ||
                !recorder.BindDescriptor(0, m_FogInjectTextureSet, nri::BindPoint::COMPUTE)) {
                return false;
            }
            commands.SetRootDescriptor(2, cascadeCBV, 0, nri::BindPoint::COMPUTE);
            commands.SetRootDescriptor(3, localShadowCBV, 0, nri::BindPoint::COMPUTE);
        }
        if (!recorder.BindDescriptor(injectShadows ? 1 : 0, m_FogInjectStorageSet, nri::BindPoint::COMPUTE)) {
            return false;
        }
        commands.Dispatch((gridW + 3u) / 4u, (gridH + 3u) / 4u, (gridD + 3u) / 4u);
        ++i.DispatchCount;

        const auto* resolved = scattering;
        if (i.HistoryWrite) {
            // Seed frames bind the already-defined current volume in place of unread history.
            const auto* previous = i.HistoryRead ? i.HistoryRead : scattering;
            if (!HasReprojectionSupport() ||
                !recorder.BeginPass("FogReproject") || !recorder.Uniform().UpdateData(&constants, sizeof(constants)) ||
                !pool.UpdateTexture(m_FogReprojectTextureSet, 0, 0, scattering->GetSRV()) ||
                !pool.UpdateTexture(m_FogReprojectTextureSet, 1, 0, previous->GetSRV()) ||
                !pool.UpdateStorageTexture(m_FogReprojectStorageSet, 0, 0, i.HistoryWrite->GetUAV())) {
                return false;
            }
            commands.SetPipeline(m_ReprojectPipeline);
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_ReprojectPipelineLayout);
            commands.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
            pool.Bind(commands.GetNative());
            if (!recorder.BindDescriptor(0, m_FogReprojectTextureSet, nri::BindPoint::COMPUTE) ||
                !recorder.BindDescriptor(1, m_FogReprojectStorageSet, nri::BindPoint::COMPUTE)) {
                return false;
            }
            commands.Dispatch((gridW + 3u) / 4u, (gridH + 3u) / 4u, (gridD + 3u) / 4u);
            ++i.DispatchCount;
            resolved = i.HistoryWrite;
        }

        if (!recorder.BeginPass("FogIntegrate") || !recorder.Uniform().UpdateData(&constants, sizeof(constants)) ||
            !pool.UpdateTexture(m_FogIntegrateTextureSet, 0, 0, resolved->GetSRV()) ||
            !pool.UpdateStorageTexture(m_FogIntegrateStorageSet, 0, 0, integrated->GetUAV())) {
            return false;
        }
        commands.SetPipeline(m_IntegratePipeline);
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_IntegratePipelineLayout);
        commands.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::COMPUTE);
        pool.Bind(commands.GetNative());
        if (!recorder.BindDescriptor(0, m_FogIntegrateTextureSet, nri::BindPoint::COMPUTE) ||
            !recorder.BindDescriptor(1, m_FogIntegrateStorageSet, nri::BindPoint::COMPUTE)) {
            return false;
        }
        commands.Dispatch((gridW + 7u) / 8u, (gridH + 7u) / 8u, 1u);
        ++i.DispatchCount;

        if (!recorder.BeginPass("FogApply") || !recorder.Uniform().UpdateData(&constants, sizeof(constants)) ||
            !pool.UpdateTexture(m_FogApplyDescriptorSet, 0, 0, color->GetSRV()) ||
            !pool.UpdateTexture(m_FogApplyDescriptorSet, 1, 0, depth->GetSRV()) ||
            !pool.UpdateTexture(m_FogApplyDescriptorSet, 2, 0, integrated->GetSRV()) ||
            !pool.UpdateTexture(m_FogApplyDescriptorSet, 3, 0, resolved->GetSRV())) {
            return false;
        }
        nri::Pipeline* applyPipeline = GetOrCreateApplyPipeline(i.SceneTargetFormat);
        if (!applyPipeline) return false;

        nri::AttachmentDesc attachment{};
        attachment.descriptor = i.SceneTargetRTV;
        attachment.loadOp = nri::LoadOp::CLEAR;
        attachment.storeOp = nri::StoreOp::STORE;
        attachment.clearValue.color.f = { 0.0f, 0.0f, 0.0f, 1.0f };
        nri::RenderingDesc rendering{};
        rendering.colors = &attachment;
        rendering.colorNum = 1;
        recorder.BeginRendering(rendering);
        commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(i.Width), static_cast<float>(i.Height), 0.0f, 1.0f });
        commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(i.Width), static_cast<nri::Dim_t>(i.Height) });
        commands.SetPipeline(applyPipeline);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_ApplyPipelineLayout);
        commands.SetRootDescriptor(0, recorder.Uniform().GetCBV(), 0, nri::BindPoint::GRAPHICS);
        pool.Bind(commands.GetNative());
        if (!recorder.BindDescriptor(0, m_FogApplyDescriptorSet, nri::BindPoint::GRAPHICS)) {
            recorder.EndRendering();
            return false;
        }
        commands.Draw(3, 1, 0, 0);
        recorder.EndRendering();
        return commands.IsRecording();
    }
}
