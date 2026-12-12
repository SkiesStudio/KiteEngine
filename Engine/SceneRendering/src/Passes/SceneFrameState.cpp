#include "SceneFrameState.hpp"
#include "EnvironmentCoordinator.hpp"
#include "ForwardOpaquePass.hpp"
#include "SkyboxAndResolvePass.hpp"
#include <Kite/ClusterLightCuller.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderFrameBlackboard.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/ViewContext.hpp>
#include <algorithm>
#include <array>

namespace Kite::Passes {
    using namespace Kite::RHI;

    BuiltinMaterialBindContext SceneFrameState::BuildBuiltinBindContext() const {
        BuiltinMaterialBindContext ctx;
        ctx.MaterialTextures = MaterialTextures;
        ctx.FeedbackFilter = FeedbackFilter;
        ctx.ForwardDescriptorPool = &ForwardPass->GetDescriptorPool();
        ctx.IrradianceSRV = EnvCoordinator->ActiveIrradiance() ? EnvCoordinator->ActiveIrradiance()->GetSRV() : nullptr;
        ctx.PrefilterSRV = EnvCoordinator->ActivePrefilter() ? EnvCoordinator->ActivePrefilter()->GetSRV() : nullptr;
        ctx.BrdfLUTSRV = EnvCoordinator->ActiveBRDF() ? EnvCoordinator->ActiveBRDF()->GetSRV() : nullptr;
        ctx.OpaqueSceneColor = OpaqueSceneColor;
        ctx.OpaqueSceneDepth = OpaqueSceneDepth;
        ctx.CascadeShadowSRV = ShadowsPass->GetCascadedShadows().GetSRV();
        ctx.LocalShadowSRV = ShadowsPass->GetLocalShadows().GetSRV();
        ctx.Width = Width;
        ctx.Height = Height;
        return ctx;
    }

