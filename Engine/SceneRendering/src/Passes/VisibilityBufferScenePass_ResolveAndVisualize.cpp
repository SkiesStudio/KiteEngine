#include "VisibilityBufferScenePassInternal.hpp"

namespace Kite::Passes {
    using namespace Kite::RHI;
    using namespace Kite::Passes::Detail;


    // -------------------------------------------------------------------------
    // BinClassifyStagePass ("VisBinClassify")
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::BinClassifyStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled) {
            return { RenderPassStatus::Disabled, "VisBinClassify: disabled" };
        }
        if (!m_Owner->m_Pass.EnsureBinnedResolveReady()) {
            return { RenderPassStatus::Disabled, "VisBinClassify: binned resolve unavailable" };
        }
        if (!m_Owner->IsValid() || !m_Owner->m_ActiveViewRes || !m_Owner->m_Binding->FrameState ||
            !m_Owner->m_Binding->DepthTextureWrapper) {
            return RenderPassResult::Failed("VisBinClassify: missing view resources or depth SRV wrapper");
        }
        return {};
    }

    void VisibilityBufferScenePass::BinClassifyStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes ||
            !m_Owner->m_Pass.HasBinnedResolvePipelines()) {
            return;
        }
        const auto& b = *m_Owner->m_Binding;
        const auto hdrRes = b.ResolveInPlace ? b.ForwardOutColor : b.ScratchResolveColor;
        const auto hdrAccess = b.ResolveInPlace ? RenderGraph::Access::ReadWrite : RenderGraph::Access::Write;
        std::vector<RenderGraph::Use> uses = {
            { b.VisBufferTarget, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { hdrRes, RHIResourceLayout::ShaderResourceStorage, hdrAccess, RenderGraph::Load::None },
            { b.ReceiverNormal, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
            { b.ReceiverMaterial, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
            { b.ReceiverMotionValidity, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
            { b.CurrCorrespondence, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None }
        };
        bool addedFallbackFloat = false;
        if (b.FrameState && (b.FrameState->UseSSR || b.FrameState->UsePlanarResolve) &&
            b.ReflectionEnvironmentTex && b.ReflectionEnvironmentTex->IsValid() && b.ReflectionEnvironmentTex->GetUAV() != nullptr &&
            b.ReflectionResponseTex && b.ReflectionResponseTex->IsValid() && b.ReflectionResponseTex->GetUAV() != nullptr) {
            uses.push_back({ b.ReflectionEnvironment, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None });
            uses.push_back({ b.ReflectionResponse, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None });
        } else if (m_Owner->m_Pass.GetFallbackFloatUAVTexture().IsValid()) {
            const auto fbRes = graph.Import("VisFallbackReflUAV", m_Owner->m_Pass.GetFallbackFloatUAVTexture().GetNative(), false);
            uses.push_back({ fbRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None });
            addedFallbackFloat = true;
        }
        if (b.GBufferRes[2] != UINT32_MAX) {
            uses.push_back({ b.GBufferRes[2], RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None });
        } else if (!addedFallbackFloat && m_Owner->m_Pass.GetFallbackFloatUAVTexture().IsValid()) {
            const auto fbRes = graph.Import("VisFallbackGBuf2UAV", m_Owner->m_Pass.GetFallbackFloatUAVTexture().GetNative(), false);
            uses.push_back({ fbRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None });
        }
        graph.AddPass(GetName(), std::move(uses));
    }

    RenderPassResult VisibilityBufferScenePass::BinClassifyStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("VisBinClassify: frame not prepared");
        }
        m_Recorder.Reset(&context);
        if (!m_Owner->m_Pass.HasBinnedResolvePipelines()) {
            m_Owner->m_BinnedResolveActive = false;
            return {};
        }
        auto& b = *m_Owner->m_Binding;
        auto& fs = *b.FrameState;
        m_Owner->m_PreparedResolveInputs = m_Owner->BuildResolveInputs(*context.Camera);

        constexpr uint32_t kDefaultBinModeFlags =
            kVisResolveBinFlagEnableWave |
            kVisResolveBinFlagBinnedDispatch |
            kVisResolveBinFlagRecordWaveStats;
        if (!m_Owner->m_Pass.PrepareBinnedResolve(m_Owner->m_PreparedResolveInputs, 0u, 0u, kDefaultBinModeFlags)) {
            return RenderPassResult::Failed("VisBinClassify: PrepareBinnedResolve failed: " + m_Owner->m_Pass.GetBinnedDiagnostic());
        }
        if (!m_Owner->m_Pass.DeclareBinClassifyReads(*context.Graph, GetName(), m_Owner->m_PreparedResolveInputs)) {
            return RenderPassResult::Failed("VisBinClassify: DeclareBinClassifyReads failed");
        }
        m_Owner->m_BinnedResolveActive = true;
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::BinClassifyStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_ActiveViewRes || !context.Commands) {
            return RenderPassResult::Failed("VisBinClassify: missing record inputs");
        }
        if (!m_Owner->m_BinnedResolveActive) {
            return {};
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisBinClassify: BeginPass failed");
        }
        if (!m_Owner->m_Pass.RecordBinClassify(*context.Commands, m_Owner->m_PreparedResolveInputs, RHIBindlessRegistry::Get())) {
            return RenderPassResult::Failed("VisBinClassify: RecordBinClassify failed: " + m_Owner->m_Pass.GetBinnedDiagnostic());
        }
        if (m_Owner->m_Binding->FrameState) {
            m_Owner->m_Binding->FrameState->DispatchCount += 4u;
        }
        return {};
    }

    void VisibilityBufferScenePass::BinClassifyStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // MaterialEvaluateStagePass ("VisMaterialEvaluate")
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::MaterialEvaluateStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled) {
            return { RenderPassStatus::Disabled, "VisMaterialEvaluate: disabled" };
        }
        if (!m_Owner->IsValid() || !m_Owner->m_Pass.IsTwoStageMaterialEvalAvailable() ||
            !m_Owner->m_ActiveViewRes || !m_Owner->m_Binding->FrameState ||
            !m_Owner->m_Binding->DepthTextureWrapper || !m_Owner->m_Binding->GBuffer[0]) {
            return RenderPassResult::Failed("VisMaterialEvaluate: missing view resources, depth, or GBuffer targets");
        }
        return {};
    }

    void VisibilityBufferScenePass::MaterialEvaluateStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes) return;
        const auto& b = *m_Owner->m_Binding;
        const auto& viewRes = *m_Owner->m_ActiveViewRes;
        const bool preserveBin = m_Owner->m_Pass.HasBinnedResolvePipelines();
        const auto recAccess = preserveBin ? RenderGraph::Access::ReadWrite : RenderGraph::Access::Write;

        std::vector<RenderGraph::Use> uses = {
            { b.VisBufferTarget, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.SceneDepth, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.GBufferRes[0], RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
            { b.GBufferRes[1], RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
            { b.GBufferRes[2], RHIResourceLayout::ShaderResourceStorage, recAccess, RenderGraph::Load::None },
            { b.GBufferRes[3], RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
            { b.ReceiverNormal, RHIResourceLayout::ShaderResourceStorage, recAccess, RenderGraph::Load::None },
            { b.ReceiverMaterial, RHIResourceLayout::ShaderResourceStorage, recAccess, RenderGraph::Load::None },
            { b.ReceiverMotionValidity, RHIResourceLayout::ShaderResourceStorage, recAccess, RenderGraph::Load::None },
            { b.CurrCorrespondence, RHIResourceLayout::ShaderResourceStorage, recAccess, RenderGraph::Load::None }
        };
        if (viewRes.HasPrevCorrespondence) {
            uses.push_back({ b.PrevCorrespondence, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
        }
        if (b.FrameState && b.FrameState->UseDecals &&
            b.DecalDBufferBaseColorRes != UINT32_MAX &&
            b.DecalDBufferNormalRes != UINT32_MAX &&
            b.DecalDBufferRoughMetalRes != UINT32_MAX) {
            uses.push_back({ b.DecalDBufferBaseColorRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
            uses.push_back({ b.DecalDBufferNormalRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
            uses.push_back({ b.DecalDBufferRoughMetalRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
        }
        if (b.DecalCorrespondenceHashRes != UINT32_MAX) {
            uses.push_back({ b.DecalCorrespondenceHashRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
        }
        graph.AddPass(GetName(), std::move(uses));
    }

    RenderPassResult VisibilityBufferScenePass::MaterialEvaluateStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("VisMaterialEvaluate: frame not prepared");
        }
        m_Recorder.Reset(&context);
        if (!m_Owner->m_BinnedResolveActive) {
            m_Owner->m_PreparedResolveInputs = m_Owner->BuildResolveInputs(*context.Camera);
        }
        if (!m_Owner->m_Pass.DeclareMaterialEvaluateReads(*context.Graph, GetName(), m_Owner->m_PreparedResolveInputs)) {
            return RenderPassResult::Failed("VisMaterialEvaluate: DeclareMaterialEvaluateReads failed");
        }
        if (m_Owner->m_BinnedResolveActive &&
            !m_Owner->m_Pass.DeclareBinnedIndirectBufferReads(*context.Graph, GetName())) {
            return RenderPassResult::Failed("VisMaterialEvaluate: DeclareBinnedIndirectBufferReads failed");
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::MaterialEvaluateStagePass::Record(const RenderPassContext& context) {
        KITE_PROFILE_SCOPE("VisMaterialEvaluate::Record");
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_ActiveViewRes || !context.Commands) {
            return RenderPassResult::Failed("VisMaterialEvaluate: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisMaterialEvaluate: BeginPass failed");
        }
        auto& b = *m_Owner->m_Binding;
        auto& viewRes = *m_Owner->m_ActiveViewRes;

        if (m_Owner->m_BinnedResolveActive) {
            if (!m_Owner->m_Pass.RecordBinnedMaterialEvaluate(*context.Commands, m_Owner->m_PreparedResolveInputs, RHIBindlessRegistry::Get())) {
                return RenderPassResult::Failed("VisMaterialEvaluate: RecordBinnedMaterialEvaluate failed: " + m_Owner->m_Pass.GetBinnedDiagnostic());
            }
            if (b.FrameState) {
                b.FrameState->DispatchCount += kVisBinTotalDispatchSlots;
            }
            m_Owner->m_LastUsedBinnedResolve = true;
        } else {
            if (!m_Owner->m_Pass.RecordMaterialEvaluate(*context.Commands, m_Owner->m_PreparedResolveInputs, RHIBindlessRegistry::Get())) {
                return RenderPassResult::Failed("VisMaterialEvaluate: RecordMaterialEvaluate failed: " + m_Owner->m_Pass.GetDiagnostic());
            }
            if (b.FrameState) {
                b.FrameState->DispatchCount += 1u;
            }
            m_Owner->m_LastUsedBinnedResolve = false;
        }

        const uint32_t currSlot = viewRes.CorrespondenceSlot & 1u;
        m_Owner->m_LastVisBufferTex = &viewRes.VisBuffer;
        m_Owner->m_LastRecNormalTex = &viewRes.ReceiverNormal;
        m_Owner->m_LastRecMatTex = &viewRes.ReceiverMaterial;
        m_Owner->m_LastRecMotionTex = &viewRes.ReceiverMotionValidity;
        m_Owner->m_LastCorrTex = &viewRes.Correspondence[currSlot];

        viewRes.PrevViewProj = b.ViewProjectionZO;
        viewRes.HasPrevViewProj = true;
        viewRes.PrevUnjitteredViewProj = b.UnjitteredViewProjectionZO;
        viewRes.HasPrevUnjitteredViewProj = true;
        viewRes.PrevViewOriginD = b.ViewOriginD;
        viewRes.HasPrevViewOrigin = true;
        viewRes.HasPrevCorrespondence = true;
        viewRes.CorrespondenceSlot = currSlot ^ 1u;
        viewRes.ActiveRouteEpoch += 1u;
        if ((m_Owner->m_DeclaredCullMask != 0u || m_Owner->m_DeclaredWPOMask != 0u || m_Owner->m_DeclaredDeformedCullMask != 0u) &&
            m_Owner->m_HasEligibleDraws) {
            viewRes.OcclusionHiZ.PromoteCurrentToHistory(b.ViewProjectionZO, b.ViewKey, viewRes.HiZTargetGeneration);
        }
        return {};
    }

    void VisibilityBufferScenePass::MaterialEvaluateStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    namespace {

        uint32_t ComputeDeferredTileFeatureFlags(const SceneFrameState& fs,
                                                 const VisResolveDispatchInputs& in) {
            bool forceExtended = false;
            bool checkInstanceChannels = false;

            if (fs.Lighting.RectCount > 0u || (fs.World && !fs.World->RectLights.empty())) {
                forceExtended = true;
            }

            auto inspectChannel = [&](uint32_t mask) {
                if (mask == 0u) {
                    forceExtended = true;
                } else if (mask != 0xFFFFFFFFu) {
                    checkInstanceChannels = true;
                }
            };

            if (fs.Lighting.Sun.CookieBindlessIndex != 0u) {
                forceExtended = true;
            }
            inspectChannel(fs.Lighting.Sun.LightChannelMask);

            const uint32_t pointCount = std::min<uint32_t>(fs.Lighting.PointCount, static_cast<uint32_t>(fs.Lighting.PointLights.size()));
            for (uint32_t i = 0u; i < pointCount; ++i) {
                const auto& pl = fs.Lighting.PointLights[i];
                if (pl.IESBindlessIndex != 0u || pl.CookieBindlessIndex != 0u) {
                    forceExtended = true;
                }
                inspectChannel(pl.LightChannelMask);
            }

            const uint32_t spotCount = std::min<uint32_t>(fs.Lighting.SpotCount, static_cast<uint32_t>(fs.Lighting.SpotLights.size()));
            for (uint32_t i = 0u; i < spotCount; ++i) {
                const auto& sl = fs.Lighting.SpotLights[i];
                if (sl.IESBindlessIndex != 0u || sl.CookieBindlessIndex != 0u) {
                    forceExtended = true;
                }
                inspectChannel(sl.LightChannelMask);
            }

            const uint32_t rectCount = std::min<uint32_t>(fs.Lighting.RectCount, static_cast<uint32_t>(fs.Lighting.RectLights.size()));
            for (uint32_t i = 0u; i < rectCount; ++i) {
                const auto& rl = fs.Lighting.RectLights[i];
                if (rl.CookieBindlessIndex != 0u) {
                    forceExtended = true;
                }
                inspectChannel(rl.LightChannelMask);
            }

            if (fs.World) {
                if (fs.World->DirectionalLight) {
                    if (!fs.World->DirectionalLight->CookieTexturePath.empty()) {
                        forceExtended = true;
                    }
                    inspectChannel(fs.World->DirectionalLight->LightChannelMask);
                }
                for (const auto& dl : fs.World->AdditionalDirectionalLights) {
                    if (!dl.CookieTexturePath.empty()) {
                        forceExtended = true;
                    }
                    inspectChannel(dl.LightChannelMask);
                }
                for (const auto& pl : fs.World->PointLights) {
                    if (pl.IESBindlessIndex != 0u || !pl.IESProfilePath.empty()) {
                        forceExtended = true;
                    }
                    inspectChannel(pl.LightChannelMask);
                }
                for (const auto& sl : fs.World->SpotLights) {
                    if (sl.IESBindlessIndex != 0u || sl.CookieBindlessIndex != 0u ||
                        !sl.IESProfilePath.empty() || !sl.CookieTexturePath.empty()) {
                        forceExtended = true;
                    }
                    inspectChannel(sl.LightChannelMask);
                }
                for (const auto& rl : fs.World->RectLights) {
                    inspectChannel(rl.LightChannelMask);
                }
                if (!forceExtended && !checkInstanceChannels) {
                    for (const auto& inst : fs.World->Meshes) {
                        if (inst.LightChannelMask != 0xFFFFFFFFu) {
                            checkInstanceChannels = true;
                            break;
                        }
                    }
                }
            }

            if (fs.UseDDGI && in.DDGIIrradianceSRV != nullptr && in.DDGIDistanceSRV != nullptr) {
                forceExtended = true;
            }
            if (fs.EnvCoordinator && fs.EnvCoordinator->HasActiveReflectionProbe()) {
                for (uint32_t i = 0u; i < 4u; ++i) {
                    if (in.ReflectionProbeCubeSRVs[i] != nullptr || in.ReflectionProbeOctSRVs[i] != nullptr) {
                        forceExtended = true;
                        break;
                    }
                }
            }

            uint32_t flags = 0u;
            if (forceExtended) {
                flags |= kVisDeferredClassifyFlagForceExtendedGlobal;
            }
            if (checkInstanceChannels) {
                flags |= kVisDeferredClassifyFlagCheckInstanceChannels;
            }
            return flags;
        }

    } // namespace

    // -------------------------------------------------------------------------
    // DeferredTileClassifyStagePass ("VisDeferredTileClassify")
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::DeferredTileClassifyStagePass::Configure(const RenderPassContext&) {
        m_Owner->m_DeferredTileBinningActive = false;
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled) {
            return { RenderPassStatus::Disabled, "VisDeferredTileClassify: disabled" };
        }
        const auto* fs = m_Owner->m_Binding->FrameState;
        const bool enabledBySetting = fs && fs->Settings && fs->Settings->EnableDeferredLightingTileBinning;
        if (!enabledBySetting || !m_Owner->m_Pass.IsDeferredTileBinningAvailable()) {
            return { RenderPassStatus::Disabled, "VisDeferredTileClassify: tile binning disabled or unavailable" };
        }
        if (!m_Owner->IsValid() || !m_Owner->m_Pass.IsTwoStageResolveAvailable() ||
            !m_Owner->m_ActiveViewRes || !fs || !m_Owner->m_Binding->GBuffer[2]) {
            return RenderPassResult::Failed("VisDeferredTileClassify: missing view resources or GBuffer2");
        }
        return {};
    }

    void VisibilityBufferScenePass::DeferredTileClassifyStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes ||
            !m_Owner->m_Pass.IsDeferredTileBinningAvailable()) {
            return;
        }
        const auto& b = *m_Owner->m_Binding;
        if (!b.FrameState || !b.FrameState->Settings || !b.FrameState->Settings->EnableDeferredLightingTileBinning) {
            return;
        }
        const auto hdrRes = b.ResolveInPlace ? b.ForwardOutColor : b.ScratchResolveColor;
        std::vector<RenderGraph::Use> uses = {
            { b.VisBufferTarget, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.GBufferRes[2], RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { hdrRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None }
        };
        if (b.FrameState && (b.FrameState->UseSSR || b.FrameState->UsePlanarResolve) &&
            b.ReflectionEnvironmentTex && b.ReflectionEnvironmentTex->IsValid() && b.ReflectionEnvironmentTex->GetUAV() != nullptr &&
            b.ReflectionResponseTex && b.ReflectionResponseTex->IsValid() && b.ReflectionResponseTex->GetUAV() != nullptr) {
            uses.push_back({ b.ReflectionEnvironment, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None });
            uses.push_back({ b.ReflectionResponse, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None });
        } else if (m_Owner->m_Pass.GetFallbackFloatUAVTexture().IsValid()) {
            const auto fbRes = graph.Import("VisFallbackReflUAV", m_Owner->m_Pass.GetFallbackFloatUAVTexture().GetNative(), false);
            uses.push_back({ fbRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None });
        }
        graph.AddPass(GetName(), std::move(uses));
    }

    RenderPassResult VisibilityBufferScenePass::DeferredTileClassifyStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            !m_Owner->m_ActiveViewRes || !m_Owner->m_FramePrepared || !m_Owner->m_Binding->FrameState) {
            return RenderPassResult::Failed("VisDeferredTileClassify: frame not prepared");
        }
        m_Recorder.Reset(&context);
        const auto& fs = *m_Owner->m_Binding->FrameState;
        const uint32_t featureFlags = ComputeDeferredTileFeatureFlags(fs, m_Owner->m_PreparedResolveInputs);
        const uint32_t capOverride = fs.Settings ? fs.Settings->DeferredLightingTileCapacityOverride : 0u;
        if (!m_Owner->m_Pass.PrepareDeferredTileBinning(m_Owner->m_PreparedResolveInputs, featureFlags, capOverride)) {
            return RenderPassResult::Failed("VisDeferredTileClassify: PrepareDeferredTileBinning failed: " +
                                            m_Owner->m_Pass.GetDeferredBinningDiagnostic());
        }
        if (!m_Owner->m_Pass.DeclareDeferredTileClassifyReads(*context.Graph, GetName(), m_Owner->m_PreparedResolveInputs)) {
            return RenderPassResult::Failed("VisDeferredTileClassify: DeclareDeferredTileClassifyReads failed");
        }
        m_Owner->m_DeferredTileBinningActive = true;
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::DeferredTileClassifyStagePass::Record(const RenderPassContext& context) {
        KITE_PROFILE_SCOPE("VisDeferredTileClassify::Record");
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_ActiveViewRes || !context.Commands) {
            return RenderPassResult::Failed("VisDeferredTileClassify: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisDeferredTileClassify: BeginPass failed");
        }
        if (!m_Owner->m_Pass.RecordDeferredTileClassify(*context.Commands, m_Owner->m_PreparedResolveInputs)) {
            return RenderPassResult::Failed("VisDeferredTileClassify: RecordDeferredTileClassify failed: " +
                                            m_Owner->m_Pass.GetDeferredBinningDiagnostic());
        }
        if (m_Owner->m_Binding->FrameState) {
            m_Owner->m_Binding->FrameState->DispatchCount += 3u;
        }
        return {};
    }

    void VisibilityBufferScenePass::DeferredTileClassifyStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // DeferredLightingStagePass ("VisDeferredLighting")
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::DeferredLightingStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled) {
            m_Owner->m_LastUsedDeferredTileBinning = false;
            return { RenderPassStatus::Disabled, "VisDeferredLighting: disabled" };
        }
        if (!m_Owner->IsValid() || !m_Owner->m_Pass.IsTwoStageResolveAvailable() ||
            !m_Owner->m_ActiveViewRes || !m_Owner->m_Binding->FrameState ||
            !m_Owner->m_Binding->DepthTextureWrapper || !m_Owner->m_Binding->GBuffer[0]) {
            return RenderPassResult::Failed("VisDeferredLighting: missing view resources, depth, or GBuffer targets");
        }
        return {};
    }

    void VisibilityBufferScenePass::DeferredLightingStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes) return;
        const auto& b = *m_Owner->m_Binding;
        const bool preserveBin = m_Owner->m_Pass.HasBinnedResolvePipelines() ||
                                 (m_Owner->m_Pass.IsDeferredTileBinningAvailable() &&
                                  b.FrameState && b.FrameState->Settings &&
                                  b.FrameState->Settings->EnableDeferredLightingTileBinning);
        const auto hdrAccess = (b.ResolveInPlace || preserveBin) ? RenderGraph::Access::ReadWrite : RenderGraph::Access::Write;
        const auto hdrRes = b.ResolveInPlace ? b.ForwardOutColor : b.ScratchResolveColor;
        std::vector<RenderGraph::Use> uses = {
            { b.VisBufferTarget, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.GBufferRes[0], RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.GBufferRes[1], RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.GBufferRes[2], RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.GBufferRes[3], RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.SceneDepth, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { hdrRes, RHIResourceLayout::ShaderResourceStorage, hdrAccess, RenderGraph::Load::None }
        };
        if (b.FrameState && (b.FrameState->UseSSR || b.FrameState->UsePlanarResolve) &&
            b.ReflectionEnvironmentTex && b.ReflectionEnvironmentTex->IsValid() && b.ReflectionEnvironmentTex->GetUAV() != nullptr &&
            b.ReflectionResponseTex && b.ReflectionResponseTex->IsValid() && b.ReflectionResponseTex->GetUAV() != nullptr) {
            uses.push_back({ b.ReflectionEnvironment, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None });
            uses.push_back({ b.ReflectionResponse, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None });
        } else if (m_Owner->m_Pass.GetFallbackFloatUAVTexture().IsValid()) {
            const auto fbRes = graph.Import("VisFallbackReflUAV", m_Owner->m_Pass.GetFallbackFloatUAVTexture().GetNative(), false);
            uses.push_back({ fbRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None });
        }
        if (b.FrameState && b.FrameState->UseVSM && b.FrameState->ActiveVSMManager && b.FrameState->ActiveVSMManager->IsInitialized()) {
            const auto& vsmTex = b.FrameState->ActiveVSMManager->GetPhysicalPagePoolTexture();
            if (vsmTex.IsValid()) {
                const auto vsmRes = graph.Import("VSMPhysicalPagePool", vsmTex.GetNative(), true);
                uses.push_back({ vsmRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
            }
        }
        if (b.FrameState && b.FrameState->Atmosphere && b.FrameState->Atmosphere->UsePhysicalAtmosphere) {
            if (b.FrameState->Atmosphere->PublishedDynamicIBLIrradRes != UINT32_MAX) {
                uses.push_back({ b.FrameState->Atmosphere->PublishedDynamicIBLIrradRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
            }
            if (b.FrameState->Atmosphere->PublishedDynamicIBLPrefilterRes != UINT32_MAX) {
                uses.push_back({ b.FrameState->Atmosphere->PublishedDynamicIBLPrefilterRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
            }
        }
        if (b.FrameState && b.FrameState->Atmosphere && b.FrameState->Atmosphere->UseCloudShadows &&
            b.FrameState->Atmosphere->CloudShadowMapRes != UINT32_MAX) {
            uses.push_back({ b.FrameState->Atmosphere->CloudShadowMapRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
        }
        if (b.FrameState && b.FrameState->UseRTShadows && b.FrameState->RTShadowMaskRes != UINT32_MAX) {
            uses.push_back({ b.FrameState->RTShadowMaskRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
        }
        graph.AddPass(GetName(), std::move(uses));
    }

    RenderPassResult VisibilityBufferScenePass::DeferredLightingStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("VisDeferredLighting: frame not prepared");
        }
        m_Recorder.Reset(&context);
        auto& fs = *m_Owner->m_Binding->FrameState;
        if (!m_Owner->m_Pass.DeclareDeferredLightingReads(*context.Graph, GetName(), m_Owner->m_PreparedResolveInputs)) {
            return RenderPassResult::Failed("VisDeferredLighting: DeclareDeferredLightingReads failed");
        }
        if (m_Owner->m_DeferredTileBinningActive &&
            !m_Owner->m_Pass.DeclareDeferredBinnedIndirectReads(*context.Graph, GetName())) {
            return RenderPassResult::Failed("VisDeferredLighting: DeclareDeferredBinnedIndirectReads failed");
        }
        if (fs.ClusterCuller && !fs.ClusterCuller->DeclareConsumerReads(*context.Graph, GetName(), fs.UseClusteredLighting)) {
            return RenderPassResult::Failed("VisDeferredLighting: DeclareConsumerReads on ClusterLightCuller failed");
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::DeferredLightingStagePass::Record(const RenderPassContext& context) {
        KITE_PROFILE_SCOPE("VisDeferredLighting::Record");
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_ActiveViewRes || !context.Commands) {
            return RenderPassResult::Failed("VisDeferredLighting: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisDeferredLighting: BeginPass failed");
        }
        if (m_Owner->m_DeferredTileBinningActive) {
            if (!m_Owner->m_Pass.RecordBinnedDeferredLighting(*context.Commands, m_Owner->m_PreparedResolveInputs)) {
                return RenderPassResult::Failed("VisDeferredLighting: RecordBinnedDeferredLighting failed: " +
                                                m_Owner->m_Pass.GetDiagnostic());
            }
            if (m_Owner->m_Binding->FrameState) {
                m_Owner->m_Binding->FrameState->DispatchCount += 2u;
            }
            m_Owner->m_LastUsedDeferredTileBinning = true;
        } else {
            if (!m_Owner->m_Pass.RecordDeferredLighting(*context.Commands, m_Owner->m_PreparedResolveInputs)) {
                return RenderPassResult::Failed("VisDeferredLighting: RecordDeferredLighting failed: " +
                                                m_Owner->m_Pass.GetDiagnostic());
            }
            if (m_Owner->m_Binding->FrameState) {
                m_Owner->m_Binding->FrameState->DispatchCount += 1u;
            }
            m_Owner->m_LastUsedDeferredTileBinning = false;
        }
        return {};
    }

    void VisibilityBufferScenePass::DeferredLightingStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // CompositeStagePass ("VisBufferComposite")
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::CompositeStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || m_Owner->m_Binding->ResolveInPlace) {
            return { RenderPassStatus::Disabled, "VisBufferComposite: not needed" };
        }
        if (!m_Owner->m_CompositeReady || !m_Owner->m_ActiveViewRes || !m_Owner->m_Binding->ForwardOutRTV) {
            return RenderPassResult::Failed("VisBufferComposite: missing composite targets");
        }
        return {};
    }

    void VisibilityBufferScenePass::CompositeStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || m_Owner->m_Binding->ResolveInPlace) return;
        const auto& b = *m_Owner->m_Binding;
        graph.AddPass(GetName(), {
            { b.ScratchResolveColor, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.ForwardOutColor, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Load }
        });
    }

    RenderPassResult VisibilityBufferScenePass::CompositeStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_ActiveViewRes) {
            return RenderPassResult::Failed("VisBufferComposite: missing binding");
        }
        m_Recorder.Reset(&context);
        if (!m_Owner->m_CompositeRing.EnsureIdleSlot(true)) {
            return RenderPassResult::Failed("VisBufferComposite: descriptor ring exhausted");
        }
        m_Owner->m_CompositeSlot = m_Owner->m_CompositeRing.GetActiveSlotIndex();
        auto* pool = m_Owner->m_CompositeRing.GetActivePool();
        auto* set = m_Owner->m_CompositeSets[m_Owner->m_CompositeSlot];
        if (!pool || !set || !pool->UpdateTexture(set, 0u, 0u, m_Owner->m_ActiveViewRes->ResolveColor.GetSRV()) ||
            !context.Graph->DeclareRead(GetName(), set)) {
            return RenderPassResult::Failed("VisBufferComposite: descriptor set update/declare failed");
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::CompositeStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !context.Commands) {
            return RenderPassResult::Failed("VisBufferComposite: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisBufferComposite: BeginPass failed");
        }
        const auto& b = *m_Owner->m_Binding;
        nri::Pipeline* pso = m_Owner->GetOrCreateCompositePipeline(b.SceneTargetFormat);
        if (!pso) {
            return RenderPassResult::Failed("VisBufferComposite: PSO creation failed");
        }
        nri::AttachmentDesc col{};
        col.descriptor = b.ForwardOutRTV;
        col.loadOp = nri::LoadOp::LOAD;
        col.storeOp = nri::StoreOp::STORE;
        nri::RenderingDesc rd{};
        rd.colors = &col;
        rd.colorNum = 1u;

        auto& cmd = *context.Commands;
        m_Recorder.BeginRendering(rd);
        cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Owner->m_CompositeLayout);
        cmd.SetPipeline(pso);
        m_Owner->m_CompositeRing.GetActivePool()->Bind(cmd.GetNative());
        m_Recorder.BindDescriptor(0u, m_Owner->m_CompositeSets[m_Owner->m_CompositeSlot], nri::BindPoint::GRAPHICS);
        cmd.SetViewport({ 0.0f, 0.0f, static_cast<float>(b.Width), static_cast<float>(b.Height), 0.0f, 1.0f });
        cmd.SetScissor({ 0, 0, static_cast<nri::Dim_t>(b.Width), static_cast<nri::Dim_t>(b.Height) });
        cmd.Draw(3u, 1u, 0u, 0u);
        m_Recorder.EndRendering();
        return {};
    }

    void VisibilityBufferScenePass::CompositeStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // NaniteVisualizeStagePass ("NaniteVisualize" - M26-F1.1)
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::NaniteVisualizeStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            m_Owner->m_Binding->VisualizeMode == NaniteVisualizeMode::None) {
            return { RenderPassStatus::Disabled, "NaniteVisualize: disabled" };
        }
        if (!m_Owner->IsNaniteVisualizeAvailable() || !m_Owner->m_ActiveViewRes ||
            !m_Owner->m_Binding->VisualizeTargetRTV || m_Owner->m_Binding->VisualizeTargetRes == UINT32_MAX) {
            return { RenderPassStatus::Disabled, "NaniteVisualize: unavailable or missing target" };
        }
        return {};
    }

    void VisibilityBufferScenePass::NaniteVisualizeStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            m_Owner->m_Binding->VisualizeMode == NaniteVisualizeMode::None ||
            !m_Owner->IsNaniteVisualizeAvailable() || !m_Owner->m_ActiveViewRes ||
            m_Owner->m_Binding->VisualizeTargetRes == UINT32_MAX) {
            return;
        }
        const auto& b = *m_Owner->m_Binding;
        graph.AddPass(GetName(), {
            { b.VisBufferTarget, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.SceneDepth, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.VisualizeTargetRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::ReadWrite, RenderGraph::Load::Load }
        });
    }

    RenderPassResult VisibilityBufferScenePass::NaniteVisualizeStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            !m_Owner->m_ActiveViewRes || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("NaniteVisualize: frame not prepared");
        }
        m_Recorder.Reset(&context);
        const auto& b = *m_Owner->m_Binding;
        const auto& fs = *b.FrameState;
        const auto& viewRes = *m_Owner->m_ActiveViewRes;

        NaniteVisualizeDispatchInputs in{};
        in.Mode = b.VisualizeMode;
        in.Width = b.Width;
        in.Height = b.Height;
        in.DrawRecordCount = m_Owner->m_HasEligibleDraws ? m_Owner->m_DAGSelector.GetMaxOutputClusters() : 0u;
        in.SelectedClusterCount = in.DrawRecordCount;
        in.InstanceCount = fs.InstanceSlice.InstanceCount;
        in.ArenaTotalBytes = (fs.GeometryArena && fs.GeometryArena->GetBuffer())
            ? static_cast<uint32_t>(fs.GeometryArena->GetBuffer()->GetSize()) : 0u;
        in.ShowBorders = true;
        in.LinearOutput = (b.VisualizeTargetFormat == nri::Format::RGBA16_SFLOAT ||
                           b.VisualizeTargetFormat == nri::Format::RGBA32_SFLOAT);
        in.InvViewProjection = glm::inverse(b.ViewProjectionZO);
        in.VisBuffer = &viewRes.VisBuffer;
        in.SceneDepth = b.DepthTextureWrapper;
        in.VisDrawRecords = m_Owner->m_HasEligibleDraws ? m_Owner->m_DAGSelector.GetVisDrawRecordsBuffer() : nullptr;
        in.SelectedClusters = m_Owner->m_HasEligibleDraws ? m_Owner->m_DAGSelector.GetSelectedClustersBuffer() : nullptr;
        in.GeometryArena = fs.GeometryArena ? fs.GeometryArena->GetBuffer() : nullptr;
        in.Instances = fs.InstanceSlice.Buffer;
        in.DeformedArena = fs.DeformedSkinSlice.DeformedArenaBuffer;
        in.VGPagePool = b.VGBindings.Active ? b.VGBindings.PagePool : nullptr;
        in.DeformedArenaTotalBytes = (in.DeformedArena && in.DeformedArena->IsValid())
            ? static_cast<uint32_t>(in.DeformedArena->GetSize()) : 0u;
        if (fs.UseVSM && fs.ActiveVSMManager && fs.ActiveVSMManager->IsInitialized()) {
            in.VSMPageTable = &fs.ActiveVSMManager->GetVirtualPageTableBuffer();
            in.VSMViews = &fs.ActiveVSMManager->GetActiveSlot().ViewDescUploadBuffer;
            in.VSMDirectionalViewCount = fs.ActiveVSMManager->GetTelemetry().ActiveDirectionalClipmaps;
            in.VSMTotalViewCount = static_cast<uint32_t>(fs.ActiveVSMManager->GetViews().size());
            in.VSMPageTableEntryCount = static_cast<uint32_t>(fs.ActiveVSMManager->GetCPUPageTable().size());
        }
        in.TargetColorRTVOverride = b.VisualizeTargetRTV;
        in.TargetColorFormat = b.VisualizeTargetFormat;
        m_PreparedInputs = in;

        if (!m_Owner->m_NaniteVisualizePass.BeginFrame() ||
            !m_Owner->m_NaniteVisualizePass.Prepare(m_PreparedInputs) ||
            !m_Owner->m_NaniteVisualizePass.DeclareReads(*context.Graph, GetName(), m_PreparedInputs)) {
            return RenderPassResult::Failed("NaniteVisualize: Prepare failed: " + m_Owner->m_NaniteVisualizePass.GetDiagnostic());
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::NaniteVisualizeStagePass::Record(const RenderPassContext& context) {
        KITE_PROFILE_SCOPE("NaniteVisualize::Record");
        if (!m_Owner->m_Binding.has_value() || !context.Commands) {
            return RenderPassResult::Failed("NaniteVisualize: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("NaniteVisualize: BeginPass failed");
        }
        const auto& b = *m_Owner->m_Binding;
        nri::AttachmentDesc col{};
        col.descriptor = b.VisualizeTargetRTV;
        col.loadOp = nri::LoadOp::LOAD;
        col.storeOp = nri::StoreOp::STORE;
        nri::RenderingDesc rd{};
        rd.colors = &col;
        rd.colorNum = 1u;
        m_Recorder.BeginRendering(rd);
        if (!m_Owner->m_NaniteVisualizePass.Record(*context.Commands, m_PreparedInputs, false)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("NaniteVisualize: Record failed: " + m_Owner->m_NaniteVisualizePass.GetDiagnostic());
        }
        m_Recorder.EndRendering();
        if (b.FrameState && b.FrameState->DrawCallCount) {
            *b.FrameState->DrawCallCount += 1u;
        }
        return {};
    }

    void VisibilityBufferScenePass::NaniteVisualizeStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
    }

    void VisibilityBufferScenePass::StampCompletion(RHICompletionToken token) {
        m_Pass.StampCompletion(token);
        if (m_DAGSelector.IsPrepared()) {
            m_DAGSelector.StampCompletion(token);
        }
        m_NaniteVisualizePass.StampCompletion(token);
        m_SWRasterizer.StampCompletion(token);
        for (auto& culler : m_Cullers) {
            if (culler.IsPrepared()) {
                culler.StampCompletion(token);
            }
        }
        for (auto& culler : m_WPOCullers) {
            if (culler.IsPrepared()) {
                culler.StampCompletion(token);
            }
        }
        for (auto& culler : m_DeformedCullers) {
            if (culler.IsPrepared()) {
                culler.StampCompletion(token);
            }
        }
        if (m_CompositeRing.IsValid()) {
            m_CompositeRing.StampActiveCompletion(token);
        }
        if ((!m_PendingMaterialRetirements.empty() || !m_PendingParamRetirements.empty() || !m_PendingTextureRetirements.empty()) &&
            RHIBindlessRegistry::Get().IsInitialized() &&
            RHIBindlessRegistry::Get().GetInitGeneration() == m_BindlessInitGeneration) {
            auto& reg = RHIBindlessRegistry::Get();
            for (const auto& h : m_PendingMaterialRetirements) {
                reg.UnregisterMaterialRecord(h, token);
            }
            for (const auto& h : m_PendingParamRetirements) {
                reg.FreeMaterialGraphParamBlock(h, token);
            }
            for (const auto& h : m_PendingTextureRetirements) {
                if (h.IsValid() && h.Index >= 4u) {
                    reg.UnregisterTextureDeferred(h, token);
                }
            }
        }
        m_PendingMaterialRetirements.clear();
        m_PendingParamRetirements.clear();
        m_PendingTextureRetirements.clear();
        m_ActiveGraphEvaluators.clear();
        m_Binding.reset();
        m_FramePrepared = false;
        m_HasEligibleDraws = false;
        m_SWRasterActiveForFrame = false;
        m_ProgSWRasterActiveForFrame = false;
        m_TessDiceActiveForFrame = false;
        m_BinnedResolveActive = false;
        m_DeclaredCullMask = 0u;
        m_ActiveCullMask = 0u;
        m_DeclaredWPOMask = 0u;
        m_ActiveWPOMask = 0u;
        m_DeclaredDeformedCullMask = 0u;
        m_ActiveDeformedCullMask = 0u;
        for (auto& s : m_ActiveWPOSlots) s = {};
        m_PreparedEligibleCount = 0u;
    }

} // namespace Kite::Passes
