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
        auto pref = RHI::RHIMaterial::GetDefaultPrefilterCubemap()->GetSRV();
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
        const std::array<nri::Descriptor*, 17> space4SRVs = {
            white->GetSRV(), white->GetSRV(),
            pref, pref, pref, pref,
            white->GetSRV(),
            white->GetSRV(), white->GetSRV(),
            black->GetSRV(), black->GetSRV(), black->GetSRV(), black->GetSRV(),
            inputs.DecalDBufferBaseColorSRV ? inputs.DecalDBufferBaseColorSRV : transparentBlack->GetSRV(),
            inputs.DecalDBufferNormalSRV ? inputs.DecalDBufferNormalSRV : transparentBlack->GetSRV(),
            inputs.DecalDBufferRoughMetalSRV ? inputs.DecalDBufferRoughMetalSRV : transparentBlack->GetSRV(),
            transparentBlack->GetSRV()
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
        {
            auto& bindless = RHI::RHIBindlessRegistry::Get();
            if (bindless.IsInitialized()) {
                if (bindless.GetMaterialHeapBuffer().IsValid()) {
                    commands.KeepAlive(bindless.GetMaterialHeapBuffer().AcquireLease());
                }
                if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
                    commands.KeepAlive(bindless.GetMaterialGraphParamHeapBuffer().AcquireLease());
                }
                if (bindless.GetMaterialReliefHeapBuffer().IsValid()) {
                    commands.KeepAlive(bindless.GetMaterialReliefHeapBuffer().AcquireLease());
                }
            }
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
        auto rtShadowMask = inputs.RTShadowMaskSRV ? inputs.RTShadowMaskSRV : transparentBlack->GetSRV();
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
            rtShadowMask,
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
            if (bindless.GetMaterialReliefHeapBuffer().IsValid()) {
                ok = ok && graph.DeclareBuffer(passName, bindless.GetMaterialReliefHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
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
        const std::array<nri::Descriptor*, 17> space4SRVs = {
            gtaoSRV, gtaoDepthSRV,
            probe0, probe1, probe2, probe3,
            ltc,
            ddgiIrrad, ddgiDist,
            oct0, oct1, oct2, oct3,
            transparentBlack->GetSRV(),
            transparentBlack->GetSRV(),
            transparentBlack->GetSRV(),
            inputs.RTShadowMaskSRV ? inputs.RTShadowMaskSRV : transparentBlack->GetSRV()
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
                activeBudget.MaxTextures2DArray <= m_Space9Budget.MaxTextures2DArray &&
                activeBudget.MaxSamplers <= m_Space9Budget.MaxSamplers) {
                space9Updated = bindless.PopulateSpace9DescriptorSet(pool, slot.DeferredLightSpace9Set);
            }
        }
        if (!space9Updated) {
            const uint32_t tex2DCount = std::max(16u, m_Space9Budget.MaxTextures2D);
            const uint32_t cubeCount = std::max(4u, m_Space9Budget.MaxTexturesCube);
            const uint32_t tex2DArrayCount = std::max(4u, m_Space9Budget.MaxTextures2DArray);
            const uint32_t sampCount = std::max(4u, m_Space9Budget.MaxSamplers);
            auto whiteArrayTex = RHI::RHIMaterial::GetDefaultWhiteTexture2DArray();
            if (!whiteArrayTex || !whiteArrayTex->IsValid()) {
                return false;
            }
            std::vector<nri::Descriptor*> fbTex2Ds(tex2DCount, black->GetSRV());
            std::vector<nri::Descriptor*> fbCubes(cubeCount, pref);
            std::vector<nri::Descriptor*> fbTex2DArrays(tex2DArrayCount, whiteArrayTex->GetSRV());
            std::vector<nri::Descriptor*> fbSamplers(sampCount, m_FallbackLinearSampler.GetNative());
            const std::array<nri::Descriptor*, 3> fbHeaps = { m_FallbackZeroUIntBuf.GetSRV(), m_FallbackZeroUIntBuf.GetSRV(), m_FallbackZeroUIntBuf.GetSRV() };
            space9Updated =
                pool.UpdateTextureRange(slot.DeferredLightSpace9Set, 0u, 0u, fbTex2Ds) &&
                pool.UpdateTextureRange(slot.DeferredLightSpace9Set, 1u, 0u, fbCubes) &&
                pool.UpdateBufferRange(slot.DeferredLightSpace9Set, 2u, 0u, fbHeaps) &&
                pool.UpdateSamplerRange(slot.DeferredLightSpace9Set, 3u, 0u, fbSamplers) &&
                pool.UpdateTextureRange(slot.DeferredLightSpace9Set, 4u, 0u, fbTex2DArrays);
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
        if (bindless.IsInitialized() && bindless.GetMaterialReliefHeapBuffer().IsValid()) {
            commands.KeepAlive(bindless.GetMaterialReliefHeapBuffer().AcquireLease());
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

} // namespace Kite