    SceneDrawPrepareContext SceneFrameState::BuildDrawPrepareContext() const {
        SceneDrawPrepareContext ctx;
        ctx.Device = Device;
        ctx.MaterialTextures = MaterialTextures;
        ctx.FeedbackFilter = FeedbackFilter;
        ctx.ForwardPipelineLayout = &ForwardPass->GetPipelineLayout();
        ctx.ForwardDescriptorPool = &ForwardPass->GetDescriptorPool();
        ctx.DefaultPipelineSDR = ForwardPass->GetPipeline();
        ctx.DefaultPipelineHDR = ForwardPass->GetHDRPipeline();
        ForwardOpaquePass* fwd = ForwardPass;
        ctx.CreateBuiltinPipeline = [fwd](nri::Format colorFmt, nri::Format depthFmt, uint8_t samples,
                                          SurfaceType surface, CullMode cull, bool depthWrite,
                                          bool reflectionMRT, bool reverseWind, bool sssMRT, bool skinned,
                                          bool stage1DepthEqual, bool enablePDO) {
            return fwd->GetOrCreatePipeline(colorFmt, depthFmt, samples, surface, cull, depthWrite,
                                            reflectionMRT, reverseWind, sssMRT, skinned, stage1DepthEqual, enablePDO);
        };
        ctx.Stage1PreOpaqueActive = UseDecals;
        ctx.Stage1CreateBuiltinPipeline = [fwd](nri::Format depthFmt, uint8_t samples,
                                                CullMode cull, bool reverseWind, bool skinned) {
            return fwd->GetOrCreateStage1Pipeline(depthFmt, samples, cull, reverseWind, skinned);
        };
        ctx.DepthPrepassActive = UseForwardDepthPrepass;
        ctx.DepthOnlyCreateBuiltinPipeline = [fwd](nri::Format depthFmt, uint8_t samples,
                                                   CullMode cull, bool reverseWind, bool skinned) {
            return fwd->GetOrCreateDepthOnlyPipeline(depthFmt, samples, cull, reverseWind, skinned);
        };
        ctx.SceneTargetFormat = SceneTargetFormat;
        ctx.DepthFormat = DepthFormat;
        ctx.SampleCount = SampleCount;
        ctx.UseSSR = UseSSR;
        ctx.UsePlanarResolve = UsePlanarResolve;
        ctx.UseSSS = UseSSS;
        ctx.UseFog = UseFog;
        ctx.UseGTAO = UseGTAO;
        ctx.UseDDGI = UseDDGI;
        ctx.UseRTShadows = UseRTShadows && !UseVisibilityBuffer;
        ctx.ReverseWinding = ReverseWinding;
        ctx.OpaqueSceneColor = OpaqueSceneColor;
        ctx.OpaqueSceneDepth = OpaqueSceneDepth;
        ctx.LightCBV = ForwardPass->GetLightBuffer().GetCBV();
        ctx.CascadeShadowCBV = ShadowsPass->GetCascadedShadows().GetConstantsCBV();
        ctx.LocalShadowCBV = ShadowsPass->GetLocalShadows().GetConstantsCBV();
        ctx.ReflectionProbeCBV = EnvCoordinator->GetReflectionProbeBuffer().GetCBV();
        ctx.ActiveForwardDDGICBV = ActiveForwardDDGICBV;
        ctx.WindCBV = ForwardPass ? ForwardPass->GetWindConstantBuffer().GetCBV() : nullptr;
        ctx.DisabledFogCBV = ForwardPass->GetOpaqueFogConstantBuffer().GetCBV();
        ctx.TransparentFogCBV = TransparentFogCBV;
        ctx.AdditiveFogCBV = AdditiveFogCBV;
        ctx.FroxelIntegratedSRV = FroxelIntegratedTex ? FroxelIntegratedTex->GetSRV() : nullptr;
        ctx.FroxelResolvedSRV = ResolvedFogMediaTex ? ResolvedFogMediaTex->GetSRV() : nullptr;
        ctx.CloudShadowSRV = (Atmosphere && Atmosphere->UseCloudShadows &&
                              Atmosphere->CloudShadowMapTex && Atmosphere->CloudShadowMapTex->IsValid())
            ? Atmosphere->CloudShadowMapTex->GetSRV() : nullptr;
        ctx.AerialPerspectiveSRV = (Atmosphere && Atmosphere->UsePhysicalAtmosphere &&
                                    Atmosphere->AerialPerspectiveIntensity > 0.0f &&
                                    Atmosphere->AerialPerspectiveLUT && Atmosphere->AerialPerspectiveLUT->IsValid())
            ? Atmosphere->AerialPerspectiveLUT->GetSRV() : nullptr;
        ctx.AerialTransmittanceSRV = (Atmosphere && Atmosphere->UsePhysicalAtmosphere &&
                                      Atmosphere->AerialPerspectiveIntensity > 0.0f &&
                                      Atmosphere->AerialTransmittanceLUT && Atmosphere->AerialTransmittanceLUT->IsValid())
            ? Atmosphere->AerialTransmittanceLUT->GetSRV() : nullptr;
        ctx.GTAOResolvedSRV = (UseGTAO && ViewTargets && ViewTargets->GetGTAOResolved())
            ? ViewTargets->GetGTAOResolved()->GetSRV() : nullptr;
        ctx.RTShadowMaskSRV = (!UseVisibilityBuffer && UseRTShadows && RTShadowMaskSRV) ? RTShadowMaskSRV : nullptr;
        ctx.AreaLightLTC = ForwardPass->GetAreaLightLTC().IsValid() ? &ForwardPass->GetAreaLightLTC() : nullptr;
        ctx.DDGIIrradianceSRV = (UseDDGI && DDGIIrradTex) ? DDGIIrradTex->GetSRV() : nullptr;
        ctx.DDGIDistanceSRV = (UseDDGI && DDGIDistTex) ? DDGIDistTex->GetSRV() : nullptr;
        ctx.DecalDBufferBaseColorSRV = (UseDecals && DecalDBufferBaseColor && DecalDBufferBaseColor->IsValid())
            ? DecalDBufferBaseColor->GetSRV() : nullptr;
        ctx.DecalDBufferNormalSRV = (UseDecals && DecalDBufferNormal && DecalDBufferNormal->IsValid())
            ? DecalDBufferNormal->GetSRV() : nullptr;
        ctx.DecalDBufferRoughMetalSRV = (UseDecals && DecalDBufferRoughMetal && DecalDBufferRoughMetal->IsValid())
            ? DecalDBufferRoughMetal->GetSRV() : nullptr;
        ctx.ActiveReflectionProbePrefilters = EnvCoordinator->GetActiveProbePrefilters();
        ctx.ActiveReflectionProbeOctahedrals = EnvCoordinator->GetActiveProbeOctahedrals();
        ctx.IrradianceSRV = EnvCoordinator->ActiveIrradiance() ? EnvCoordinator->ActiveIrradiance()->GetSRV() : nullptr;
        ctx.PrefilterSRV = EnvCoordinator->ActivePrefilter() ? EnvCoordinator->ActivePrefilter()->GetSRV() : nullptr;
        ctx.BrdfLUTSRV = EnvCoordinator->ActiveBRDF() ? EnvCoordinator->ActiveBRDF()->GetSRV() : nullptr;
        ctx.CascadeShadowSRV = ShadowsPass->GetCascadedShadows().GetSRV();
        ctx.LocalShadowSRV = ShadowsPass->GetLocalShadows().GetSRV();
        ctx.SkinningPaletteSRV = Skinning.PaletteSRV;
        ctx.MorphDeltaArenaSRV = Skinning.MorphDeltaArenaSRV;
        ctx.MorphActiveWeightsSRV = Skinning.MorphActiveWeightsSRV;
        ctx.SkinDrawConstantsCBV = Skinning.DrawConstantsCBV;
        ctx.ClusterHeaderSRV = ClusterHeaderSRV;
        ctx.ClusterGridSRV = ClusterGridSRV;
        ctx.ClusterIndicesSRV = ClusterIndicesSRV;
        ctx.ClusterLightsSRV = ClusterLightsSRV;
        const bool hasLiveVSM = UseVSM && ActiveVSMManager && ActiveVSMManager->IsInitialized();
        ctx.FallbackVSMCBV = ForwardPass->GetFallbackVSMCBV();
        ctx.FallbackVSMPhysicalPagesSRV = ForwardPass->GetFallbackVSMTextureSRV();
        ctx.FallbackVSMBufferSRV = ForwardPass->GetFallbackVSMBufferSRV();
        if (hasLiveVSM) {
            ctx.VSMReceiverCBV = ActiveVSMManager->GetActiveSlot().ReceiverConstantsBuffer.GetCBV();
            ctx.VSMPhysicalPagesSRV = ActiveVSMManager->GetPhysicalPagePoolTexture().GetSRV();
            ctx.VSMPageTableSRV = ActiveVSMManager->GetVirtualPageTableBuffer().GetSRV();
            ctx.VSMViewsSRV = ActiveVSMManager->GetActiveSlot().ViewDescUploadBuffer.GetSRV();
        } else {
            ctx.VSMReceiverCBV = ctx.FallbackVSMCBV;
            ctx.VSMPhysicalPagesSRV = ctx.FallbackVSMPhysicalPagesSRV;
            ctx.VSMPageTableSRV = ctx.FallbackVSMBufferSRV;
            ctx.VSMViewsSRV = ctx.FallbackVSMBufferSRV;
        }
        ctx.EnableBindlessMaterials = EnableBindlessMaterials;
        ctx.AnyBindlessGraphDraws = const_cast<bool*>(&AnyBindlessGraphDraws);
        ctx.BindlessGraphDrawCount = const_cast<uint32_t*>(&BindlessGraphDrawCount);
        ctx.BindlessGraphFallbackCount = const_cast<uint32_t*>(&BindlessGraphFallbackCount);
        ctx.Width = Width;
        ctx.Height = Height;
        return ctx;
    }

