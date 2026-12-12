#include "ForwardOpaquePassInternal.hpp"
#include <Kite/RenderFrameBlackboard.hpp>

namespace Kite::Passes {
    using namespace Kite::RHI;
    using namespace Kite::Passes::Detail;


    nri::Pipeline* ForwardOpaquePass::GetOrCreatePipeline(
        nri::Format colorFormat,
        nri::Format depthFormat,
        uint8_t sampleCount,
        SurfaceType surfaceType,
        CullMode cullMode,
        bool depthWrite,
        bool reflectionTerms,
        bool reverseWinding,
        bool sssTerms,
        bool skinned,
        bool depthEqual,
        bool enablePDO) {
        return CreateGraphicsPipelineInternal(
            colorFormat, depthFormat, sampleCount, surfaceType, cullMode,
            depthWrite, reflectionTerms, reverseWinding, sssTerms, skinned, false, depthEqual, enablePDO);
    }

    nri::Pipeline* ForwardOpaquePass::GetOrCreateStage1Pipeline(
        nri::Format depthFormat,
        uint8_t sampleCount,
        CullMode cullMode,
        bool reverseWinding,
        bool skinned,
        bool indirectArena) {
        if (indirectArena) {
            if (!m_IndirectPipelineLayout.IsValid() || !m_VertexShaderIndirect.IsValid() ||
                !m_ReceiverPrepPixelShaderIndirect.IsValid()) {
                return nullptr;
            }
        } else if (!m_PipelineLayout.IsValid() || !m_ReceiverPrepPixelShader.IsValid() ||
                   (!skinned && !m_VertexShader.IsValid()) ||
                   (skinned && !m_VertexShaderSkinned.IsValid())) {
            return nullptr;
        }
        const uint64_t epoch = m_Device ? m_Device->GetEpoch() : 0ull;
        if (epoch != m_LocalPipelineCacheEpoch) {
            m_LocalPipelineCache.clear();
            m_LocalPipelineCacheEpoch = epoch;
        }
        const uint64_t cacheKey =
            (1ull) |
            ((static_cast<uint64_t>(depthFormat) & 0xFFFull) << 14u) |
            ((static_cast<uint64_t>(sampleCount) & 0x1Full) << 26u) |
            ((static_cast<uint64_t>(cullMode) & 0x7ull) << 35u) |
            (reverseWinding ? (1ull << 40u) : 0ull) |
            (skinned ? (1ull << 42u) : 0ull) |
            (indirectArena ? (1ull << 43u) : 0ull);
        if (const auto it = m_LocalPipelineCache.find(cacheKey); it != m_LocalPipelineCache.end()) {
            if (auto* cached = it->second.Get()) {
                return cached;
            }
        }
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = indirectArena ? &m_IndirectPipelineLayout : &m_PipelineLayout;
        gfxDesc.Shaders = {
            indirectArena ? m_VertexShaderIndirect : (skinned ? m_VertexShaderSkinned : m_VertexShader),
            indirectArena ? m_ReceiverPrepPixelShaderIndirect : m_ReceiverPrepPixelShader
        };
        ConfigureForwardRasterAndVertexInput(
            gfxDesc, cullMode, reverseWinding, depthFormat, sampleCount, skinned, indirectArena);
        gfxDesc.DepthStencil.DepthWriteEnable = true;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER;
        gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque(), RHIBlendAttachmentDesc::Opaque() };
        gfxDesc.ColorAttachmentFormats = { nri::Format::RGBA16_SFLOAT, nri::Format::R32_UINT };
        nri::Pipeline* created = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
        if (created) {
            m_LocalPipelineCache[cacheKey] = created;
        }
        return created;
    }

    nri::Pipeline* ForwardOpaquePass::GetOrCreateDepthOnlyPipeline(
        nri::Format depthFormat,
        uint8_t sampleCount,
        CullMode cullMode,
        bool reverseWinding,
        bool skinned,
        bool indirectArena) {
        if (indirectArena) {
            if (!m_IndirectPipelineLayout.IsValid() || !m_VertexShaderIndirect.IsValid() ||
                !m_DepthOnlyPixelShaderIndirect.IsValid()) {
                return nullptr;
            }
        } else if (!m_PipelineLayout.IsValid() || !m_DepthOnlyPixelShader.IsValid() ||
                   (!skinned && !m_VertexShader.IsValid()) ||
                   (skinned && !m_VertexShaderSkinned.IsValid())) {
            return nullptr;
        }
        const uint64_t epoch = m_Device ? m_Device->GetEpoch() : 0ull;
        if (epoch != m_LocalPipelineCacheEpoch) {
            m_LocalPipelineCache.clear();
            m_LocalPipelineCacheEpoch = epoch;
        }
        const uint64_t cacheKey =
            (2ull) |
            ((static_cast<uint64_t>(depthFormat) & 0xFFFull) << 14u) |
            ((static_cast<uint64_t>(sampleCount) & 0x1Full) << 26u) |
            ((static_cast<uint64_t>(cullMode) & 0x7ull) << 35u) |
            (reverseWinding ? (1ull << 40u) : 0ull) |
            (skinned ? (1ull << 42u) : 0ull) |
            (indirectArena ? (1ull << 43u) : 0ull);
        if (const auto it = m_LocalPipelineCache.find(cacheKey); it != m_LocalPipelineCache.end()) {
            if (auto* cached = it->second.Get()) {
                return cached;
            }
        }
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = indirectArena ? &m_IndirectPipelineLayout : &m_PipelineLayout;
        gfxDesc.Shaders = {
            indirectArena ? m_VertexShaderIndirect : (skinned ? m_VertexShaderSkinned : m_VertexShader),
            indirectArena ? m_DepthOnlyPixelShaderIndirect : m_DepthOnlyPixelShader
        };
        ConfigureForwardRasterAndVertexInput(
            gfxDesc, cullMode, reverseWinding, depthFormat, sampleCount, skinned, indirectArena);
        gfxDesc.DepthStencil.DepthWriteEnable = true;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER;
        nri::Pipeline* created = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
        if (created) {
            m_LocalPipelineCache[cacheKey] = created;
        }
        return created;
    }

    nri::Pipeline* ForwardOpaquePass::CreateGraphicsPipelineInternal(
        nri::Format colorFormat,
        nri::Format depthFormat,
        uint8_t sampleCount,
        SurfaceType surfaceType,
        CullMode cullMode,
        bool depthWrite,
        bool reflectionTerms,
        bool reverseWinding,
        bool sssTerms,
        bool skinned,
        bool indirectArena,
        bool depthEqual,
        bool enablePDO) {
        if (indirectArena) {
            if (!m_IndirectPipelineLayout.IsValid() || !m_VertexShaderIndirect.IsValid()) {
                return nullptr;
            }
        } else if (!m_PipelineLayout.IsValid() ||
                   (!skinned && !m_VertexShader.IsValid()) ||
                   (skinned && !m_VertexShaderSkinned.IsValid())) {
            return nullptr;
        }
        const uint64_t epoch = m_Device ? m_Device->GetEpoch() : 0ull;
        if (epoch != m_LocalPipelineCacheEpoch) {
            m_LocalPipelineCache.clear();
            m_LocalPipelineCacheEpoch = epoch;
        }
        const uint64_t cacheKey =
            (0ull) |
            ((static_cast<uint64_t>(colorFormat) & 0xFFFull) << 2u) |
            ((static_cast<uint64_t>(depthFormat) & 0xFFFull) << 14u) |
            ((static_cast<uint64_t>(sampleCount) & 0x1Full) << 26u) |
            ((static_cast<uint64_t>(surfaceType) & 0xFull) << 31u) |
            ((static_cast<uint64_t>(cullMode) & 0x7ull) << 35u) |
            (depthWrite ? (1ull << 38u) : 0ull) |
            (reflectionTerms ? (1ull << 39u) : 0ull) |
            (reverseWinding ? (1ull << 40u) : 0ull) |
            (sssTerms ? (1ull << 41u) : 0ull) |
            (skinned ? (1ull << 42u) : 0ull) |
            (indirectArena ? (1ull << 43u) : 0ull) |
            (depthEqual ? (1ull << 44u) : 0ull) |
            ((enablePDO && !indirectArena) ? (1ull << 45u) : 0ull);
        if (const auto it = m_LocalPipelineCache.find(cacheKey); it != m_LocalPipelineCache.end()) {
            if (auto* cached = it->second.Get()) {
                return cached;
            }
        }
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = indirectArena ? &m_IndirectPipelineLayout : &m_PipelineLayout;
        const auto& pixelShader = indirectArena
            ? ((sssTerms && reflectionTerms) ? m_ReflectionSSSPixelShaderIndirect :
               sssTerms ? m_SSSPixelShaderIndirect :
               reflectionTerms ? m_ReflectionPixelShaderIndirect : m_PixelShaderIndirect)
            : (enablePDO
                ? ((sssTerms && reflectionTerms) ? m_ReflectionSSSPixelShaderPDO :
                   sssTerms ? m_SSSPixelShaderPDO :
                   reflectionTerms ? m_ReflectionPixelShaderPDO : m_PixelShaderPDO)
                : ((sssTerms && reflectionTerms) ? m_ReflectionSSSPixelShader :
                   sssTerms ? m_SSSPixelShader :
                   reflectionTerms ? m_ReflectionPixelShader : m_PixelShader));
        const auto& vertexShader = indirectArena
            ? m_VertexShaderIndirect
            : (skinned ? m_VertexShaderSkinned : m_VertexShader);
        if (!vertexShader.IsValid() || !pixelShader.IsValid()) {
            return nullptr;
        }
        gfxDesc.Shaders = { vertexShader, pixelShader };
        ConfigureForwardRasterAndVertexInput(
            gfxDesc, cullMode, reverseWinding, depthFormat, sampleCount, skinned, indirectArena);
        gfxDesc.DepthStencil.DepthWriteEnable = depthWrite;
        gfxDesc.DepthStencil.DepthCompareOp = (!depthWrite && depthEqual)
            ? nri::CompareOp::EQUAL
            : (!depthWrite && surfaceType < SurfaceType::Transparent ? nri::CompareOp::GREATER_EQUAL : nri::CompareOp::GREATER);
        if (surfaceType == SurfaceType::Transparent) {
            gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::AlphaBlend() };
        } else if (surfaceType == SurfaceType::Additive) {
            gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Additive() };
        } else {
            gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        }
        gfxDesc.ColorAttachmentFormats = { colorFormat };
        if (reflectionTerms) {
            for (int i = 0; i < 2; ++i) {
                gfxDesc.ColorAttachments.push_back(RHIBlendAttachmentDesc::Opaque());
                gfxDesc.ColorAttachmentFormats.push_back(nri::Format::RGBA16_SFLOAT);
            }
        }
        if (sssTerms) {
            for (int i = 0; i < 3; ++i) {
                gfxDesc.ColorAttachments.push_back(RHIBlendAttachmentDesc::Opaque());
                gfxDesc.ColorAttachmentFormats.push_back(nri::Format::RGBA16_SFLOAT);
            }
        }
        nri::Pipeline* created = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
        if (created) {
            m_LocalPipelineCache[cacheKey] = created;
        }
        return created;
    }

    nri::Pipeline* ForwardOpaquePass::GetOrCreateDDGICapturePipeline(bool skinned) {
        auto& cached = skinned ? m_DDGICapturePipelineSkinned : m_DDGICapturePipeline;
        if (cached) return cached;
        const auto& vs = skinned ? m_VertexShaderSkinned : m_VertexShader;
        if (!vs.IsValid() || !m_DDGICapturePixelShader.IsValid()) return nullptr;
        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = &m_PipelineLayout;
        gfxDesc.Shaders = { vs, m_DDGICapturePixelShader };
        gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
        gfxDesc.Rasterizer.FrontCounterClockwise = DepthClipContract::FrontCounterClockwise;
        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = true;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER;
        gfxDesc.DepthStencil.DepthStencilFormat = nri::Format::D32_SFLOAT;
        gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        gfxDesc.ColorAttachmentFormats = { nri::Format::RGBA16_SFLOAT };
        gfxDesc.SampleCount = 1;
        gfxDesc.VertexInput = skinned
            ? VertexLayoutContract::GetCanonicalSkinnedVertexInputDesc()
            : VertexLayoutContract::GetCanonicalVertexInputDesc();
        cached = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
        return cached;
    }

    bool ForwardOpaquePass::CreateGraphicsPipeline() {
        m_Pipeline = GetOrCreatePipeline(nri::Format::RGBA8_UNORM, nri::Format::D32_SFLOAT);
        m_PipelineHDR = GetOrCreatePipeline(nri::Format::RGBA16_SFLOAT, nri::Format::D32_SFLOAT);
        m_DDGICapturePipeline = GetOrCreateDDGICapturePipeline();
        return m_Pipeline != nullptr && m_PipelineHDR != nullptr && m_DDGICapturePipeline != nullptr;
    }

    RenderPassResult ForwardOpaquePass::LightingAndShadowsStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->IsInitialized() || !m_Owner->m_ShadowPass || !m_Owner->m_Environment ||
            !m_Owner->m_DrawListBuilder || !m_Owner->m_SkyboxPass) {
            return RenderPassResult::Failed("LightingAndShadows: uninitialized pass dependencies");
        }
        if (!m_Binding.has_value() || !m_Binding->FrameState || !m_Binding->MaterialTextures ||
            !m_Binding->LightingSvc || !m_Binding->ReflectionSvc || !m_Binding->Reflection) {
            return RenderPassResult::Failed("LightingAndShadows: missing frame binding");
        }
        if (!context.World || !context.Camera || !context.Settings || !context.View ||
            !context.Graph || !context.Commands || !context.Commands->IsRecording()) {
            return RenderPassResult::Failed("LightingAndShadows: incomplete active frame context");
        }
        if (!context.Capabilities.NativeRHI) {
            return RenderPassResult::Failed("LightingAndShadows: native RHI unavailable");
        }
        if (auto cfg = m_Owner->m_ShadowPass->Configure(context); !cfg) {
            return cfg;
        }
        auto& fs = *m_Binding->FrameState;
        fs.ReflectionPub = m_Owner->m_Environment->PrepareReflectionProbe(
            *m_Binding->Reflection, *context.World, m_Binding->CaptureSource, *context.Settings);
        ShadowSkinningInputs shadowSkinning{};
        const ShadowSkinningInputs* shadowSkinningPtr = nullptr;
        if (fs.Skinning.HasActiveSkins && fs.Skinning.PaletteSRV && fs.Skinning.DrawConstantsCBV) {
            shadowSkinning.PaletteSRV = fs.Skinning.PaletteSRV;
            shadowSkinning.MorphDeltaArenaSRV = fs.Skinning.MorphDeltaArenaSRV;
            shadowSkinning.MorphActiveWeightsSRV = fs.Skinning.MorphActiveWeightsSRV;
            shadowSkinning.DrawConstantsCBV = fs.Skinning.DrawConstantsCBV;
            shadowSkinning.SkinAllocations = fs.Skinning.SkinAllocations;
            shadowSkinningPtr = &shadowSkinning;
        }
        ShadowGPUIndirectInputs shadowGPUIndirect{};
        const ShadowGPUIndirectInputs* shadowGPUIndirectPtr = nullptr;
        if (fs.GeometryArena && fs.GeometryArena->IsValid() && fs.InstanceSlice.Valid && fs.InstanceSlice.InstanceCount > 0u) {
            shadowGPUIndirect.Arena = fs.GeometryArena;
            shadowGPUIndirect.InstanceSlice = &fs.InstanceSlice;
            shadowGPUIndirect.EnableGPUIndirect = true;
            shadowGPUIndirectPtr = &shadowGPUIndirect;
        }
        std::string shadowDiag;
        if (!m_Owner->m_ShadowPass->PrepareShadowMaps(
                *context.World, *context.Camera, *context.Settings, *m_Binding->MaterialTextures, &shadowDiag,
                shadowSkinningPtr, shadowGPUIndirectPtr)) {
            return RenderPassResult::Failed(shadowDiag);
        }
        return {};
    }

    void ForwardOpaquePass::LightingAndShadowsStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner || !m_Owner->m_ShadowPass || !m_Binding.has_value() || !m_Binding->FrameState) return;
        m_Binding->FrameState->Shadows = m_Owner->m_ShadowPass->DeclareShadowAtlases(graph);
    }

    RenderPassResult ForwardOpaquePass::LightingAndShadowsStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !m_Binding.has_value() || !m_Binding->FrameState) {
            return RenderPassResult::Failed("LightingAndShadows: missing prepare state");
        }
        m_Recorder.Reset(&context);
        auto& b = *m_Binding;
        auto& fs = *b.FrameState;
        auto& env = *m_Owner->m_Environment;
        auto& shadowPass = *m_Owner->m_ShadowPass;
        auto& builder = *m_Owner->m_DrawListBuilder;
        auto& skybox = *m_Owner->m_SkyboxPass;
        auto* device = m_Owner->m_Device;
        const auto& world = *context.World;
        const auto& camera = *context.Camera;
        const auto& settings = *context.Settings;
        auto& viewCtx = *context.View;

        const ShadowPublication shadowPublication{
            shadowPass.GetCascadedShadows().IsActive(),
            shadowPass.GetLocalShadows().IsActive(),
            fs.Shadows.SampledCascadeAtlas ? fs.Shadows.SampledCascadeAtlas->GetHandle() : RHIResourceHandle{},
            fs.Shadows.SampledLocalAtlas ? fs.Shadows.SampledLocalAtlas->GetHandle() : RHIResourceHandle{}};
        const LightProfileResolver lightProfileResolver{
            [](void* u, const std::string& p) { return static_cast<LightTextureCache*>(u)->ResolveIESFile(p); },
            [](void* u, const std::string& p) { return static_cast<LightTextureCache*>(u)->ResolveCookieFile(p); },
            b.LightTextures
        };
        fs.Lighting = b.LightingSvc->BuildFrame(
            world, settings, shadowPublication, b.LightTextures ? &lightProfileResolver : nullptr);
        if (b.OutLightingFrame) *b.OutLightingFrame = fs.Lighting;
        if (fs.Lighting.Status == LightingFrameStatus::Fallback && !fs.Lighting.Diagnostic.empty()) {
            viewCtx.Diagnostics().AddFallback(fs.Lighting.Diagnostic);
        }

        if (!m_Owner->m_InFrame && !m_Owner->EnsureActiveSlotReady(false)) {
            return RenderPassResult::Failed("LightingAndShadows: failed to acquire idle forward descriptor slot");
        }
        auto& activeSlot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];
        auto* localShadowSRV = shadowPass.GetLocalShadows().GetSRV();
        const auto localIdentity = device->GetResources().AcquireNative(localShadowSRV).GetHandle();
        if (localIdentity != activeSlot.BoundLocalAtlas) {
            if (!builder.UpdateAllMaterialTexture(activeSlot.DescriptorPool, activeSlot.DefaultDescriptorSet, 0, 16, localShadowSRV)) {
                return RenderPassResult::Failed("lighting/environment preparation failed");
            }
            activeSlot.BoundLocalAtlas = localIdentity;
        }
        if (!env.GetEnvironment().Prepare(world.Skybox)) {
            return RenderPassResult::Failed("lighting/environment preparation failed");
        }
        const auto& lighting = fs.Lighting.Scene;
        env.SetPreparedManualIBL(env.GetUseIBL() && world.Skybox.Type == 1 && world.Skybox.HDRPath.empty());
        const bool skyIBLAvailable = env.IsIBLAllowed() &&
            (env.GetEnvironment().Ready() || env.IsPreparedManualIBL() || env.HasDynamicSkyIBL()) &&
            lighting.EnvironmentLighting;
        const auto resolvedReflection = b.ReflectionSvc->ResolvePublication(*b.Reflection, fs.ReflectionPub, fs.UseSSR, skyIBLAvailable);
        if (b.OutReflectionFrame) *b.OutReflectionFrame = resolvedReflection;
        if (resolvedReflection.State == ReflectionState::Fallback || !resolvedReflection.Diagnostic.empty()) {
            viewCtx.Diagnostics().AddFallback(resolvedReflection.Diagnostic);
        }

        const std::array<std::shared_ptr<RHITexture>, 3> ibl = {
            env.ActiveIrradiance(), env.ActivePrefilter(), env.ActiveBRDF()};
        std::array<RHIResourceHandle, 3> identities{};
        std::array<nri::Descriptor*, 3> descriptors{};
        for (size_t i = 0; i < 3; ++i) {
            if (!ibl[i] || !ibl[i]->GetSRV()) {
                return RenderPassResult::Failed("lighting/environment preparation failed");
            }
            identities[i] = ibl[i]->GetHandle();
            descriptors[i] = ibl[i]->GetSRV();
        }
        if (identities != activeSlot.BoundIBL) {
            if (!builder.UpdateAllMaterialTextures(activeSlot.DescriptorPool, activeSlot.DefaultDescriptorSet, 0, 6, descriptors)) {
                return RenderPassResult::Failed("lighting/environment preparation failed");
            }
            activeSlot.BoundIBL = identities;
            env.BoundIBL() = identities;
        }

        const auto skyTexture = env.GetEnvironment().Ready()
            ? env.GetEnvironment().Ready()->Radiance
            : RHIMaterial::GetDefaultIrradianceCubemap();
        if (!skyTexture || !skybox.UpdateEnvironmentTexture(activeSlot.DescriptorPool, skyTexture->GetSRV())) {
            return RenderPassResult::Failed("lighting/environment preparation failed");
        }
        nri::Descriptor* atmoSkyViewSRV = (fs.Atmosphere && fs.Atmosphere->UsePhysicalAtmosphere &&
                                           fs.Atmosphere->SkyViewLUT && fs.Atmosphere->SkyViewLUT->IsValid())
            ? fs.Atmosphere->SkyViewLUT->GetSRV() : nullptr;
        nri::Descriptor* atmoTransSRV = (fs.Atmosphere && fs.Atmosphere->UsePhysicalAtmosphere &&
                                         fs.Atmosphere->TransmittanceLUT && fs.Atmosphere->TransmittanceLUT->IsValid())
            ? fs.Atmosphere->TransmittanceLUT->GetSRV() : nullptr;
        if (!skybox.UpdatePhysicalAtmosphereTextures(activeSlot.DescriptorPool, atmoSkyViewSRV, atmoTransSRV)) {
            return RenderPassResult::Failed("lighting/environment preparation failed");
        }

        auto* cascadeShadowSRV = shadowPass.GetCascadedShadows().GetSRV();
        const auto shadowIdentity = device->GetResources().AcquireNative(cascadeShadowSRV).GetHandle();
        if (shadowIdentity != activeSlot.BoundCascadeAtlas) {
            if (!builder.UpdateAllMaterialTexture(activeSlot.DescriptorPool, activeSlot.DefaultDescriptorSet, 0, 15, cascadeShadowSRV)) {
                return RenderPassResult::Failed("lighting/environment preparation failed");
            }
            activeSlot.BoundCascadeAtlas = shadowIdentity;
        }

        fs.SceneConstants.ViewProjection = fs.SceneConstants.ViewProjection;
        fs.SceneConstants.View = camera.GetViewMatrix();
        fs.SceneConstants.CameraPosition = glm::vec4(camera.GetPosition(), (settings.EnableToneMapping || fs.CaptureLinearHdr) ? 1.0f : 0.0f);
        fs.SceneConstants.AmbientLight = glm::vec4(0.22f, 0.25f, 0.32f, lighting.AmbientIntensity);
        fs.SceneConstants.SunDirection = glm::vec4(lighting.SunDirection, 0.0f);
        fs.SceneConstants.SunColor = glm::vec4(1.0f, 0.98f, 0.92f, 1.0f);

        RHIMultiLightBufferData lightData{};
        lightData.CameraPosAndExposure = glm::vec4(camera.GetPosition(), 1.0f);
        lightData.ReservedHeader[0].x = settings.EnableStudioLightLobes ? 0.0f : 1.0f;
        lightData.ReservedHeader[1].y = fs.UseGTAO && settings.EnableGTAO ? 1.0f : 0.0f;
        lightData.ReservedHeader[1].z = fs.UseGTAO && settings.EnableContactShadows && world.DirectionalLight ? 1.0f : 0.0f;
        lightData.ReservedHeader[1].w = fs.UseGTAO && settings.EnableGTAO ? std::clamp(settings.GTAOMultiBounce, 0.0f, 1.0f) : 0.0f;

        auto* neutral = RHIMaterial::GetDefaultWhiteTexture().get();
        auto* defaultPrefilter = RHIMaterial::GetDefaultPrefilterCubemap().get();
        auto* fallbackBlack = RHIMaterial::GetDefaultBlackTexture().get();
        auto* fallbackTransparentBlack = RHIMaterial::GetDefaultTransparentBlackTexture().get();
        if (!neutral || !defaultPrefilter || !fallbackBlack || !fallbackTransparentBlack) {
            return RenderPassResult::Failed("LightingAndShadows: default textures unavailable");
        }
        std::array<nri::Descriptor*, MaxActiveReflectionProbes> probeSRVs{};
        probeSRVs.fill(defaultPrefilter->GetSRV());
        std::array<nri::Descriptor*, MaxActiveReflectionProbes> probeOctSRVs{};
        probeOctSRVs.fill(fallbackBlack->GetSRV());
        const std::array<nri::Descriptor*, 3> fallbackDBufferSRVs = {
            fallbackTransparentBlack->GetSRV(),
            fallbackTransparentBlack->GetSRV(),
            fallbackTransparentBlack->GetSRV()
        };
        std::array<nri::Descriptor*, 3> dBufferSRVs = fallbackDBufferSRVs;
        if (fs.UseDecals) {
            if (fs.DecalDBufferBaseColor && fs.DecalDBufferBaseColor->IsValid()) {
                dBufferSRVs[0] = fs.DecalDBufferBaseColor->GetSRV();
            }
            if (fs.DecalDBufferNormal && fs.DecalDBufferNormal->IsValid()) {
                dBufferSRVs[1] = fs.DecalDBufferNormal->GetSRV();
            }
            if (fs.DecalDBufferRoughMetal && fs.DecalDBufferRoughMetal->IsValid()) {
                dBufferSRVs[2] = fs.DecalDBufferRoughMetal->GetSRV();
            }
        }
        const auto& activeProbes = env.GetActiveProbePrefilters();
        const auto& activeOctProbes = env.GetActiveProbeOctahedrals();
        const auto& fallbackReasons = env.GetActiveProbeFallbackReasons();
        for (uint32_t slot = 0; slot < MaxActiveReflectionProbes; ++slot) {
            const auto& probeTex = activeProbes[slot];
            if (probeTex && probeTex->IsValid() && !env.IsCaptureFeedbackTexture(*probeTex)) {
                probeSRVs[slot] = probeTex->GetSRV();
            }
            const auto& octTex = activeOctProbes[slot];
            if (octTex && octTex->IsValid() && !env.IsCaptureFeedbackTexture(*octTex)) {
                probeOctSRVs[slot] = octTex->GetSRV();
            }
            if (!fallbackReasons[slot].empty()) {
                viewCtx.Diagnostics().AddFallback(fallbackReasons[slot]);
            }
        }
        const auto viewTargets = fs.ViewTargets;
        if (!activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.ForwardOcclusionDescriptorSet, 0, 0,
                {fs.UseGTAO ? viewTargets->GetGTAOResolved()->GetSRV() : neutral->GetSRV(),
                 fs.UseGTAO ? fs.OpaqueSceneDepth->GetSRV() : neutral->GetSRV()}) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.ForwardOcclusionDescriptorSet, 0, 2, probeSRVs) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.ForwardOcclusionDescriptorSet, 0, 7,
                {neutral->GetSRV(), neutral->GetSRV()}) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.ForwardOcclusionDescriptorSet, 0, 9, probeOctSRVs) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.ForwardOcclusionDescriptorSet, 0, 13, dBufferSRVs) ||
            !activeSlot.DescriptorPool.UpdateTexture(activeSlot.ForwardOcclusionDescriptorSet, 0, 16,
                (!fs.UseVisibilityBuffer && fs.UseRTShadows && fs.RTShadowMaskSRV) ? fs.RTShadowMaskSRV : fallbackTransparentBlack->GetSRV()) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.DDGICaptureOcclusionSet, 0, 2, probeSRVs) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.DDGICaptureOcclusionSet, 0, 7,
                {neutral->GetSRV(), neutral->GetSRV()}) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.DDGICaptureOcclusionSet, 0, 9, probeOctSRVs) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.DDGICaptureOcclusionSet, 0, 13, fallbackDBufferSRVs)) {
            return RenderPassResult::Failed("LightingAndShadows: occlusion/probe descriptor update failed");
        }
        {
            RHIVolumetricFogConstants opaqueFogConsts{};
            nri::Descriptor* cloudShadowSRV = neutral->GetSRV();
            if (fs.Atmosphere && fs.Atmosphere->UseCloudShadows) {
                opaqueFogConsts.CloudShadowParams = fs.Atmosphere->CloudShadowParams;
                if (fs.Atmosphere->CloudShadowMapTex && fs.Atmosphere->CloudShadowMapTex->IsValid() &&
                    fs.Atmosphere->CloudShadowMapTex->GetSRV()) {
                    cloudShadowSRV = fs.Atmosphere->CloudShadowMapTex->GetSRV();
                }
            }
            if (!activeSlot.OpaqueFogConstantBuffer.UpdateData(&opaqueFogConsts, sizeof(opaqueFogConsts)) ||
                !activeSlot.DescriptorPool.UpdateTexture(activeSlot.ForwardFogFallbackDescriptorSet, 0, 2, cloudShadowSRV)) {
                return RenderPassResult::Failed("LightingAndShadows: cloud shadow descriptor update failed");
            }
        }
        if (!fs.UseGTAO && (settings.EnableGTAO || settings.EnableContactShadows)) {
            viewCtx.Diagnostics().AddFallback("occlusion_unavailable: single-sample depth/normal/storage required; neutral visibility");
        }

        const auto& lightingSun = fs.Lighting.Sun;
        lightData.SunLight.DirectionAndIlluminance = glm::vec4(lightingSun.Direction, lightingSun.Illuminance);
        lightData.SunLight.ColorAndAmbient = glm::vec4(lightingSun.Color, lightingSun.AmbientIntensity);
        lightData.SunLight.AmbientColor = glm::vec4(lightingSun.AmbientColor, 1.0f);
        lightData.SunLight.ShadowParams = glm::vec4(lightingSun.ShadowBias, lightingSun.ShadowFilterRadius,
            lightingSun.SolarAngularRadius, 0.0f);
        lightData.SunLightChannelAndCookie = glm::uvec4(
            lightingSun.LightChannelMask,
            lightingSun.CookieBindlessIndex,
            std::bit_cast<uint32_t>(std::max(0.05f, lightingSun.CookieScale)),
            1u);
        lightData.LightCounts.z = 1;

        for (uint32_t i = 0; i < fs.Lighting.PointCount; ++i) {
            const auto& source = fs.Lighting.PointLights[i];
            auto& target = lightData.PointLights[i];
            target.PositionAndRadius = glm::vec4(source.Position, source.Radius);
            target.ColorAndIntensity = glm::vec4(source.Color, source.Intensity);
            target.Params = glm::vec4(source.Falloff, source.MinRadius * source.MinRadius,
                source.Directional ? 1.0f : 0.0f, 0.0f);
            const uint32_t packedProfiles =
                (source.IESBindlessIndex & 0xFFFFu) | ((source.CookieBindlessIndex & 0xFFFFu) << 16u);
            target.Reserved = glm::vec4(
                std::bit_cast<float>(source.LightChannelMask),
                std::bit_cast<float>(packedProfiles),
                source.Directional ? std::max(0.05f, source.CookieScale) : 0.0f,
                1.0f);
        }
        lightData.LightCounts.x = fs.Lighting.PointCount;

        for (uint32_t i = 0; i < fs.Lighting.SpotCount; ++i) {
            const auto& source = fs.Lighting.SpotLights[i];
            auto& target = lightData.SpotLights[i];
            target.PositionAndRange = glm::vec4(source.Position, source.Range);
            target.DirectionAndIntensity = glm::vec4(source.Direction, source.Intensity);
            target.ColorAndInnerAngle = glm::vec4(source.Color, source.CosInnerAngle);
            const uint32_t packedProfilesAndFlag =
                0x40000000u | (source.IESBindlessIndex & 0x7FFFu) | ((source.CookieBindlessIndex & 0x7FFFu) << 15u);
            target.AngleParams = glm::vec4(
                source.CosOuterAngle,
                source.Falloff,
                std::bit_cast<float>(source.LightChannelMask),
                std::bit_cast<float>(packedProfilesAndFlag));
        }
        lightData.LightCounts.y = fs.Lighting.SpotCount;

        for (uint32_t i = 0; i < fs.Lighting.RectCount; ++i) {
            const auto& source = fs.Lighting.RectLights[i];
            auto& target = lightData.RectLights[i];
            const float signedHeight = (source.Shape == AreaLightShape::Disk) ? -source.Height : source.Height;
            target.PositionAndWidth = glm::vec4(source.Position, source.Width);
            target.DirectionAndHeight = glm::vec4(source.Direction, signedHeight);
            target.UpAndRange = glm::vec4(source.Up, source.Range);
            target.ColorAndIntensity = glm::vec4(source.Color, source.SignedIntensity);
            lightData.RectLightChannelAndCookie[i] = glm::uvec4(
                source.LightChannelMask,
                source.CookieBindlessIndex,
                0u,
                1u);
        }
        lightData.ReservedHeader[1].x = static_cast<float>(fs.Lighting.RectCount);

        const bool useIBL = skyIBLAvailable;
        lightData.ReservedHeader[0].y = lighting.AmbientIntensity * (lighting.EnvironmentLighting ? env.GetEnvironment().SourceExposure() : 1.0f);
        lightData.ReservedHeader[0].z = lighting.EnvironmentLighting && !useIBL ? 1.f : 0.f;
        lightData.ReservedHeader[0].w = lighting.EnvironmentLighting && useIBL && world.Skybox.Type == 1 && std::isfinite(world.Skybox.EnvironmentRotation)
            ? glm::radians(world.Skybox.EnvironmentRotation) : 0.0f;
        lightData.LightCounts.w = useIBL ? 1u : 0u;
        if (fs.UseRTShadows && fs.RTShadowMaskFlags != 0u) {
            uint32_t rtFlags = fs.RTShadowMaskFlags & 7u;
            if (fs.UseGTAO) {
                rtFlags |= 8u;
            }
            lightData.ExtendedLightPadding[0] = glm::uvec4(
                rtFlags, fs.RTShadowLocalKey0, fs.RTShadowLocalKey1, 0u);
        } else {
            lightData.ExtendedLightPadding[0] = glm::uvec4(0u);
        }

        if (!m_Owner->GetLightBuffer().Update(lightData)) {
            return RenderPassResult::Failed("light uniform update failed");
        }

        {
            const float envIntensity = lighting.AmbientIntensity * (lighting.EnvironmentLighting ? env.GetEnvironment().SourceExposure() : 1.0f);
            const bool diffuseOnlyFlag = lighting.EnvironmentLighting && !useIBL;
            const float skyRotationRad = lightData.ReservedHeader[0].w;
            const auto probeBufferData = env.BuildReflectionProbeBufferData(
                resolvedReflection, useIBL, fs.UseSSR, envIntensity,
                glm::vec3(lightData.SunLight.AmbientColor), diffuseOnlyFlag, skyRotationRad);
            if (!env.GetReflectionProbeBuffer().IsValid() ||
                !env.GetReflectionProbeBuffer().UpdateData(&probeBufferData, sizeof(probeBufferData))) {
                return RenderPassResult::Failed("reflection probe uniform update failed");
            }
        }

        const auto& sun = lightData.SunLight;
        fs.SceneConstants.SunDirection = glm::vec4(sun.DirectionAndIlluminance.x,
                                                   sun.DirectionAndIlluminance.y,
                                                   sun.DirectionAndIlluminance.z,
                                                   sun.DirectionAndIlluminance.w);
        fs.SceneConstants.SunColor = sun.ColorAndAmbient;
        fs.SceneConstants.AmbientLight = glm::vec4(sun.AmbientColor.r, sun.AmbientColor.g, sun.AmbientColor.b, sun.ColorAndAmbient.w);

        if (!m_Owner->GetSceneConstantBuffer().IsValid() ||
            !m_Owner->GetSceneConstantBuffer().UpdateData(&fs.SceneConstants, sizeof(RHISceneConstants))) {
            return RenderPassResult::Failed("scene uniform update failed");
        }

        {
            RenderWindEnvironment windEnv = world.Wind;
            const uint32_t bendTexIdx = m_Owner->SyncGrassBendBindlessTexture(world.GrassBendMap);
            if (bendTexIdx != UINT32_MAX && world.GrassBendMap.CoverageMeters > 0.0f) {
                windEnv.GrassBendOriginAndInvCov = glm::vec4(
                    world.GrassBendMap.WorldOriginXZ.x,
                    world.GrassBendMap.WorldOriginXZ.y,
                    1.0f / world.GrassBendMap.CoverageMeters,
                    1.0f);
                windEnv.GrassBendBindlessMeta = glm::uvec4(
                    bendTexIdx,
                    RHIBindlessRegistry::SamplerLinearClampIndex,
                    world.GrassBendMap.Resolution,
                    static_cast<uint32_t>(world.GrassBendMap.ContentRevision & 0xFFFFFFFFull));
            } else {
                windEnv.GrassBendOriginAndInvCov = glm::vec4(0.0f, 0.0f, 0.0f, 0.0f);
                windEnv.GrassBendBindlessMeta = glm::uvec4(0xFFFFFFFFu, RHIBindlessRegistry::SamplerLinearClampIndex, 0u, 0u);
            }
            windEnv.Pad0 = 0.0f;
            if (fs.World && !fs.World->WaterBodies.empty()) {
                for (const auto& wb : fs.World->WaterBodies) {
                    if ((wb.Flags & RenderWaterFlags::Visible) == 0u) continue;
                    if (wb.ShorelineWetnessHeight > 0.004f) {
                        const uint32_t yQ = static_cast<uint32_t>(std::clamp<int32_t>(
                            static_cast<int32_t>(std::lround(wb.Position.y * 16.0f)) + 32768, 0, 65535));
                        const uint32_t hQ = static_cast<uint32_t>(std::clamp<int32_t>(
                            static_cast<int32_t>(std::lround(wb.ShorelineWetnessHeight * 256.0f)), 1, 65535));
                        const uint32_t packed = yQ | (hQ << 16u);
                        std::memcpy(&windEnv.Pad0, &packed, sizeof(uint32_t));
                    }
                    break;
                }
            }
            std::array<uint8_t, (sizeof(RenderWindEnvironment) + 255u) & ~255u> paddedWind{};
            std::memcpy(paddedWind.data(), &windEnv, sizeof(RenderWindEnvironment));
            if (!m_Owner->GetWindConstantBuffer().IsValid() ||
                !m_Owner->GetWindConstantBuffer().UpdateData(paddedWind.data(), paddedWind.size())) {
                return RenderPassResult::Failed("wind uniform update failed");
            }
        }

        return resolvedReflection.State == ReflectionState::Fallback
            ? RenderPassResult::Fallback(resolvedReflection.Diagnostic)
            : RenderPassResult{};
    }

    RenderPassResult ForwardOpaquePass::LightingAndShadowsStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->m_ShadowPass || !m_Binding.has_value() ||
            !m_Binding->FrameState || !context.Commands) {
            return RenderPassResult::Failed("LightingAndShadows: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        uint32_t localDraws = 0;
        uint32_t& drawRef = m_Binding->FrameState->DrawCallCount ? *m_Binding->FrameState->DrawCallCount : localDraws;
        std::string shadowDiag;
        if (!m_Owner->m_ShadowPass->Record(*context.Commands, m_Recorder, drawRef, &shadowDiag)) {
            return RenderPassResult::Failed(shadowDiag);
        }
        return {};
    }

    void ForwardOpaquePass::LightingAndShadowsStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Binding.reset();
    }

} // namespace Kite::Passes
