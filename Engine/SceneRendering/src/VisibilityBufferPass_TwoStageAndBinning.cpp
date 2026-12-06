#include "VisibilityBufferPassInternal.hpp"

namespace Kite {
    using namespace Kite::Detail;


    bool VisibilityBufferPass::UpdateMatEvalBindings(SlotResources& slot,
                                                     RHI::RHIDescriptorPool& pool,
                                                     const VisResolveDispatchInputs& inputs,
                                                     RHI::RHIBindlessRegistry& bindless,
                                                     const RHI::RHIBuffer& tileListBuf,
                                                     const RHI::RHIBuffer& binTelemetryBuf) {
        if (!slot.ResolveCB.UpdateData(&inputs.ResolveConstants, sizeof(VisResolveConstants))) {
            m_Diagnostic = "VIS_MAT_EVAL: failed uploading VisResolveConstants.";
            return false;
        }
        auto white = RHI::RHIMaterial::GetDefaultWhiteTexture();
        auto black = RHI::RHIMaterial::GetDefaultBlackTexture();
        auto transparentBlack = RHI::RHIMaterial::GetDefaultTransparentBlackTexture();
        auto pref = inputs.PrefilterSRV ? inputs.PrefilterSRV : RHI::RHIMaterial::GetDefaultPrefilterCubemap()->GetSRV();
        const auto& recBuf = inputs.DrawRecords ? *inputs.DrawRecords : slot.DrawRecordsBuffer;

        const std::array<nri::Descriptor*, 8> space2UAVs = {
            (inputs.GBuffer[0] && inputs.GBuffer[0]->IsValid()) ? inputs.GBuffer[0]->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.GBuffer[1] && inputs.GBuffer[1]->IsValid()) ? inputs.GBuffer[1]->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.GBuffer[2] && inputs.GBuffer[2]->IsValid()) ? inputs.GBuffer[2]->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.GBuffer[3] && inputs.GBuffer[3]->IsValid()) ? inputs.GBuffer[3]->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReceiverNormal && inputs.OutReceiverNormal->IsValid()) ? inputs.OutReceiverNormal->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReceiverMaterial && inputs.OutReceiverMaterial->IsValid()) ? inputs.OutReceiverMaterial->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReceiverMotionValidity && inputs.OutReceiverMotionValidity->IsValid()) ? inputs.OutReceiverMotionValidity->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutCorrespondenceID && inputs.OutCorrespondenceID->IsValid()) ? inputs.OutCorrespondenceID->GetUAV() : m_FallbackUIntUAV.GetUAV()
        };
        const std::array<nri::Descriptor*, 1> space2UAVBufs = { slot.WaveTelemetryBuffer.GetUAV() };
        const std::array<nri::Descriptor*, 16> space4SRVs = {
            white->GetSRV(), white->GetSRV(),
            pref, pref, pref, pref,
            white->GetSRV(),
            white->GetSRV(), white->GetSRV(),
            black->GetSRV(), black->GetSRV(), black->GetSRV(), black->GetSRV(),
            inputs.DecalDBufferBaseColorSRV ? inputs.DecalDBufferBaseColorSRV : transparentBlack->GetSRV(),
            inputs.DecalDBufferNormalSRV ? inputs.DecalDBufferNormalSRV : transparentBlack->GetSRV(),
            inputs.DecalDBufferRoughMetalSRV ? inputs.DecalDBufferRoughMetalSRV : transparentBlack->GetSRV()
        };
        const std::array<nri::Descriptor*, 3> space8TexSRVs = {
            inputs.VisBuffer->GetSRV(),
            inputs.SceneDepth->GetSRV(),
            (inputs.PrevCorrespondence && inputs.PrevCorrespondence->IsValid()) ? inputs.PrevCorrespondence->GetSRV() : m_FallbackUIntSRV.GetSRV()
        };
        const std::array<nri::Descriptor*, 5> space8BufSRVs = {
            inputs.GeometryArena->GetSRV(),
            inputs.Instances->GetSRV(),
            recBuf.GetSRV(),
            tileListBuf.GetSRV(),
            binTelemetryBuf.GetSRV()
        };
        const std::array<nri::Descriptor*, 1> space8DecCorrSRVs = {
            (inputs.DecalCorrespondenceHash && inputs.DecalCorrespondenceHash->IsValid()) ? inputs.DecalCorrespondenceHash->GetSRV() : m_FallbackUIntSRV.GetSRV()
        };
        const std::array<nri::Descriptor*, 3> space8DeformSRVs = {
            (inputs.DeformedArena && inputs.DeformedArena->IsValid()) ? inputs.DeformedArena->GetSRV() : inputs.GeometryArena->GetSRV(),
            (inputs.VGPagePool && inputs.VGPagePool->IsValid()) ? inputs.VGPagePool->GetSRV() : inputs.GeometryArena->GetSRV(),
            (inputs.FoliageMeta && inputs.FoliageMeta->IsValid()) ? inputs.FoliageMeta->GetSRV() : m_FallbackFoliageMetaBuf.GetSRV()
        };

        if (!pool.UpdateTextureRange(slot.MatEvalSpace2Set, 0u, 0u, space2UAVs) ||
            !pool.UpdateBufferRange(slot.MatEvalSpace2Set, 1u, 0u, space2UAVBufs) ||
            !pool.UpdateTextureRange(slot.MatEvalSpace4Set, 0u, 0u, space4SRVs) ||
            !pool.UpdateTextureRange(slot.MatEvalSpace8Set, 0u, 0u, space8TexSRVs) ||
            !pool.UpdateBufferRange(slot.MatEvalSpace8Set, 1u, 0u, space8BufSRVs) ||
            !pool.UpdateTextureRange(slot.MatEvalSpace8Set, 2u, 0u, space8DecCorrSRVs) ||
            !pool.UpdateBufferRange(slot.MatEvalSpace8Set, 3u, 0u, space8DeformSRVs) ||
            !bindless.PopulateSpace9DescriptorSet(pool, slot.MatEvalSpace9Set)) {
            m_Diagnostic = "VIS_MAT_EVAL: failed updating descriptor sets.";
            return false;
        }
        return true;
    }

    void VisibilityBufferPass::BindMatEvalState(RHI::RHICommandBuffer& commands,
                                                const SlotResources& slot,
                                                RHI::RHIDescriptorPool& pool,
                                                const VisResolveDispatchInputs& inputs) {
        commands.KeepAlive(slot.WaveTelemetryBuffer.AcquireLease());
        if (inputs.DeformedArena && inputs.DeformedArena->IsValid()) {
            commands.KeepAlive(inputs.DeformedArena->AcquireLease());
        }
        if (inputs.VGPagePool && inputs.VGPagePool->IsValid()) {
            commands.KeepAlive(inputs.VGPagePool->AcquireLease());
        }
        if (inputs.FoliageMeta && inputs.FoliageMeta->IsValid()) {
            commands.KeepAlive(inputs.FoliageMeta->AcquireLease());
        } else {
            commands.KeepAlive(m_FallbackFoliageMetaBuf.AcquireLease());
        }
        commands.KeepAlive(slot.ResolveCB.AcquireLease());
        if (!inputs.WindCBV) {
            commands.KeepAlive(slot.WindCB.AcquireLease());
        }
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_MatEvalLayout);
        pool.Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.MatEvalSpace2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.MatEvalSpace4Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 2u, slot.MatEvalSpace8Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 3u, slot.MatEvalSpace9Set, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(0u, slot.ResolveCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(1u, inputs.SceneCBV ? inputs.SceneCBV : m_FallbackSceneCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(2u, inputs.WindCBV ? inputs.WindCBV : slot.WindCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
    }

    bool VisibilityBufferPass::RecordMaterialEvaluate(RHI::RHICommandBuffer& commands,
                                                      const VisResolveDispatchInputs& inputs,
                                                      RHI::RHIBindlessRegistry& bindless) {
        if (!IsTwoStageMaterialEvalAvailable() || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) return false;
        if (!m_PreparedFrame && !BeginFrame()) return false;
        if (!inputs.VisBuffer || !inputs.SceneDepth || !inputs.GeometryArena ||
            !inputs.Instances || !inputs.GBuffer[0] || !inputs.GBuffer[1] || !inputs.GBuffer[2] || !inputs.GBuffer[3] ||
            !bindless.IsInitialized()) {
            m_Diagnostic = "VIS_MAT_EVAL: missing required GBuffer or scene input.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        const bool hasWaveOps = RHI::RHIDevice::Get().GetCapabilities().SupportsWaveOpsCompute;
        uint32_t modeFlags = inputs.HasBinModeFlagsOverride
            ? inputs.BinModeFlagsOverride
            : (hasWaveOps ? kVisResolveBinFlagEnableWave : 0u);
        modeFlags &= ~kVisResolveBinFlagBinnedDispatch;
        if (!hasWaveOps) {
            modeFlags &= ~kVisResolveBinFlagEnableWave;
        }

        if ((modeFlags & kVisResolveBinFlagRecordWaveStats) != 0u) {
            if (!EnsureWaveClearInitialized()) return false;
            const std::array<nri::Descriptor*, 1> waveClearUAVs = { slot.WaveTelemetryBuffer.GetUAV() };
            if (!pool->UpdateBufferRange(slot.WaveClearSpace2Set, 0u, 0u, waveClearUAVs)) {
                return false;
            }
            commands.KeepAlive(slot.WaveTelemetryBuffer.AcquireLease());
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_WaveClearLayout);
            pool->Bind(commands.GetNative());
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.WaveClearSpace2Set, nri::BindPoint::COMPUTE);
            commands.SetPipeline(m_WaveClearPSO);
            commands.Dispatch(1u, 1u, 1u);
            commands.TransitionBuffer(slot.WaveTelemetryBuffer.GetNative(),
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader,
                                      RHI::RHIPipelineStage::ComputeShader);
        }

        if (!UpdateMatEvalBindings(slot, *pool, inputs, bindless, m_FallbackZeroUIntBuf, m_FallbackZeroUIntBuf)) {
            return false;
        }
        BindMatEvalState(commands, slot, *pool, inputs);
        commands.SetPipeline(m_MatEvalPSO);

        VisResolveBinPushConstants push{};
        push.FamilySlot = kVisBinGenericSlot;
        push.TileListOffset = 0u;
        push.ModeFlags = modeFlags;
        push.TileCapacity = 0u;
        commands.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);

        const uint32_t w = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.x));
        const uint32_t h = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.y));
        const uint32_t tilesX = (w + kVisBinTileSize - 1u) / kVisBinTileSize;
        const uint32_t tilesY = (h + kVisBinTileSize - 1u) / kVisBinTileSize;
        commands.Dispatch(tilesX, tilesY, 1u);

        for (const auto& mg : inputs.MaterialGraphDispatches) {
            if (!mg.Pipeline || mg.LayoutHash32 == 0u) continue;
            commands.KeepAlive(mg.PipelineLease);
            commands.SetPipeline(mg.Pipeline);
            VisResolveBinPushConstants mgPush = push;
            mgPush.FamilySlot = mg.LayoutHash32;
            mgPush.ModeFlags = modeFlags & ~kVisResolveBinFlagRecordWaveStats;
            commands.SetRootConstants(0u, &mgPush, sizeof(mgPush), nri::BindPoint::COMPUTE);
            commands.Dispatch(tilesX, tilesY, 1u);
        }
        return true;
    }

    bool VisibilityBufferPass::DeclareDeferredLightingReads(RenderGraph& graph,
                                                            std::string_view passName,
                                                            const VisResolveDispatchInputs& inputs,
                                                            const RHI::RHIBuffer* clusterHeaderBuf,
                                                            const RHI::RHIBuffer* clusterGridBuf,
                                                            const RHI::RHIBuffer* clusterIndicesBuf,
                                                            const RHI::RHIBuffer* clusterLightsBuf) const {
        if (!IsTwoStageResolveAvailable() || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        bool ok = graph.RequirePassFeatures(passName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::VisibilityResolve)) &&
                  graph.DeclareBuffer(passName, slot.DeferredLightCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer) &&
                  graph.DeclareBuffer(passName, m_FallbackZeroUIntBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);

        auto white = RHI::RHIMaterial::GetDefaultWhiteTexture();
        auto black = RHI::RHIMaterial::GetDefaultBlackTexture();
        auto transparentBlack = RHI::RHIMaterial::GetDefaultTransparentBlackTexture();
        auto irr = inputs.IrradianceSRV ? inputs.IrradianceSRV : RHI::RHIMaterial::GetDefaultIrradianceCubemap()->GetSRV();
        auto pref = inputs.PrefilterSRV ? inputs.PrefilterSRV : RHI::RHIMaterial::GetDefaultPrefilterCubemap()->GetSRV();
        auto lut = inputs.BRDFLUTSRV ? inputs.BRDFLUTSRV : RHI::RHIMaterial::GetDefaultBRDFLUT()->GetSRV();
        auto casDepth = inputs.CascadeDepthSRV ? inputs.CascadeDepthSRV : m_FallbackDepthSRV.GetSRV();
        auto locDepth = inputs.LocalShadowDepthSRV ? inputs.LocalShadowDepthSRV : m_FallbackDepthSRV.GetSRV();
        auto froxel = RHI::RHIMaterial::GetDefaultEmptyFroxelVolumeTexture()->GetSRV();
        auto ltc = inputs.AreaLightLTCSRV ? inputs.AreaLightLTCSRV : white->GetSRV();
        auto gtaoSRV = inputs.ForwardOcclusionSRV ? inputs.ForwardOcclusionSRV : white->GetSRV();
        auto gtaoDepthSRV = inputs.ForwardOcclusionDepthSRV ? inputs.ForwardOcclusionDepthSRV : white->GetSRV();
        auto probe0 = inputs.ReflectionProbeCubeSRVs[0] ? inputs.ReflectionProbeCubeSRVs[0] : pref;
        auto probe1 = inputs.ReflectionProbeCubeSRVs[1] ? inputs.ReflectionProbeCubeSRVs[1] : pref;
        auto probe2 = inputs.ReflectionProbeCubeSRVs[2] ? inputs.ReflectionProbeCubeSRVs[2] : pref;
        auto probe3 = inputs.ReflectionProbeCubeSRVs[3] ? inputs.ReflectionProbeCubeSRVs[3] : pref;
        auto oct0 = inputs.ReflectionProbeOctSRVs[0] ? inputs.ReflectionProbeOctSRVs[0] : black->GetSRV();
        auto oct1 = inputs.ReflectionProbeOctSRVs[1] ? inputs.ReflectionProbeOctSRVs[1] : black->GetSRV();
        auto oct2 = inputs.ReflectionProbeOctSRVs[2] ? inputs.ReflectionProbeOctSRVs[2] : black->GetSRV();
        auto oct3 = inputs.ReflectionProbeOctSRVs[3] ? inputs.ReflectionProbeOctSRVs[3] : black->GetSRV();
        auto ddgiIrrad = inputs.DDGIIrradianceSRV ? inputs.DDGIIrradianceSRV : white->GetSRV();
        auto ddgiDist = inputs.DDGIDistanceSRV ? inputs.DDGIDistanceSRV : white->GetSRV();
        auto cloudShadow = inputs.CloudShadowSRV ? inputs.CloudShadowSRV : white->GetSRV();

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
            gtaoSRV, gtaoDepthSRV,
            probe0, probe1, probe2, probe3,
            ltc, ddgiIrrad, ddgiDist,
            oct0, oct1, oct2, oct3,
            transparentBlack->GetSRV(),
            froxel,
            cloudShadow
        };
        for (const nri::Descriptor* d : readDescs) {
            if (d) ok = ok && graph.DeclareRead(passName, d);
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
        const bool hasLiveVSM = inputs.UseVSM && inputs.VSMPhysicalPages && inputs.VSMPhysicalPages->IsValid() &&
                                inputs.VSMPageTable && inputs.VSMPageTable->IsValid() &&
                                inputs.VSMViewDescs && inputs.VSMViewDescs->IsValid() &&
                                inputs.VSMReceiverCBV != nullptr;
        if (hasLiveVSM) {
            ok = ok && graph.DeclareRead(passName, inputs.VSMReceiverCBV);
            ok = ok && graph.DeclareRead(passName, inputs.VSMPhysicalPages->GetSRV());
            ok = ok && graph.DeclareBuffer(passName, inputs.VSMPageTable->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            ok = ok && graph.DeclareBuffer(passName, inputs.VSMViewDescs->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        } else {
            ok = ok && graph.DeclareRead(passName, m_FallbackVSMCB.GetCBV());
            ok = ok && graph.DeclareRead(passName, m_FallbackUIntSRV.GetSRV());
        }
        ok = ok && graph.DeclareBuffer(passName, m_FallbackZeroUIntBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        if (inputs.VisBuffer && inputs.VisBuffer->IsValid()) {
            ok = ok && graph.DeclareRead(passName, inputs.VisBuffer->GetSRV());
        } else {
            ok = ok && graph.DeclareRead(passName, m_FallbackUIntSRV.GetSRV());
        }
        if (inputs.Instances && inputs.Instances->IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, inputs.Instances->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        const auto& recBuf = inputs.DrawRecords ? *inputs.DrawRecords : slot.DrawRecordsBuffer;
        if (recBuf.IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, recBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (bindless.IsInitialized()) {
            if (bindless.GetMaterialHeapBuffer().IsValid()) {
                ok = ok && graph.DeclareBuffer(passName, bindless.GetMaterialHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            }
            if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
                ok = ok && graph.DeclareBuffer(passName, bindless.GetMaterialGraphParamHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            }
            for (nri::Descriptor* srv : bindless.CollectActiveTextureSRVs()) {
                if (srv) ok = ok && graph.DeclareRead(passName, srv);
            }
        }
        return ok;
    }

    bool VisibilityBufferPass::BindAndUpdateDeferredLightingState(RHI::RHICommandBuffer& commands,
                                                                  SlotResources& slot,
                                                                  RHI::RHIDescriptorPool& pool,
                                                                  const VisResolveDispatchInputs& inputs,
                                                                  const RHI::RHIBuffer& tileListBuf,
                                                                  const RHI::RHIBuffer& tileTelemetryBuf) {
        if (!slot.DeferredLightCB.UpdateData(&inputs.ResolveConstants, sizeof(VisResolveConstants))) {
            m_Diagnostic = "VIS_DEFERRED_LIGHT: failed uploading VisResolveConstants.";
            return false;
        }

        auto white = RHI::RHIMaterial::GetDefaultWhiteTexture();
        auto black = RHI::RHIMaterial::GetDefaultBlackTexture();
        auto transparentBlack = RHI::RHIMaterial::GetDefaultTransparentBlackTexture();
        auto irr = inputs.IrradianceSRV ? inputs.IrradianceSRV : RHI::RHIMaterial::GetDefaultIrradianceCubemap()->GetSRV();
        auto pref = inputs.PrefilterSRV ? inputs.PrefilterSRV : RHI::RHIMaterial::GetDefaultPrefilterCubemap()->GetSRV();
        auto lut = inputs.BRDFLUTSRV ? inputs.BRDFLUTSRV : RHI::RHIMaterial::GetDefaultBRDFLUT()->GetSRV();
        auto casDepth = inputs.CascadeDepthSRV ? inputs.CascadeDepthSRV : m_FallbackDepthSRV.GetSRV();
        auto locDepth = inputs.LocalShadowDepthSRV ? inputs.LocalShadowDepthSRV : m_FallbackDepthSRV.GetSRV();
        auto froxel = RHI::RHIMaterial::GetDefaultEmptyFroxelVolumeTexture()->GetSRV();
        auto ltc = inputs.AreaLightLTCSRV ? inputs.AreaLightLTCSRV : white->GetSRV();
        auto gtaoSRV = inputs.ForwardOcclusionSRV ? inputs.ForwardOcclusionSRV : white->GetSRV();
        auto gtaoDepthSRV = inputs.ForwardOcclusionDepthSRV ? inputs.ForwardOcclusionDepthSRV : white->GetSRV();
        auto probe0 = inputs.ReflectionProbeCubeSRVs[0] ? inputs.ReflectionProbeCubeSRVs[0] : pref;
        auto probe1 = inputs.ReflectionProbeCubeSRVs[1] ? inputs.ReflectionProbeCubeSRVs[1] : pref;
        auto probe2 = inputs.ReflectionProbeCubeSRVs[2] ? inputs.ReflectionProbeCubeSRVs[2] : pref;
        auto probe3 = inputs.ReflectionProbeCubeSRVs[3] ? inputs.ReflectionProbeCubeSRVs[3] : pref;
        auto oct0 = inputs.ReflectionProbeOctSRVs[0] ? inputs.ReflectionProbeOctSRVs[0] : black->GetSRV();
        auto oct1 = inputs.ReflectionProbeOctSRVs[1] ? inputs.ReflectionProbeOctSRVs[1] : black->GetSRV();
        auto oct2 = inputs.ReflectionProbeOctSRVs[2] ? inputs.ReflectionProbeOctSRVs[2] : black->GetSRV();
        auto oct3 = inputs.ReflectionProbeOctSRVs[3] ? inputs.ReflectionProbeOctSRVs[3] : black->GetSRV();
        auto ddgiIrrad = inputs.DDGIIrradianceSRV ? inputs.DDGIIrradianceSRV : white->GetSRV();
        auto ddgiDist = inputs.DDGIDistanceSRV ? inputs.DDGIDistanceSRV : white->GetSRV();

        const std::array<nri::Descriptor*, 1> dlHdrUAV = { inputs.OutHDRColor->GetUAV() };
        const std::array<nri::Descriptor*, 2> dlReflUAVs = {
            (inputs.OutReflectionEnvironment && inputs.OutReflectionEnvironment->IsValid()) ? inputs.OutReflectionEnvironment->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReflectionResponse && inputs.OutReflectionResponse->IsValid()) ? inputs.OutReflectionResponse->GetUAV() : m_FallbackFloatUAV.GetUAV()
        };
        const std::array<nri::Descriptor*, 10> dlSRVs = {
            inputs.GBuffer[0]->GetSRV(),
            inputs.GBuffer[1]->GetSRV(),
            inputs.GBuffer[2]->GetSRV(),
            inputs.GBuffer[3]->GetSRV(),
            irr, pref, lut, casDepth, locDepth,
            inputs.SceneDepth->GetSRV()
        };
        const std::array<nri::Descriptor*, 4> space3SRVs = {
            inputs.ClusterHeaderSRV ? inputs.ClusterHeaderSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusterGridSRV ? inputs.ClusterGridSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusterIndicesSRV ? inputs.ClusterIndicesSRV : m_FallbackZeroUIntBuf.GetSRV(),
            inputs.ClusteredLightsSRV ? inputs.ClusteredLightsSRV : m_FallbackZeroUIntBuf.GetSRV()
        };
        const std::array<nri::Descriptor*, 16> space4SRVs = {
            gtaoSRV, gtaoDepthSRV,
            probe0, probe1, probe2, probe3,
            ltc,
            ddgiIrrad, ddgiDist,
            oct0, oct1, oct2, oct3,
            transparentBlack->GetSRV(),
            transparentBlack->GetSRV(),
            transparentBlack->GetSRV()
        };
        nri::Descriptor* cloudShadowSRV = inputs.CloudShadowSRV ? inputs.CloudShadowSRV : white->GetSRV();
        const std::array<nri::Descriptor*, 3> space5SRVs = { froxel, froxel, cloudShadowSRV };

        const bool hasLiveVSM = inputs.UseVSM && inputs.VSMPhysicalPages && inputs.VSMPhysicalPages->IsValid() &&
                                inputs.VSMPageTable && inputs.VSMPageTable->IsValid() &&
                                inputs.VSMViewDescs && inputs.VSMViewDescs->IsValid() &&
                                inputs.VSMReceiverCBV != nullptr;
        const std::array<nri::Descriptor*, 1> dlVsmCBVs = {
            hasLiveVSM ? inputs.VSMReceiverCBV : m_FallbackVSMCB.GetCBV()
        };
        const std::array<nri::Descriptor*, 1> dlVsmTexSRVs = {
            hasLiveVSM ? inputs.VSMPhysicalPages->GetSRV() : m_FallbackUIntSRV.GetSRV()
        };
        const std::array<nri::Descriptor*, 2> dlVsmBufSRVs = {
            hasLiveVSM ? inputs.VSMPageTable->GetSRV() : m_FallbackZeroUIntBuf.GetSRV(),
            hasLiveVSM ? inputs.VSMViewDescs->GetSRV() : m_FallbackZeroUIntBuf.GetSRV()
        };

        const auto& recBuf = inputs.DrawRecords ? *inputs.DrawRecords : slot.DrawRecordsBuffer;
        const std::array<nri::Descriptor*, 1> space8VisTex = {
            (inputs.VisBuffer && inputs.VisBuffer->IsValid()) ? inputs.VisBuffer->GetSRV() : m_FallbackUIntSRV.GetSRV()
        };
        const std::array<nri::Descriptor*, 4> space8BufSRVs = {
            (inputs.Instances && inputs.Instances->IsValid()) ? inputs.Instances->GetSRV() : m_FallbackZeroUIntBuf.GetSRV(),
            recBuf.GetSRV(),
            tileListBuf.GetSRV(),
            tileTelemetryBuf.GetSRV()
        };

        auto& bindless = RHI::RHIBindlessRegistry::Get();
        bool space9Updated = false;
        if (bindless.IsInitialized()) {
            const auto& activeBudget = bindless.GetTierBudget();
            if (activeBudget.MaxTextures2D <= m_Space9Budget.MaxTextures2D &&
                activeBudget.MaxTexturesCube <= m_Space9Budget.MaxTexturesCube &&
                activeBudget.MaxSamplers <= m_Space9Budget.MaxSamplers) {
                space9Updated = bindless.PopulateSpace9DescriptorSet(pool, slot.DeferredLightSpace9Set);
            }
        }
        if (!space9Updated) {
            const uint32_t tex2DCount = std::max(16u, m_Space9Budget.MaxTextures2D);
            const uint32_t cubeCount = std::max(4u, m_Space9Budget.MaxTexturesCube);
            const uint32_t sampCount = std::max(4u, m_Space9Budget.MaxSamplers);
            std::vector<nri::Descriptor*> fbTex2Ds(tex2DCount, black->GetSRV());
            std::vector<nri::Descriptor*> fbCubes(cubeCount, pref);
            std::vector<nri::Descriptor*> fbSamplers(sampCount, m_FallbackLinearSampler.GetNative());
            const std::array<nri::Descriptor*, 2> fbHeaps = { m_FallbackZeroUIntBuf.GetSRV(), m_FallbackZeroUIntBuf.GetSRV() };
            space9Updated =
                pool.UpdateTextureRange(slot.DeferredLightSpace9Set, 0u, 0u, fbTex2Ds) &&
                pool.UpdateTextureRange(slot.DeferredLightSpace9Set, 1u, 0u, fbCubes) &&
                pool.UpdateBufferRange(slot.DeferredLightSpace9Set, 2u, 0u, fbHeaps) &&
                pool.UpdateSamplerRange(slot.DeferredLightSpace9Set, 3u, 0u, fbSamplers);
        }

        if (!pool.UpdateTextureRange(slot.DeferredLightSpace2Set, 0u, 0u, dlHdrUAV) ||
            !pool.UpdateTextureRange(slot.DeferredLightSpace2Set, 1u, 0u, dlReflUAVs) ||
            !pool.UpdateTextureRange(slot.DeferredLightSpace2Set, 2u, 0u, dlSRVs) ||
            !pool.UpdateBufferRange(slot.DeferredLightSpace2Set, 3u, 0u, dlVsmCBVs) ||
            !pool.UpdateTextureRange(slot.DeferredLightSpace2Set, 4u, 0u, dlVsmTexSRVs) ||
            !pool.UpdateBufferRange(slot.DeferredLightSpace2Set, 5u, 0u, dlVsmBufSRVs) ||
            !pool.UpdateBufferRange(slot.DeferredLightSpace3Set, 0u, 0u, space3SRVs) ||
            !pool.UpdateTextureRange(slot.DeferredLightSpace4Set, 0u, 0u, space4SRVs) ||
            !pool.UpdateTextureRange(slot.DeferredLightSpace5Set, 0u, 0u, space5SRVs) ||
            !pool.UpdateTextureRange(slot.DeferredLightSpace8Set, 0u, 0u, space8VisTex) ||
            !pool.UpdateBufferRange(slot.DeferredLightSpace8Set, 1u, 0u, space8BufSRVs) ||
            !space9Updated) {
            m_Diagnostic = "VIS_DEFERRED_LIGHT: failed updating descriptor sets.";
            return false;
        }

        commands.KeepAlive(slot.DeferredLightCB.AcquireLease());
        if (inputs.VisBuffer && inputs.VisBuffer->IsValid()) {
            commands.KeepAlive(inputs.VisBuffer->AcquireLease());
        }
        if (inputs.Instances && inputs.Instances->IsValid()) {
            commands.KeepAlive(inputs.Instances->AcquireLease());
        }
        if (recBuf.IsValid()) {
            commands.KeepAlive(recBuf.AcquireLease());
        }
        if (bindless.IsInitialized() && bindless.GetMaterialHeapBuffer().IsValid()) {
            commands.KeepAlive(bindless.GetMaterialHeapBuffer().AcquireLease());
        }
        if (bindless.IsInitialized() && bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
            commands.KeepAlive(bindless.GetMaterialGraphParamHeapBuffer().AcquireLease());
        }
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_DeferredLightLayout);
        pool.Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.DeferredLightSpace2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.DeferredLightSpace3Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 2u, slot.DeferredLightSpace4Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 3u, slot.DeferredLightSpace5Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 4u, slot.DeferredLightSpace8Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 5u, slot.DeferredLightSpace9Set, nri::BindPoint::COMPUTE);

        commands.SetRootDescriptor(0u, slot.DeferredLightCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(1u, inputs.SceneCBV ? inputs.SceneCBV : m_FallbackSceneCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(2u, inputs.MultiLightCBV ? inputs.MultiLightCBV : m_FallbackLightCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(3u, inputs.CascadeReceiverCBV ? inputs.CascadeReceiverCBV : m_FallbackCascadeCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(4u, inputs.LocalShadowCBV ? inputs.LocalShadowCBV : m_FallbackLocalShadowCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(5u, inputs.ReflectionProbeCBV ? inputs.ReflectionProbeCBV : m_FallbackProbeCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(6u, inputs.FroxelFogCBV ? inputs.FroxelFogCBV : m_FallbackFroxelCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(7u, inputs.DDGICBV ? inputs.DDGICBV : m_FallbackDDGICB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        return true;
    }

    bool VisibilityBufferPass::RecordDeferredLighting(RHI::RHICommandBuffer& commands,
                                                      const VisResolveDispatchInputs& inputs) {
        if (!IsTwoStageResolveAvailable() || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) return false;
        if (!m_PreparedFrame && !BeginFrame()) return false;
        if (!inputs.SceneDepth || !inputs.OutHDRColor ||
            !inputs.GBuffer[0] || !inputs.GBuffer[1] || !inputs.GBuffer[2] || !inputs.GBuffer[3]) {
            m_Diagnostic = "VIS_DEFERRED_LIGHT: missing required GBuffer, depth, or HDR output.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        if (!BindAndUpdateDeferredLightingState(commands, slot, *pool, inputs,
                                                m_FallbackZeroUIntBuf, m_FallbackZeroUIntBuf)) {
            return false;
        }

        commands.SetPipeline(m_DeferredLightPSO);
        VisDeferredLightPushConstants defPush{};
        commands.SetRootConstants(0u, &defPush, sizeof(defPush), nri::BindPoint::COMPUTE);
        const uint32_t w = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.x));
        const uint32_t h = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.y));
        commands.Dispatch((w + kVisBinTileSize - 1u) / kVisBinTileSize,
                          (h + kVisBinTileSize - 1u) / kVisBinTileSize, 1u);
        return true;
    }

    bool VisibilityBufferPass::RecordBinnedDeferredLighting(RHI::RHICommandBuffer& commands,
                                                            const VisResolveDispatchInputs& inputs) {
        if (!IsTwoStageResolveAvailable() || !IsDeferredTileBinningAvailable() || !m_PreparedDeferredBinning ||
            !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        if (!inputs.SceneDepth || !inputs.OutHDRColor ||
            !inputs.GBuffer[0] || !inputs.GBuffer[1] || !inputs.GBuffer[2] || !inputs.GBuffer[3]) {
            m_Diagnostic = "VIS_DEFERRED_LIGHT_BINNED: missing required GBuffer, depth, or HDR output.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        if (!BindAndUpdateDeferredLightingState(commands, slot, *pool, inputs,
                                                slot.DeferredBinTileListBuffer,
                                                slot.DeferredBinTelemetryBuffer)) {
            return false;
        }

        commands.KeepAlive(slot.DeferredBinArgsBuffer.AcquireLease());
        commands.KeepAlive(slot.DeferredBinTileListBuffer.AcquireLease());
        commands.KeepAlive(slot.DeferredBinTelemetryBuffer.AcquireLease());

        // 1. Low-VGPR SimpleStandardPBR tiles
        {
            VisDeferredLightPushConstants simplePush{};
            simplePush.TileListOffset = kVisDeferredBinSlotSimple * m_PreparedDeferredTileCapacity;
            simplePush.TileCapacity = m_PreparedDeferredTileCapacity;
            simplePush.ModeFlags = kVisDeferredBinSlotSimple;
            commands.SetPipeline(m_DeferredLightSimplePSO);
            commands.SetRootConstants(0u, &simplePush, sizeof(simplePush), nri::BindPoint::COMPUTE);
            if (!commands.RecordDispatchIndirect(slot.DeferredBinArgsBuffer,
                                                 static_cast<uint64_t>(kVisDeferredBinSlotSimple) * sizeof(VisBinDispatchArg))) {
                m_Diagnostic = "VIS_DEFERRED_LIGHT_BINNED: RecordDispatchIndirect failed for SimplePBR slot.";
                return false;
            }
        }

        // 2. FullExtended tiles (or overflow fallback full-screen grid)
        {
            VisDeferredLightPushConstants extPush{};
            extPush.TileListOffset = kVisDeferredBinSlotExtended * m_PreparedDeferredTileCapacity;
            extPush.TileCapacity = m_PreparedDeferredTileCapacity;
            extPush.ModeFlags = kVisDeferredBinSlotExtended;
            commands.SetPipeline(m_DeferredLightExtendedPSO);
            commands.SetRootConstants(0u, &extPush, sizeof(extPush), nri::BindPoint::COMPUTE);
            if (!commands.RecordDispatchIndirect(slot.DeferredBinArgsBuffer,
                                                 static_cast<uint64_t>(kVisDeferredBinSlotExtended) * sizeof(VisBinDispatchArg))) {
                m_Diagnostic = "VIS_DEFERRED_LIGHT_BINNED: RecordDispatchIndirect failed for FullExtended slot.";
                return false;
            }
        }
        return true;
    }

    bool VisibilityBufferPass::RecordBinnedMaterialEvaluate(RHI::RHICommandBuffer& commands,
                                                            const VisResolveDispatchInputs& inputs,
                                                            RHI::RHIBindlessRegistry& bindless) {
        if (!IsTwoStageMaterialEvalAvailable() || !m_BinningAvailable || !m_PreparedBinning ||
            !commands.IsRecording() || m_ActiveSlot >= m_Slots.size() || !inputs.VisBuffer || !inputs.SceneDepth ||
            !inputs.GeometryArena || !inputs.Instances ||
            !inputs.GBuffer[0] || !inputs.GBuffer[1] || !inputs.GBuffer[2] || !inputs.GBuffer[3] ||
            !bindless.IsInitialized()) {
            m_BinningDiagnostic = "VIS_BIN_MAT_EVAL: missing initialized binning state or GBuffer inputs.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        if (!UpdateMatEvalBindings(slot, *pool, inputs, bindless, slot.BinTileListBuffer, slot.BinTelemetryBuffer)) {
            return false;
        }

        commands.KeepAlive(slot.BinArgsBuffer.AcquireLease());
        commands.KeepAlive(slot.BinTileListBuffer.AcquireLease());
        commands.KeepAlive(slot.BinTelemetryBuffer.AcquireLease());
        BindMatEvalState(commands, slot, *pool, inputs);

        const uint32_t modeFlags = inputs.HasBinModeFlagsOverride
            ? (inputs.BinModeFlagsOverride | kVisResolveBinFlagBinnedDispatch)
            : m_PreparedBinModeFlags;

        for (uint32_t s = 0u; s < kVisBinTotalDispatchSlots; ++s) {
            nri::Pipeline* pso = (s < kVisBinFamilyCount) ? m_BinnedMatEvalPSOs[s] : m_MatEvalPSO;
            if (!pso) {
                m_BinningDiagnostic = "VIS_BIN_MAT_EVAL: null pipeline for slot " + std::to_string(s);
                return false;
            }
            VisResolveBinPushConstants push{};
            push.FamilySlot = s;
            push.TileListOffset = s * m_PreparedBinTileCapacity;
            push.ModeFlags = RHI::RHIDevice::Get().GetCapabilities().SupportsWaveOpsCompute
                ? modeFlags
                : (modeFlags & ~kVisResolveBinFlagEnableWave);
            push.TileCapacity = m_PreparedBinTileCapacity;

            commands.SetPipeline(pso);
            commands.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);
            if (!commands.RecordDispatchIndirect(slot.BinArgsBuffer, static_cast<uint64_t>(s) * sizeof(VisBinDispatchArg))) {
                m_BinningDiagnostic = "VIS_BIN_MAT_EVAL: RecordDispatchIndirect failed for slot " + std::to_string(s);
                return false;
            }
        }

        for (const auto& mg : inputs.MaterialGraphDispatches) {
            if (!mg.Pipeline || mg.LayoutHash32 == 0u) continue;
            commands.KeepAlive(mg.PipelineLease);
            commands.SetPipeline(mg.Pipeline);
            VisResolveBinPushConstants mgPush{};
            mgPush.FamilySlot = mg.LayoutHash32;
            mgPush.TileListOffset = kVisBinGenericSlot * m_PreparedBinTileCapacity;
            mgPush.ModeFlags = (RHI::RHIDevice::Get().GetCapabilities().SupportsWaveOpsCompute
                ? modeFlags
                : (modeFlags & ~kVisResolveBinFlagEnableWave)) & ~kVisResolveBinFlagRecordWaveStats;
            mgPush.TileCapacity = m_PreparedBinTileCapacity;
            commands.SetRootConstants(0u, &mgPush, sizeof(mgPush), nri::BindPoint::COMPUTE);
            if (!commands.RecordDispatchIndirect(slot.BinArgsBuffer, static_cast<uint64_t>(kVisBinGenericSlot) * sizeof(VisBinDispatchArg))) {
                m_BinningDiagnostic = "VIS_BIN_MAT_EVAL: RecordDispatchIndirect failed for MaterialGraph dispatch.";
                return false;
            }
        }
        return true;
    }

    bool VisibilityBufferPass::DeclareBinClassifyReads(RenderGraph& graph,
                                                       std::string_view classifyPassName,
                                                       const VisResolveDispatchInputs& inputs) const {
        if (!IsValid() || !m_BinningAvailable || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.BinArgsBuffer.IsValid() || !slot.BinTileListBuffer.IsValid() || !slot.BinTelemetryBuffer.IsValid()) {
            return false;
        }
        const auto& recordsBuf = inputs.DrawRecords ? *inputs.DrawRecords : slot.DrawRecordsBuffer;
        bool ok = graph.RequirePassFeatures(classifyPassName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::VisibilityResolve)) &&
                  graph.DeclareBuffer(classifyPassName, recordsBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
                  graph.DeclareBuffer(classifyPassName, slot.BinCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer) &&
                  graph.DeclareBuffer(classifyPassName, slot.BinArgsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisBinArgs") &&
                  graph.DeclareBuffer(classifyPassName, slot.BinTileListBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisBinTileList") &&
                  graph.DeclareBuffer(classifyPassName, slot.BinTelemetryBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisBinTelemetry") &&
                  graph.DeclareBuffer(classifyPassName, slot.WaveTelemetryBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisWaveTelemetry");
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (bindless.IsInitialized()) {
            ok = ok && graph.DeclareBuffer(classifyPassName, bindless.GetMaterialHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        return ok;
    }

    bool VisibilityBufferPass::DeclareBinnedIndirectBufferReads(RenderGraph& graph,
                                                                std::string_view passName) const {
        if (!IsValid() || !m_BinningAvailable || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        return graph.DeclareBuffer(passName, slot.BinArgsBuffer.AcquireLease(), RHI::RHIAccess::ArgumentBuffer,
                                   RenderGraph::Access::Read, true, "VisBinArgs") &&
               graph.DeclareBuffer(passName, slot.BinTileListBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                   RenderGraph::Access::Read, true, "VisBinTileList") &&
               graph.DeclareBuffer(passName, slot.BinTelemetryBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                   RenderGraph::Access::Read, true, "VisBinTelemetry");
    }

    bool VisibilityBufferPass::PrepareBinnedResolve(const VisResolveDispatchInputs& inputs,
                                                    uint32_t specializedBinCap,
                                                    uint32_t tileCapacityOverride,
                                                    uint32_t resolveBinModeFlags) {
        if (!IsValid() || !EnsureBinnedResolveInitialized()) {
            return false;
        }
        if (!m_PreparedFrame && !BeginFrame()) {
            return false;
        }
        if (m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];

        const uint32_t w = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.x));
        const uint32_t h = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.y));
        const uint32_t tileX = (w + kVisBinTileSize - 1u) / kVisBinTileSize;
        const uint32_t tileY = (h + kVisBinTileSize - 1u) / kVisBinTileSize;
        const uint32_t totalTiles = std::max(1u, tileX * tileY);
        const uint32_t effectiveTileCap = (tileCapacityOverride > 0u)
            ? tileCapacityOverride
            : std::max(m_Desc.BinningTileCapacity, totalTiles);

        if (!EnsureBinningSlotBuffers(slot, m_ActiveSlot, effectiveTileCap)) {
            return false;
        }

        const uint32_t resolveFlags = inputs.ResolveConstants.ConfigParams.y;
        uint32_t binFlags = 0u;
        if ((resolveFlags & kVisResolveFlagWriteReceiverOutputs) != 0u) {
            binFlags |= kVisBinClassifyFlagWriteEmptyClear;
        }
        if ((resolveFlags & kVisResolveFlagHasPrevCorrespondence) != 0u) {
            binFlags |= kVisBinClassifyFlagHasPrevCorr;
        }
        if ((resolveFlags & kVisResolveFlagWriteScratchAlphaMask) != 0u) {
            binFlags |= kVisBinClassifyFlagScratchAlpha;
        }
        if ((resolveFlags & kVisResolveFlagDepthOwnerCheck) != 0u) {
            binFlags |= kVisBinClassifyFlagDepthOwnerCheck;
        }
        if ((resolveFlags & kVisResolveFlagWriteReflectionOutputs) != 0u) {
            binFlags |= kVisBinClassifyFlagWriteReflection;
        }

        VisBinConstants binCB{};
        binCB.Width = w;
        binCB.Height = h;
        binCB.TileCountX = tileX;
        binCB.TileCountY = tileY;
        binCB.DrawRecordCount = inputs.ResolveConstants.ConfigParams.x;
        binCB.SpecializedBinCap = (specializedBinCap > 0u) ? specializedBinCap : effectiveTileCap;
        binCB.TotalTileCapacity = effectiveTileCap;
        binCB.Flags = binFlags;
        if (!slot.BinCB.UpdateData(&binCB, sizeof(binCB))) {
            m_BinningDiagnostic = "VIS_BINNING_PREPARE: failed uploading VisBinConstants.";
            return false;
        }

        uint32_t effectiveModeFlags = resolveBinModeFlags | kVisResolveBinFlagBinnedDispatch;
        if (!RHI::RHIDevice::Get().GetCapabilities().SupportsWaveOpsCompute) {
            effectiveModeFlags &= ~kVisResolveBinFlagEnableWave;
        }
        m_PreparedBinTileCapacity = effectiveTileCap;
        m_PreparedBinModeFlags = effectiveModeFlags;
        m_PreparedBinning = true;
        return true;
    }

    bool VisibilityBufferPass::RecordBinClassify(RHI::RHICommandBuffer& commands,
                                                 const VisResolveDispatchInputs& inputs,
                                                 RHI::RHIBindlessRegistry& bindless) {
        if (!IsValid() || !m_BinningAvailable || !m_PreparedBinning || !commands.IsRecording() ||
            m_ActiveSlot >= m_Slots.size() || !inputs.VisBuffer || !inputs.OutHDRColor || !bindless.IsInitialized()) {
            m_BinningDiagnostic = "VIS_BIN_CLASSIFY: missing initialized binning state or inputs.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        const auto& recBuf = inputs.DrawRecords ? *inputs.DrawRecords : slot.DrawRecordsBuffer;

        const std::array<nri::Descriptor*, 1> waveClearUAVs = { slot.WaveTelemetryBuffer.GetUAV() };
        if (!pool->UpdateBufferRange(slot.WaveClearSpace2Set, 0u, 0u, waveClearUAVs)) {
            m_BinningDiagnostic = "VIS_BIN_CLASSIFY: failed updating wave telemetry clear descriptor.";
            return false;
        }

        const std::array<nri::Descriptor*, 5> binSpace2UAVs = {
            inputs.OutHDRColor->GetUAV(),
            (inputs.OutReceiverNormal && inputs.OutReceiverNormal->IsValid()) ? inputs.OutReceiverNormal->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReceiverMaterial && inputs.OutReceiverMaterial->IsValid()) ? inputs.OutReceiverMaterial->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReceiverMotionValidity && inputs.OutReceiverMotionValidity->IsValid()) ? inputs.OutReceiverMotionValidity->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutCorrespondenceID && inputs.OutCorrespondenceID->IsValid()) ? inputs.OutCorrespondenceID->GetUAV() : m_FallbackUIntUAV.GetUAV()
        };
        const std::array<nri::Descriptor*, 3> binSpace2UAVBufs = {
            slot.BinArgsBuffer.GetUAV(),
            slot.BinTileListBuffer.GetUAV(),
            slot.BinTelemetryBuffer.GetUAV()
        };
        const std::array<nri::Descriptor*, 2> binSpace2ReflUAVs = {
            (inputs.OutReflectionEnvironment && inputs.OutReflectionEnvironment->IsValid()) ? inputs.OutReflectionEnvironment->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReflectionResponse && inputs.OutReflectionResponse->IsValid()) ? inputs.OutReflectionResponse->GetUAV() : m_FallbackFloatUAV.GetUAV()
        };
        const std::array<nri::Descriptor*, 1> binSpace2GBuf2UAVs = {
            (inputs.GBuffer[2] && inputs.GBuffer[2]->IsValid()) ? inputs.GBuffer[2]->GetUAV() : m_FallbackFloatUAV.GetUAV()
        };
        const std::array<nri::Descriptor*, 1> binSpace8Tex = { inputs.VisBuffer->GetSRV() };
        const std::array<nri::Descriptor*, 1> binSpace8Buf = { recBuf.GetSRV() };

        if (!pool->UpdateTextureRange(slot.BinningSpace2Set, 0u, 0u, binSpace2UAVs) ||
            !pool->UpdateBufferRange(slot.BinningSpace2Set, 1u, 0u, binSpace2UAVBufs) ||
            !pool->UpdateTextureRange(slot.BinningSpace2Set, 2u, 0u, binSpace2ReflUAVs) ||
            !pool->UpdateTextureRange(slot.BinningSpace2Set, 3u, 0u, binSpace2GBuf2UAVs) ||
            !pool->UpdateTextureRange(slot.BinningSpace8Set, 0u, 0u, binSpace8Tex) ||
            !pool->UpdateBufferRange(slot.BinningSpace8Set, 1u, 0u, binSpace8Buf) ||
            !pool->UpdateStructuredBuffer(slot.BinningSpace9Set, 0u, 0u, bindless.GetMaterialHeapBuffer().GetSRV())) {
            m_BinningDiagnostic = "VIS_BIN_CLASSIFY: failed updating binning descriptor sets.";
            return false;
        }

        commands.KeepAlive(slot.WaveTelemetryBuffer.AcquireLease());
        commands.KeepAlive(slot.BinCB.AcquireLease());
        commands.KeepAlive(slot.BinArgsBuffer.AcquireLease());
        commands.KeepAlive(slot.BinTileListBuffer.AcquireLease());
        commands.KeepAlive(slot.BinTelemetryBuffer.AcquireLease());
        commands.KeepAlive(recBuf.AcquireLease());
        commands.KeepAlive(bindless.GetMaterialHeapBuffer().AcquireLease());

        // Clear wave telemetry buffer first
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_WaveClearLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.WaveClearSpace2Set, nri::BindPoint::COMPUTE);
        commands.SetPipeline(m_WaveClearPSO);
        commands.Dispatch(1u, 1u, 1u);

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_BinningLayout);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.BinningSpace2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.BinningSpace8Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 2u, slot.BinningSpace9Set, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(0u, slot.BinCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);

        // 1. CSBinClear
        commands.SetPipeline(m_BinClearPSO);
        commands.Dispatch(1u, 1u, 1u);

        commands.TransitionBuffer(slot.BinArgsBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.BinTelemetryBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.BinTileListBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);

        // 2. CSBinClassify
        const uint32_t w = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.x));
        const uint32_t h = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.y));
        const uint32_t tileX = (w + kVisBinTileSize - 1u) / kVisBinTileSize;
        const uint32_t tileY = (h + kVisBinTileSize - 1u) / kVisBinTileSize;
        commands.SetPipeline(m_BinClassifyPSO);
        commands.Dispatch(tileX, tileY, 1u);

        commands.TransitionBuffer(slot.BinArgsBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.BinTelemetryBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.BinTileListBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);

        // 3. CSBinFinalize
        commands.SetPipeline(m_BinFinalizePSO);
        commands.Dispatch(1u, 1u, 1u);
        return true;
    }

    // =========================================================================
    // M37B-A0.1: VisDeferredLighting 8x8 Shading-Tile Classifier
    // =========================================================================
    bool VisibilityBufferPass::PrepareDeferredTileBinning(const VisResolveDispatchInputs& inputs,
                                                          uint32_t classifyFeatureFlags,
                                                          uint32_t tileCapacityOverride) {
        if (!IsValid() || !EnsureDeferredTileBinningInitialized()) {
            return false;
        }
        if (!m_PreparedFrame && !BeginFrame()) {
            return false;
        }
        if (m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];

        const uint32_t w = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.x));
        const uint32_t h = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.y));
        const uint32_t tileX = (w + kVisBinTileSize - 1u) / kVisBinTileSize;
        const uint32_t tileY = (h + kVisBinTileSize - 1u) / kVisBinTileSize;
        const uint32_t totalTiles = std::max(1u, tileX * tileY);
        const uint32_t effectiveTileCap = (tileCapacityOverride > 0u)
            ? tileCapacityOverride
            : std::max(m_Desc.BinningTileCapacity, totalTiles);

        if (!EnsureDeferredBinSlotBuffers(slot, m_ActiveSlot, effectiveTileCap)) {
            return false;
        }

        const uint32_t resolveFlags = inputs.ResolveConstants.ConfigParams.y;
        uint32_t defFlags = classifyFeatureFlags &
                            (kVisDeferredClassifyFlagForceExtendedGlobal |
                             kVisDeferredClassifyFlagCheckInstanceChannels);
        if ((resolveFlags & kVisResolveFlagWriteReceiverOutputs) != 0u) {
            defFlags |= kVisDeferredClassifyFlagWriteEmptyClear;
        }
        if ((resolveFlags & kVisResolveFlagWriteScratchAlphaMask) != 0u) {
            defFlags |= kVisDeferredClassifyFlagScratchAlpha;
        }
        if ((resolveFlags & kVisResolveFlagDepthOwnerCheck) != 0u) {
            defFlags |= kVisDeferredClassifyFlagDepthOwnerCheck;
        }
        if ((resolveFlags & kVisResolveFlagWriteReflectionOutputs) != 0u) {
            defFlags |= kVisDeferredClassifyFlagWriteReflection;
        }

        VisDeferredBinConstants cb{};
        cb.Width = w;
        cb.Height = h;
        cb.TileCountX = tileX;
        cb.TileCountY = tileY;
        cb.DrawRecordCount = inputs.ResolveConstants.ConfigParams.x;
        cb.TotalTileCapacity = effectiveTileCap;
        cb.Flags = defFlags;
        if (!slot.DeferredBinCB.UpdateData(&cb, sizeof(cb))) {
            m_DeferredBinningDiagnostic = "VIS_DEFERRED_BIN_PREPARE: failed uploading VisDeferredBinConstants.";
            return false;
        }

        m_PreparedDeferredTileCapacity = effectiveTileCap;
        m_PreparedDeferredBinning = true;
        return true;
    }

    bool VisibilityBufferPass::DeclareDeferredTileClassifyReads(RenderGraph& graph,
                                                                    std::string_view classifyPassName,
                                                                    const VisResolveDispatchInputs& inputs) const {
        if (!IsValid() || !m_DeferredBinningAvailable || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.DeferredBinArgsBuffer.IsValid() || !slot.DeferredBinTileListBuffer.IsValid() ||
            !slot.DeferredBinTelemetryBuffer.IsValid()) {
            return false;
        }
        const auto& instBuf = (inputs.Instances && inputs.Instances->IsValid()) ? *inputs.Instances : m_FallbackZeroUIntBuf;
        const auto& recBuf = (inputs.DrawRecords && inputs.DrawRecords->IsValid()) ? *inputs.DrawRecords : slot.DrawRecordsBuffer;
        bool ok = graph.RequirePassFeatures(classifyPassName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::VisibilityResolve)) &&
                  graph.DeclareBuffer(classifyPassName, slot.DeferredBinCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer) &&
                  graph.DeclareBuffer(classifyPassName, slot.DeferredBinArgsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisDefBinArgs") &&
                  graph.DeclareBuffer(classifyPassName, slot.DeferredBinTileListBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisDefBinTileList") &&
                  graph.DeclareBuffer(classifyPassName, slot.DeferredBinTelemetryBuffer.AcquireLease(),
                                      RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::CopySource,
                                      RenderGraph::Access::Write, false, "VisDefBinTelemetry");
        if (slot.DeferredBinTelemetryReadback.IsValid()) {
            ok = ok && graph.DeclareBuffer(classifyPassName, slot.DeferredBinTelemetryReadback.AcquireLease(),
                                           RHI::RHIAccess::CopyDest, RenderGraph::Access::Write, false, "VisDefBinTelemetryRB");
        }
        if (instBuf.IsValid()) {
            ok = ok && graph.DeclareBuffer(classifyPassName, instBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        if (recBuf.IsValid()) {
            ok = ok && graph.DeclareBuffer(classifyPassName, recBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        if (!inputs.VisBuffer || !inputs.VisBuffer->IsValid()) {
            ok = ok && graph.DeclareRead(classifyPassName, m_FallbackUIntSRV.GetSRV());
        }
        return ok;
    }

    bool VisibilityBufferPass::DeclareDeferredBinnedIndirectReads(RenderGraph& graph,
                                                                     std::string_view passName) const {
        if (!IsValid() || !m_DeferredBinningAvailable || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        return graph.DeclareBuffer(passName, slot.DeferredBinArgsBuffer.AcquireLease(), RHI::RHIAccess::ArgumentBuffer,
                                   RenderGraph::Access::Read, true, "VisDefBinArgs") &&
               graph.DeclareBuffer(passName, slot.DeferredBinTileListBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                   RenderGraph::Access::Read, true, "VisDefBinTileList") &&
               graph.DeclareBuffer(passName, slot.DeferredBinTelemetryBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                   RenderGraph::Access::Read, true, "VisDefBinTelemetry");
    }

    bool VisibilityBufferPass::RecordDeferredTileClassify(RHI::RHICommandBuffer& commands,
                                                          const VisResolveDispatchInputs& inputs) {
        if (!IsValid() || !m_DeferredBinningAvailable || !m_PreparedDeferredBinning || !commands.IsRecording() ||
            m_ActiveSlot >= m_Slots.size() || !inputs.OutHDRColor || !inputs.GBuffer[2] || !inputs.GBuffer[2]->IsValid()) {
            m_DeferredBinningDiagnostic = "VIS_DEFERRED_CLASSIFY: missing initialized binning state or inputs.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool || !slot.DeferredClassifySpace2Set || !slot.DeferredClassifySpace8Set) {
            return false;
        }

        const auto& instBuf = (inputs.Instances && inputs.Instances->IsValid()) ? *inputs.Instances : m_FallbackZeroUIntBuf;
        const auto& recBuf = (inputs.DrawRecords && inputs.DrawRecords->IsValid()) ? *inputs.DrawRecords : slot.DrawRecordsBuffer;

        const std::array<nri::Descriptor*, 1> dcHdrUAV = { inputs.OutHDRColor->GetUAV() };
        const std::array<nri::Descriptor*, 2> dcReflUAVs = {
            (inputs.OutReflectionEnvironment && inputs.OutReflectionEnvironment->IsValid()) ? inputs.OutReflectionEnvironment->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReflectionResponse && inputs.OutReflectionResponse->IsValid()) ? inputs.OutReflectionResponse->GetUAV() : m_FallbackFloatUAV.GetUAV()
        };
        const std::array<nri::Descriptor*, 3> dcBinUAVs = {
            slot.DeferredBinArgsBuffer.GetUAV(),
            slot.DeferredBinTileListBuffer.GetUAV(),
            slot.DeferredBinTelemetryBuffer.GetUAV()
        };
        const std::array<nri::Descriptor*, 1> dcGBuf2SRV = { inputs.GBuffer[2]->GetSRV() };
        const std::array<nri::Descriptor*, 1> dcVisTex = {
            (inputs.VisBuffer && inputs.VisBuffer->IsValid()) ? inputs.VisBuffer->GetSRV() : m_FallbackUIntSRV.GetSRV()
        };
        const std::array<nri::Descriptor*, 2> dcSpace8Bufs = {
            instBuf.GetSRV(),
            recBuf.GetSRV()
        };

        if (!pool->UpdateTextureRange(slot.DeferredClassifySpace2Set, 0u, 0u, dcHdrUAV) ||
            !pool->UpdateTextureRange(slot.DeferredClassifySpace2Set, 1u, 0u, dcReflUAVs) ||
            !pool->UpdateBufferRange(slot.DeferredClassifySpace2Set, 2u, 0u, dcBinUAVs) ||
            !pool->UpdateTextureRange(slot.DeferredClassifySpace2Set, 3u, 0u, dcGBuf2SRV) ||
            !pool->UpdateTextureRange(slot.DeferredClassifySpace8Set, 0u, 0u, dcVisTex) ||
            !pool->UpdateBufferRange(slot.DeferredClassifySpace8Set, 1u, 0u, dcSpace8Bufs)) {
            m_DeferredBinningDiagnostic = "VIS_DEFERRED_CLASSIFY: failed updating descriptor sets.";
            return false;
        }

        commands.KeepAlive(slot.DeferredBinCB.AcquireLease());
        commands.KeepAlive(slot.DeferredBinArgsBuffer.AcquireLease());
        commands.KeepAlive(slot.DeferredBinTileListBuffer.AcquireLease());
        commands.KeepAlive(slot.DeferredBinTelemetryBuffer.AcquireLease());
        if (slot.DeferredBinTelemetryReadback.IsValid()) {
            commands.KeepAlive(slot.DeferredBinTelemetryReadback.AcquireLease());
        }
        commands.KeepAlive(instBuf.AcquireLease());
        commands.KeepAlive(recBuf.AcquireLease());

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_DeferredTileClassifyLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.DeferredClassifySpace2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.DeferredClassifySpace8Set, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(0u, slot.DeferredBinCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);

        // 1. CSDefBinClear
        commands.SetPipeline(m_DefBinClearPSO);
        commands.Dispatch(1u, 1u, 1u);

        commands.TransitionBuffer(slot.DeferredBinArgsBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.DeferredBinTelemetryBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.DeferredBinTileListBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);

        // 2. CSDefBinClassify
        const uint32_t w = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.x));
        const uint32_t h = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.y));
        const uint32_t tileX = (w + kVisBinTileSize - 1u) / kVisBinTileSize;
        const uint32_t tileY = (h + kVisBinTileSize - 1u) / kVisBinTileSize;
        commands.SetPipeline(m_DefBinClassifyPSO);
        commands.Dispatch(tileX, tileY, 1u);

        commands.TransitionBuffer(slot.DeferredBinArgsBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.DeferredBinTelemetryBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.DeferredBinTileListBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);

        // 3. CSDefBinFinalize
        commands.SetPipeline(m_DefBinFinalizePSO);
        commands.Dispatch(1u, 1u, 1u);

        if (slot.DeferredBinTelemetryReadback.IsValid()) {
            commands.TransitionBuffer(slot.DeferredBinTelemetryBuffer.GetNative(),
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIAccess::CopySource,
                                      RHI::RHIPipelineStage::ComputeShader,
                                      RHI::RHIPipelineStage::Copy);
            commands.CopyBuffer(*slot.DeferredBinTelemetryReadback.GetNative(), 0ull,
                                *slot.DeferredBinTelemetryBuffer.GetNative(), 0ull,
                                sizeof(VisDeferredTileTelemetry));
            commands.TransitionBuffer(slot.DeferredBinTelemetryBuffer.GetNative(),
                                      RHI::RHIAccess::CopySource,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::Copy,
                                      RHI::RHIPipelineStage::ComputeShader);
            slot.HasPendingDeferredTelemetryCopy = true;
        }
        return true;
    }

} // namespace Kite