    bool SceneFrameState::PrepareSceneQueues(RenderGraph& graph) {
        if (QueuesPrepared) return QueuesPrepareSucceeded;
        QueuesPrepared = true;
        QueuesPrepareSucceeded = false;

        std::string buildDiag;
        if (!DrawListBuilder->BuildQueues(*World, *Camera, SceneConstants, UseSSS, UseDDGI,
                                          *ProgramCache, *Device, *ViewCtx, DrawList, &buildDiag, ViewOverrides, &Skinning, CaptureActive)) {
            QueuesPrepareError = buildDiag;
            return false;
        }
        if (UseFog) {
            auto* fogUniform = ViewCtx->PreparePassUniform("TransparentFog", sizeof(ActiveFogConstants));
            if (!fogUniform || !fogUniform->UpdateData(&ActiveFogConstants, sizeof(ActiveFogConstants))) {
                QueuesPrepareError = "TransparentFog uniform preparation failed";
                return false;
            }
            TransparentFogCBV = fogUniform->GetCBV();
            if (std::any_of(DrawList.TransparentQueue.begin(), DrawList.TransparentQueue.end(), [](const auto& item) {
                    return item.UseCustomShader && item.SurfaceType == SurfaceType::Additive;
                })) {
                auto additiveFog = ActiveFogConstants;
                additiveFog.FogParams.w = 1.0f;
                auto* additiveUniform = ViewCtx->PreparePassUniform("AdditiveFog", sizeof(additiveFog));
                if (!additiveUniform || !additiveUniform->UpdateData(&additiveFog, sizeof(additiveFog))) {
                    QueuesPrepareError = "AdditiveFog uniform preparation failed";
                    return false;
                }
                AdditiveFogCBV = additiveUniform->GetCBV();
            }
        }
        const auto prepareCtx = BuildDrawPrepareContext();
        std::string prepError;
        if (!DrawListBuilder->PrepareQueueResources(graph, "OpaqueAndSky", DrawList.OpaqueQueue, false, prepareCtx, *ViewCtx, &prepError)) {
            QueuesPrepareError = "material input preparation failed: " + (graph.GetError().empty() ? prepError : graph.GetError());
            return false;
        }
        SceneDrawListBuilder::SortOpaqueQueue(DrawList);
        if (!DeferOpaqueBatchPrep) {
            if (!DrawListBuilder->PrepareOpaqueBatches(*ViewCtx, DrawList)) {
                QueuesPrepareError = "instance batch preparation failed";
                return false;
            }
            OpaqueBatchesPrepared = true;
            ++OpaqueBatchPrepCount;
        } else {
            OpaqueBatchesPrepared = false;
        }
        if (AllowCaptureTransparent) {
            if (!DrawListBuilder->PrepareQueueResources(graph, "Transparent", DrawList.TransparentQueue, CopyRefraction, prepareCtx, *ViewCtx, &prepError)) {
                QueuesPrepareError = "material input preparation failed: " + (graph.GetError().empty() ? prepError : graph.GetError());
                return false;
            }
            SceneDrawListBuilder::SortTransparentQueue(DrawList);
        }
        if (!DrawListBuilder->FinalizeCulledMaterialRecords(DrawList, AllowCaptureTransparent, prepareCtx, *ViewCtx)) {
            QueuesPrepareError = "culled material input finalization failed";
            return false;
        }
        QueuesPrepareSucceeded = true;
        return true;
    }

    bool SceneFrameState::DeclareForwardPassReads(RenderGraph& graph, const char* passName) const {
        const bool isPreOpaque = (std::string_view(passName) == "PreOpaqueReceiverPrep") ||
                                 (std::string_view(passName) == "ForwardDepthPrepass");
        nri::DescriptorSet* occlusionSet = isPreOpaque
            ? ForwardPass->GetDDGICaptureOcclusionSet()
            : ForwardPass->GetForwardOcclusionDescriptorSet();
        if (!occlusionSet || !graph.DeclareRead(passName, occlusionSet)) return false;
        for (auto* cbv : {ForwardPass->GetSceneConstantBuffer().GetCBV(),
                          ForwardPass->GetWindConstantBuffer().GetCBV(),
                          ForwardPass->GetLightBuffer().GetCBV(),
                          ShadowsPass->GetCascadedShadows().GetConstantsCBV(),
                          ShadowsPass->GetLocalShadows().GetConstantsCBV(),
                          EnvCoordinator->GetReflectionProbeBuffer().GetCBV(),
                          ActiveForwardDDGICBV}) {
            if (!graph.DeclareRead(passName, cbv)) return false;
        }
        if (Skinning.ForwardSkinningSet && !graph.DeclareRead(passName, Skinning.ForwardSkinningSet)) return false;
        if (Skinning.DrawConstantsCBV && !graph.DeclareRead(passName, Skinning.DrawConstantsCBV)) return false;
        nri::DescriptorSet* clusterSet = ActiveClusteredLightSet
            ? ActiveClusteredLightSet
            : ForwardPass->GetClusteredLightFallbackDescriptorSet();
        if (clusterSet && !graph.DeclareRead(passName, clusterSet)) return false;
        if (ClusterCuller && !ClusterCuller->DeclareConsumerReads(graph, passName, UseClusteredLighting)) return false;
        const bool hasLiveVSM = !isPreOpaque && UseVSM && ActiveVSMManager && ActiveVSMManager->IsInitialized();
        if (hasLiveVSM) {
            if (!graph.DeclareRead(passName, ActiveVSMManager->GetActiveSlot().ReceiverConstantsBuffer.GetCBV())) return false;
            if (!graph.DeclareRead(passName, ActiveVSMManager->GetPhysicalPagePoolTexture().GetSRV())) return false;
            if (!graph.DeclareBuffer(passName, ActiveVSMManager->GetVirtualPageTableBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead)) return false;
            if (!graph.DeclareBuffer(passName, ActiveVSMManager->GetActiveSlot().ViewDescUploadBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead)) return false;
        } else {
            if (!graph.DeclareRead(passName, ForwardPass->GetFallbackVSMCBV())) return false;
            if (!graph.DeclareRead(passName, ForwardPass->GetFallbackVSMTextureSRV())) return false;
            if (!graph.DeclareRead(passName, ForwardPass->GetFallbackVSMBufferSRV())) return false;
        }
        const auto& activeProbes = EnvCoordinator->GetActiveProbePrefilters();
        for (uint32_t slot = 0; slot < MaxActiveReflectionProbes; ++slot) {
            const auto& probeTex = activeProbes[slot];
            if (probeTex && probeTex->IsValid() && !EnvCoordinator->IsCaptureFeedbackTexture(*probeTex)) {
                if (!graph.DeclareRead(passName, probeTex->GetSRV())) return false;
            }
        }
        if (AnyBindlessGraphDraws) {
            auto& bindless = RHI::RHIBindlessRegistry::Get();
            if (bindless.IsInitialized()) {
                if (!graph.DeclareBuffer(passName, bindless.GetMaterialHeapBuffer().AcquireLease(),
                                         RHI::RHIAccess::ShaderResourceRead)) {
                    return false;
                }
                if (bindless.GetMaterialGraphParamHeapBuffer().IsValid() &&
                    !graph.DeclareBuffer(passName, bindless.GetMaterialGraphParamHeapBuffer().AcquireLease(),
                                         RHI::RHIAccess::ShaderResourceRead)) {
                    return false;
                }
                if (bindless.GetMaterialReliefHeapBuffer().IsValid() &&
                    !graph.DeclareBuffer(passName, bindless.GetMaterialReliefHeapBuffer().AcquireLease(),
                                         RHI::RHIAccess::ShaderResourceRead)) {
                    return false;
                }
                for (nri::Descriptor* texSRV : bindless.CollectActiveTextureSRVs()) {
                    if (texSRV && !graph.DeclareRead(passName, texSRV)) return false;
                }
            }
        }
        if (!isPreOpaque && !UseVisibilityBuffer && UseRTShadows && RTShadowMaskSRV && !graph.DeclareRead(passName, RTShadowMaskSRV)) return false;
        return true;
    }

    bool SceneFrameState::PrepareDDGI(RenderGraph& graph,
                                      DDGIPass& ddgiPass,
                                      DDGICaptureRecordInputs& outCaptureInputs,
                                      DDGIGraphBindingInputs& outGraphBindings) {
        const bool useRTDDGI = (CurrentGIFrame.EffectiveBackend == DDGIBackendMode::RTDDGI) &&
                               ddgiPass.SupportsRayTracing();
        std::vector<DDGICaptureDraw> ddgiDraws;
        RHISkyboxConstants skyboxBase{};
        nri::Pipeline* ddgiSkyboxPipeline = nullptr;
        bool hasSkyDraw = false;
        std::array<nri::Descriptor*, MaxActiveReflectionProbes> activeProbeSRVs{};
        if (!useRTDDGI) {
            std::string ddgiDrawError;
            if (!DrawListBuilder->BuildDDGICaptureDraws(DrawList.OpaqueQueue, DrawList.DDGIOpaqueCulledQueue,
                                                        BuildBuiltinBindContext(), ForwardPass->GetPipelineLayout(),
                                                        ForwardPass->GetDescriptorPool(), ddgiDraws, &ddgiDrawError,
                                                        CurrentGIFrame.UseCoarseLODCapture)) {
                return false;
            }
            hasSkyDraw = SkyboxPass->ComputeSkyboxState(
                *World, *Settings, Lighting.Scene, *EnvCoordinator, *Camera,
                false, 0.0f, 0.0f, true, false, false,
                nri::Format::RGBA16_SFLOAT, nri::Format::D32_SFLOAT, 1,
                skyboxBase, ddgiSkyboxPipeline);

            const auto& activeProbes = EnvCoordinator->GetActiveProbePrefilters();
            for (uint32_t slot = 0; slot < MaxActiveReflectionProbes; ++slot) {
                const auto& probeTex = activeProbes[slot];
                if (probeTex && probeTex->IsValid() && !EnvCoordinator->IsCaptureFeedbackTexture(*probeTex)) {
                    activeProbeSRVs[slot] = probeTex->GetSRV();
                }
            }
        }

        const auto prevDDGI = ViewCtx->GetDDGIHistory();
        DDGIHistoryFrame filteredPrev = prevDDGI;
        if (filteredPrev.StateHash != DDGIHash ||
            filteredPrev.ProbeCount != CurrentGIFrame.ProbeCount ||
            filteredPrev.ProbesPerCascade != CurrentGIFrame.ProbesPerCascade ||
            filteredPrev.CascadeCount != CurrentGIFrame.CascadeCount) {
            filteredPrev = {};
        }

        outGraphBindings = DDGIGraphBindingInputs{
            DDGIIrradTex,
            DDGIDistTex,
            &ForwardPass->GetDescriptorPool(),
            ForwardPass->GetForwardOcclusionDescriptorSet(),
            ForwardPass->GetDDGICaptureOcclusionSet(),
            ForwardPass->GetForwardFogFallbackDescriptorSet(),
            ForwardPass->GetDisabledFogConstantBuffer().GetCBV(),
            ForwardPass->GetDefaultDescriptorSet(),
            ForwardPass->GetLightBuffer().GetCBV(),
            ShadowsPass->GetCascadedShadows().GetConstantsCBV(),
            ShadowsPass->GetLocalShadows().GetConstantsCBV(),
            EnvCoordinator->GetReflectionProbeBuffer().GetCBV(),
            activeProbeSRVs,
            hasSkyDraw,
            SkyboxPass->GetSkyboxDescriptorSet(),
            ForwardPass->GetDefaultInstanceBuffer().GetCBV(),
            Skinning.ForwardSkinningSet,
            Skinning.DrawConstantsCBV,
            ClusteredLightFallbackSet ? ClusteredLightFallbackSet : ForwardPass->GetClusteredLightFallbackDescriptorSet(),
            ForwardPass->GetVSMFallbackDescriptorSet(),
            ForwardPass->GetBindlessSpace9DescriptorSet()};

        if (!ddgiPass.BuildPlan(*ViewCtx, *World, filteredPrev, DDGIHash, CurrentGIFrame, SceneConstants,
                                hasSkyDraw ? &skyboxBase : nullptr, hasSkyDraw, ViewTargets.get(),
                                std::move(ddgiDraws), DDGIPlanData) ||
            DDGIPlanData.ResetSeed != DDGIResetSeed ||
            DDGIPlanData.NeedsClearPass != DDGINeedsClearPass ||
            !ddgiPass.PrepareGraphBindings(graph, DDGIPlanData, outGraphBindings)) {
            return false;
        }

        outCaptureInputs = DDGICaptureRecordInputs{
            ForwardPass->GetOrCreateDDGICapturePipeline(false),
            ForwardPass->GetOrCreateDDGICapturePipeline(true),
            ddgiSkyboxPipeline,
            &ForwardPass->GetPipelineLayout(),
            &SkyboxPass->GetSkyboxPipelineLayout(),
            &ForwardPass->GetDescriptorPool(),
            ForwardPass->GetLightBuffer().GetCBV(),
            ShadowsPass->GetCascadedShadows().GetConstantsCBV(),
            ShadowsPass->GetLocalShadows().GetConstantsCBV(),
            EnvCoordinator->GetReflectionProbeBuffer().GetCBV(),
            ForwardPass->GetDisabledFogConstantBuffer().GetCBV(),
            ForwardPass->GetDDGICaptureOcclusionSet(),
            ForwardPass->GetForwardFogFallbackDescriptorSet(),
            SkyboxPass->GetSkyboxDescriptorSet(),
            ForwardPass->GetDefaultInstanceBuffer().GetCBV(),
            Skinning.ForwardSkinningSet,
            Skinning.DrawConstantsCBV,
            ClusteredLightFallbackSet ? ClusteredLightFallbackSet : ForwardPass->GetClusteredLightFallbackDescriptorSet(),
            ForwardPass->GetVSMFallbackDescriptorSet(),
            ForwardPass->GetBindlessSpace9DescriptorSet()};

        if (!useRTDDGI) {
            if (!ForwardPass->UpdateActiveBindlessDescriptors()) {
                return false;
            }
            {
                auto& bindless = RHI::RHIBindlessRegistry::Get();
                if (bindless.IsInitialized()) {
                    if (bindless.GetMaterialHeapBuffer().IsValid() &&
                        !graph.DeclareBuffer("DDGICapture", bindless.GetMaterialHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead)) {
                        return false;
                    }
                    if (bindless.GetMaterialGraphParamHeapBuffer().IsValid() &&
                        !graph.DeclareBuffer("DDGICapture", bindless.GetMaterialGraphParamHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead)) {
                        return false;
                    }
                    if (bindless.GetMaterialReliefHeapBuffer().IsValid() &&
                        !graph.DeclareBuffer("DDGICapture", bindless.GetMaterialReliefHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead)) {
                        return false;
                    }
                    for (nri::Descriptor* srv : bindless.CollectActiveTextureSRVs()) {
                        if (srv && !graph.DeclareRead("DDGICapture", srv)) {
                            return false;
                        }
                    }
                }
            }

            if (ClusterCuller && !ClusterCuller->DeclareConsumerReads(graph, "DDGICapture", false)) {
                return false;
            }
        }

        if (LastGIFrame) {
            LastGIFrame->IrradianceAvailable = true;
            LastGIFrame->VisibilityAvailable = true;
            LastGIFrame->SamplingEnabled = true;
            LastGIFrame->UpdatedProbeCount = DDGIPlanData.UpdateCount;
            LastGIFrame->ProbeCursor = DDGIPlanData.StartProbeCursor;
            LastGIFrame->CascadeCount = DDGIPlanData.CascadeCount;
            LastGIFrame->ProbesPerCascade = DDGIPlanData.ProbesPerCascade;
            LastGIFrame->PendingDirtyCount = DDGIPlanData.PendingDirtyCount;
            LastGIFrame->ActiveProbeCount = DDGIPlanData.ActiveProbeCount;
            LastGIFrame->RelocatedProbeCount = DDGIPlanData.RelocatedProbeCount;
            LastGIFrame->InactiveProbeCount = DDGIPlanData.InactiveProbeCount;
            LastGIFrame->AtlasBytes = DDGIPlanData.AtlasBytes;
            LastGIFrame->EffectiveBackend = DDGIPlanData.EffectiveBackend;
            LastGIFrame->Diagnostic = (DDGIPlanData.EffectiveBackend == DDGIBackendMode::RTDDGI)
                ? (DDGIPlanData.ResetSeed
                    ? "ddgi_rt_rayquery_seeded_and_sampling: multi-cascade hardware RayQuery GI active"
                    : "ddgi_rt_rayquery_active: multi-cascade hardware RayQuery GI sampling")
                : (DDGIPlanData.ResetSeed
                    ? "ddgi_experimental_seeded_and_sampling: multi-cascade toroidal capture + diffuse GI active"
                    : "ddgi_experimental_active: multi-cascade toroidal capture + diffuse GI sampling");
        }
        return true;
    }

    void SceneFrameState::ObserveMaterialGenerationOnce() {
        if (MaterialGenerationObserved || !DrawListBuilder || !ViewCtx || !TemporalSelection) return;
        MaterialGenerationObserved = true;
        DrawListBuilder->ObserveMaterialGeneration(
            DrawList, AllowCaptureTransparent, *ViewCtx, UseTAA, JitterX, JitterY, *TemporalSelection);
    }
}
