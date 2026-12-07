#include "VFXTranslucentPassInternal.hpp"

namespace Kite::Passes {
    using namespace Kite::RHI;
    using namespace Kite::Passes::Detail;


    bool VFXTranslucentPass::PrepareViewData(RenderGraph& graph,
                                               SceneFrameState& fs,
                                               const char* targetPassName,
                                               bool preTransparentStage,
                                               bool useSoftDepth,
                                               bool useFog,
                                               RHITexture* softDepthTex,
                                               uint32_t width,
                                               uint32_t height,
                                               ViewContext& viewCtx,
                                               std::string& outError,
                                               bool hasHalfRes,
                                               bool hasQuarterRes) {
        if (!PrepareSharedGeometryAndDraws(fs, useSoftDepth, useFog, softDepthTex, width, height, viewCtx, outError)) {
            return false;
        }

        FrameSlot& activeSlot = m_Slots[m_ActiveSlot];
        auto whiteTex = RHIMaterial::GetDefaultWhiteTexture();
        auto blackTex = RHIMaterial::GetDefaultBlackTexture();
        auto defaultIrr = fs.EnvCoordinator->ActiveIrradiance();
        if (!defaultIrr) defaultIrr = RHIMaterial::GetDefaultIrradianceCubemap();
        auto defaultPref = fs.EnvCoordinator->ActivePrefilter();
        if (!defaultPref) defaultPref = RHIMaterial::GetDefaultPrefilterCubemap();
        auto defaultBRDF = fs.EnvCoordinator->ActiveBRDF();
        if (!defaultBRDF) defaultBRDF = RHIMaterial::GetDefaultBRDFLUT();
        auto emptyFog = RHIMaterial::GetDefaultEmptyFroxelVolumeTexture();
        if (!whiteTex || !blackTex || !defaultIrr || !defaultPref || !defaultBRDF || !emptyFog) {
            outError = "VFXTranslucentPass: default textures unavailable";
            return false;
        }

        nri::Descriptor* softDepthSRV = (useSoftDepth && softDepthTex && softDepthTex->IsValid())
            ? softDepthTex->GetSRV() : whiteTex->GetSRV();
        nri::Descriptor* opaqueColorSRV = blackTex->GetSRV();
        nri::Descriptor* fogIntSRV = (useFog && fs.FroxelIntegratedTex && fs.FroxelIntegratedTex->IsValid())
            ? fs.FroxelIntegratedTex->GetSRV() : emptyFog->GetSRV();
        nri::Descriptor* fogMediaSRV = (useFog && fs.ResolvedFogMediaTex && fs.ResolvedFogMediaTex->IsValid())
            ? fs.ResolvedFogMediaTex->GetSRV() : emptyFog->GetSRV();
        nri::Descriptor* fogCBV = (useFog && fs.TransparentFogCBV)
            ? fs.TransparentFogCBV : m_DisabledFogCBV.GetCBV();

        // Ensure softDepth / fog SRVs are refreshed for translucent stages if Opaque/SurfaceNormal ran earlier
        bool hasStageDraws = false;
        for (const auto& draw : m_PreparedDraws) {
            if (!draw.IsOpaqueOrCutoutMesh && draw.PreTransparent == preTransparentStage) {
                hasStageDraws = true;
                break;
            }
        }
        if (!hasStageDraws) return true;

        nri::Descriptor* cloudShadowSRV = RHI::RHIMaterial::GetDefaultWhiteTexture()
            ? RHI::RHIMaterial::GetDefaultWhiteTexture()->GetSRV() : nullptr;
        if (!cloudShadowSRV ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.Space2Set, 1u, 0u, {
                opaqueColorSRV, softDepthSRV}) ||
            !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.Space5Set, 0u, 0u, {
                fogIntSRV, fogMediaSRV, cloudShadowSRV}) ||
            !UpdateSpace3Set(activeSlot, fs)) {
            outError = "VFXTranslucentPass: failed to refresh translucent stage descriptor sets";
            return false;
        }

        auto resolveDrawTier = [&](const VFXPreparedDrawItem& draw) -> VFXRenderResolution {
            if (!draw.UseMaterialGraph) {
                if (draw.RenderResolution == VFXRenderResolution::Half && hasHalfRes) {
                    return VFXRenderResolution::Half;
                }
                if (draw.RenderResolution == VFXRenderResolution::Quarter && hasQuarterRes) {
                    return VFXRenderResolution::Quarter;
                }
            }
            return VFXRenderResolution::Full;
        };

        auto declareAccumPassReads = [&](const char* passName, VFXRenderResolution resFilter) -> bool {
            if (!graph.DeclareRead(passName, fs.ForwardPass->GetSceneConstantBuffer().GetCBV()) ||
                !graph.DeclareRead(passName, fs.ForwardPass->GetWindConstantBuffer().GetCBV()) ||
                !graph.DeclareRead(passName, fs.ForwardPass->GetLightBuffer().GetCBV()) ||
                !graph.DeclareRead(passName, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV()) ||
                !graph.DeclareRead(passName, fogCBV) ||
                !graph.DeclareRead(passName, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV()) ||
                !graph.DeclareRead(passName, activeSlot.DrawCBVBuffer.GetCBV()) ||
                !graph.DeclareBuffer(passName, m_QuadIndexBuffer.AcquireLease(), RHIAccess::IndexBuffer) ||
                !graph.DeclareRead(passName, activeSlot.Space2Set) ||
                !graph.DeclareRead(passName, activeSlot.Space5Set) ||
                !graph.DeclareRead(passName, activeSlot.Space7Set) ||
                !DeclareSpace3Reads(graph, passName, fs, activeSlot) ||
                !graph.DeclareRead(passName, defaultIrr->GetSRV()) ||
                !graph.DeclareRead(passName, defaultPref->GetSRV()) ||
                !graph.DeclareRead(passName, defaultBRDF->GetSRV()) ||
                !graph.DeclareRead(passName, opaqueColorSRV) ||
                !graph.DeclareRead(passName, softDepthSRV) ||
                !graph.DeclareRead(passName, fogIntSRV) ||
                !graph.DeclareRead(passName, fogMediaSRV) ||
                !graph.DeclareBuffer(passName, activeSlot.ParticlesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
                !graph.DeclareBuffer(passName, activeSlot.IndicesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
                !graph.DeclareBuffer(passName, activeSlot.RibbonNodesBuffer.IsValid() ? activeSlot.RibbonNodesBuffer.AcquireLease() : m_DummyRibbonBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
                !graph.DeclareBuffer(passName, m_DummyRibbonBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
                !graph.DeclareBuffer(passName, activeSlot.HeadersBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
                !graph.DeclareBuffer(passName, activeSlot.CustomDataBuffer.IsValid() ? activeSlot.CustomDataBuffer.AcquireLease() : m_DummyCustomDataBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
                !graph.DeclareBuffer(passName, m_DummyCustomDataBuffer.AcquireLease(), RHIAccess::ShaderResourceRead)) {
                outError = "VFXTranslucentPass: failed to declare RenderGraph reads";
                return false;
            }
            if (activeSlot.RibbonIndexBuffer.IsValid() && !m_ScratchRibbonIndices.empty()) {
                if (!graph.DeclareBuffer(passName, activeSlot.RibbonIndexBuffer.AcquireLease(), RHIAccess::IndexBuffer)) {
                    outError = "VFXTranslucentPass: failed to declare ribbon index buffer read";
                    return false;
                }
            }

            bool anyGraphDraw = false;
            for (const auto& draw : m_PreparedDraws) {
                if (draw.IsOpaqueOrCutoutMesh || draw.PreTransparent != preTransparentStage) continue;
                if (resolveDrawTier(draw) != resFilter) continue;
                if (draw.IsGpuIndirect) {
                    if (!draw.GpuSpace7Set || !draw.GpuParticlesBuffer || !draw.GpuAliveIndicesBuffer || !draw.GpuIndirectArgsBuffer ||
                        !graph.DeclareRead(passName, draw.GpuSpace7Set) ||
                        !graph.DeclareBuffer(passName, draw.GpuParticlesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead) ||
                        !graph.DeclareBuffer(passName, draw.GpuAliveIndicesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead) ||
                        !graph.DeclareBuffer(passName, draw.GpuIndirectArgsBuffer->AcquireLease(), RHIAccess::ArgumentBuffer)) {
                        outError = "VFXTranslucentPass: failed to declare GPU indirect buffer reads";
                        return false;
                    }
                    if (draw.GeometryMode == VFXGeometryMode::Ribbon &&
                        (!draw.GpuRibbonNodesBuffer || !draw.GpuRibbonIndicesBuffer ||
                         !graph.DeclareBuffer(passName, draw.GpuRibbonNodesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead) ||
                         !graph.DeclareBuffer(passName, draw.GpuRibbonIndicesBuffer->AcquireLease(), RHIAccess::IndexBuffer))) {
                        outError = "VFXTranslucentPass: failed to declare GPU indirect ribbon buffer reads";
                        return false;
                    }
                }
                if (draw.GeometryMode == VFXGeometryMode::Mesh && draw.MeshView &&
                    !SceneDrawListBuilder::DeclareMesh(graph, *m_Device, passName, *draw.MeshView)) {
                    outError = "VFXTranslucentPass: failed to declare translucent mesh buffers";
                    return false;
                }
                if (draw.UseMaterialGraph && draw.GraphDrawIndex < activeSlot.GraphDraws.size()) {
                    anyGraphDraw = true;
                    const auto& gres = activeSlot.GraphDraws[draw.GraphDrawIndex];
                    for (const auto& buf : gres.ConstantBuffers) {
                        if (!graph.DeclareRead(passName, buf.GetCBV())) {
                            outError = "VFXTranslucentPass: failed to declare graph cbuffer read";
                            return false;
                        }
                    }
                    for (auto* set : gres.Sets) {
                        if (!graph.DeclareRead(passName, set)) {
                            outError = "VFXTranslucentPass: failed to declare graph descriptor set read";
                            return false;
                        }
                    }
                    for (const auto& tex : gres.Textures) {
                        if (tex && tex->GetSRV() && !graph.DeclareRead(passName, tex->GetSRV())) {
                            outError = "VFXTranslucentPass: failed to declare graph texture read";
                            return false;
                        }
                    }
                } else {
                    if (!graph.DeclareRead(passName, draw.MaterialSet) ||
                        !graph.DeclareRead(passName, draw.TextureSRV) ||
                        !graph.DeclareRead(passName, draw.NormalSRV) ||
                        !graph.DeclareRead(passName, draw.FlowMapSRV)) {
                        outError = "VFXTranslucentPass: failed to declare material descriptor reads";
                        return false;
                    }
                }
            }
            if (anyGraphDraw) {
                if ((fs.AdditiveFogCBV && !graph.DeclareRead(passName, fs.AdditiveFogCBV)) ||
                    !graph.DeclareRead(passName, fs.ShadowsPass->GetCascadedShadows().GetConstantsCBV()) ||
                    !graph.DeclareRead(passName, fs.ShadowsPass->GetLocalShadows().GetConstantsCBV()) ||
                    !graph.DeclareRead(passName, fs.ShadowsPass->GetCascadedShadows().GetSRV()) ||
                    !graph.DeclareRead(passName, fs.ShadowsPass->GetLocalShadows().GetSRV()) ||
                    (fs.ForwardPass->GetAreaLightLTC().IsValid() &&
                     !graph.DeclareRead(passName, fs.ForwardPass->GetAreaLightLTC().GetSRV()))) {
                    outError = "VFXTranslucentPass: failed to declare graph lighting reads";
                    return false;
                }
                if (fs.UseDDGI) {
                    if ((fs.DDGIIrradTex && fs.DDGIIrradTex->GetSRV() &&
                         !graph.DeclareRead(passName, fs.DDGIIrradTex->GetSRV())) ||
                        (fs.DDGIDistTex && fs.DDGIDistTex->GetSRV() &&
                         !graph.DeclareRead(passName, fs.DDGIDistTex->GetSRV()))) {
                        outError = "VFXTranslucentPass: failed to declare graph DDGI reads";
                        return false;
                    }
                }
                for (const auto& probeTex : fs.EnvCoordinator->GetActiveProbePrefilters()) {
                    if (probeTex && probeTex->IsValid() && !fs.FeedbackFilter.IsFeedbackTexture(*probeTex) &&
                        !graph.DeclareRead(passName, probeTex->GetSRV())) {
                        outError = "VFXTranslucentPass: failed to declare graph probe reads";
                        return false;
                    }
                }
                for (const auto& octTex : fs.EnvCoordinator->GetActiveProbeOctahedrals()) {
                    if (octTex && octTex->IsValid() && !fs.FeedbackFilter.IsFeedbackTexture(*octTex) &&
                        !graph.DeclareRead(passName, octTex->GetSRV())) {
                        outError = "VFXTranslucentPass: failed to declare graph octahedral probe reads";
                        return false;
                    }
                }
            }
            return true;
        };

        if (HasStageTierDraws(m_PreparedDraws, preTransparentStage, VFXRenderResolution::Full, hasHalfRes, hasQuarterRes)) {
            if (!declareAccumPassReads(targetPassName, VFXRenderResolution::Full)) {
                return false;
            }
        }

        const std::array<std::pair<VFXRenderResolution, bool>, 2> offTiers = {{
            { VFXRenderResolution::Half, hasHalfRes },
            { VFXRenderResolution::Quarter, hasQuarterRes }
        }};
        for (const auto& [res, active] : offTiers) {
            if (!active || !HasStageTierDraws(m_PreparedDraws, preTransparentStage, res, hasHalfRes, hasQuarterRes)) {
                continue;
            }
            const size_t tierIdx = (res == VFXRenderResolution::Quarter) ? 1u : 0u;
            const size_t slotIdx = (preTransparentStage ? 0u : 2u) + tierIdx;
            const auto& tierTargets = m_OffscreenTargets[tierIdx];
            if (!tierTargets.ColorTex.IsValid() || !tierTargets.LinearDepthTex.IsValid() || !tierTargets.DepthTex.IsValid() ||
                !activeSlot.OffscreenCBVBuffer.IsValid() || !activeSlot.OffscreenDSSets[slotIdx] || !activeSlot.OffscreenCompSets[slotIdx]) {
                outError = "VFXTranslucentPass: offscreen tier targets or descriptors unavailable";
                return false;
            }

            VFXOffscreenCompositeConstants offCB{};
            offCB.Projection = fs.SceneConstants.Projection;
            offCB.FullExtentAndInv = {
                static_cast<float>(width),
                static_cast<float>(height),
                1.0f / static_cast<float>(std::max(1u, width)),
                1.0f / static_cast<float>(std::max(1u, height))
            };
            offCB.OffExtentAndInv = {
                static_cast<float>(tierTargets.Width),
                static_cast<float>(tierTargets.Height),
                1.0f / static_cast<float>(std::max(1u, tierTargets.Width)),
                1.0f / static_cast<float>(std::max(1u, tierTargets.Height))
            };
            offCB.BilateralParams = { (res == VFXRenderResolution::Quarter) ? 4.0f : 2.0f, 1.5f, 0.0f, 0.0f };

            const uint32_t cbOffsetBytes = static_cast<uint32_t>(slotIdx * sizeof(VFXOffscreenCompositeConstants));
            if (!activeSlot.OffscreenCBVBuffer.UpdateData(&offCB, sizeof(offCB), cbOffsetBytes)) {
                outError = "VFXTranslucentPass: failed to upload offscreen composite constants";
                return false;
            }
            // Note: never bind LinearDepthTex into OffscreenDSSets since DepthDownsample writes LinearDepthTex as ColorAttachment
            if (!activeSlot.OffscreenDescPool.UpdateTextureRange(activeSlot.OffscreenDSSets[slotIdx], 0u, 0u, {
                    blackTex->GetSRV(), softDepthSRV, blackTex->GetSRV() }) ||
                !activeSlot.OffscreenDescPool.UpdateTextureRange(activeSlot.OffscreenCompSets[slotIdx], 0u, 0u, {
                    tierTargets.ColorTex.GetSRV(), softDepthSRV, tierTargets.LinearDepthTex.GetSRV() })) {
                outError = "VFXTranslucentPass: failed to update offscreen descriptor sets";
                return false;
            }

            const char* dsName = OffscreenDepthDSName(preTransparentStage, res);
            const char* accumName = OffscreenAccumName(preTransparentStage, res);
            const char* compName = OffscreenCompositeName(preTransparentStage, res);
            if (!graph.DeclareRead(dsName, activeSlot.OffscreenCBVBuffer.GetCBV()) ||
                !graph.DeclareRead(dsName, activeSlot.OffscreenDSSets[slotIdx]) ||
                !graph.DeclareRead(dsName, blackTex->GetSRV()) ||
                !graph.DeclareRead(dsName, softDepthSRV)) {
                outError = "VFXTranslucentPass: failed to declare offscreen depth downsample reads";
                return false;
            }
            if (!declareAccumPassReads(accumName, res)) {
                return false;
            }
            if (!graph.DeclareRead(compName, activeSlot.OffscreenCBVBuffer.GetCBV()) ||
                !graph.DeclareRead(compName, activeSlot.OffscreenCompSets[slotIdx]) ||
                !graph.DeclareRead(compName, tierTargets.ColorTex.GetSRV()) ||
                !graph.DeclareRead(compName, softDepthSRV) ||
                !graph.DeclareRead(compName, tierTargets.LinearDepthTex.GetSRV())) {
                outError = "VFXTranslucentPass: failed to declare offscreen bilateral composite reads";
                return false;
            }
        }

        return true;
    }

    bool VFXTranslucentPass::HasOpaqueMeshDraws() const {
        return std::any_of(m_PreparedDraws.begin(), m_PreparedDraws.end(), [](const VFXPreparedDrawItem& d) {
            return d.IsOpaqueOrCutoutMesh && d.ParticleCount > 0u && d.MeshView && d.MeshView->IsValid();
        });
    }

    bool VFXTranslucentPass::DeclareOpaqueMeshReads(RenderGraph& graph,
                                                      const char* passName,
                                                      const SceneFrameState& fs,
                                                      bool includeGraphDraws,
                                                      bool forVelocity) const {
        if (!HasOpaqueMeshDraws()) return true;
        if (!m_Initialized || !m_Device || !fs.ForwardPass || !fs.EnvCoordinator) return false;
        const auto& activeSlot = m_Slots[m_ActiveSlot];
        if (!activeSlot.Space7Set || !activeSlot.DrawCBVBuffer.IsValid()) return false;

        if (!graph.DeclareRead(passName, activeSlot.DrawCBVBuffer.GetCBV()) ||
            !graph.DeclareRead(passName, activeSlot.Space7Set) ||
            !graph.DeclareBuffer(passName, activeSlot.ParticlesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, activeSlot.IndicesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, activeSlot.RibbonNodesBuffer.IsValid() ? activeSlot.RibbonNodesBuffer.AcquireLease() : m_DummyRibbonBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, activeSlot.HeadersBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, activeSlot.CustomDataBuffer.IsValid() ? activeSlot.CustomDataBuffer.AcquireLease() : m_DummyCustomDataBuffer.AcquireLease(), RHIAccess::ShaderResourceRead)) {
            return false;
        }
        if (forVelocity && activeSlot.VelocityMatBuffer.IsValid()) {
            if (!graph.DeclareRead(passName, activeSlot.VelocityMatBuffer.GetCBV())) return false;
            if (activeSlot.VelocitySpace2Set && !graph.DeclareRead(passName, activeSlot.VelocitySpace2Set)) return false;
            if (m_DummyDecalHashTexture.IsValid() && !graph.DeclareRead(passName, m_DummyDecalHashTexture.GetSRV())) return false;
        }
        if (!forVelocity) {
            if (!graph.DeclareRead(passName, fs.ForwardPass->GetSceneConstantBuffer().GetCBV()) ||
                !graph.DeclareRead(passName, fs.ForwardPass->GetWindConstantBuffer().GetCBV()) ||
                !graph.DeclareRead(passName, fs.ForwardPass->GetLightBuffer().GetCBV()) ||
                !graph.DeclareRead(passName, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV()) ||
                !graph.DeclareRead(passName, m_DisabledFogCBV.GetCBV()) ||
                !graph.DeclareRead(passName, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV()) ||
                !graph.DeclareRead(passName, activeSlot.Space2Set) ||
                !graph.DeclareRead(passName, activeSlot.Space5Set) ||
                !DeclareSpace3Reads(graph, passName, fs, activeSlot)) {
                return false;
            }
        }

        for (const auto& draw : m_PreparedDraws) {
            if (!draw.IsOpaqueOrCutoutMesh || !draw.MeshView || !draw.MeshView->IsValid()) continue;
            if (draw.IsGpuIndirect) {
                if (!draw.GpuSpace7Set || !draw.GpuParticlesBuffer || !draw.GpuAliveIndicesBuffer || !draw.GpuIndirectArgsBuffer ||
                    !graph.DeclareRead(passName, draw.GpuSpace7Set) ||
                    !graph.DeclareBuffer(passName, draw.GpuParticlesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead) ||
                    !graph.DeclareBuffer(passName, draw.GpuAliveIndicesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead) ||
                    !graph.DeclareBuffer(passName, draw.GpuIndirectArgsBuffer->AcquireLease(), RHIAccess::ArgumentBuffer)) {
                    return false;
                }
            }
            if (!SceneDrawListBuilder::DeclareMesh(graph, *m_Device, passName, *draw.MeshView)) return false;
            if (includeGraphDraws && draw.UseMaterialGraph && draw.GraphDrawIndex < activeSlot.GraphDraws.size()) {
                const auto& gres = activeSlot.GraphDraws[draw.GraphDrawIndex];
                for (const auto& buf : gres.ConstantBuffers) {
                    if (!graph.DeclareRead(passName, buf.GetCBV())) return false;
                }
                for (auto* set : gres.Sets) {
                    if (!graph.DeclareRead(passName, set)) return false;
                }
                for (const auto& tex : gres.Textures) {
                    if (tex && tex->GetSRV() && !graph.DeclareRead(passName, tex->GetSRV())) return false;
                }
            } else {
                if (!graph.DeclareRead(passName, draw.MaterialSet) ||
                    !graph.DeclareRead(passName, draw.TextureSRV) ||
                    !graph.DeclareRead(passName, draw.NormalSRV) ||
                    !graph.DeclareRead(passName, draw.FlowMapSRV)) {
                    return false;
                }
            }
        }
        return true;
    }

    bool VFXTranslucentPass::RecordOpaqueMeshDraws(RHICommandBuffer& commands,
                                                     PassRecorder& recorder,
                                                     SceneFrameState& fs,
                                                     nri::Format colorFormat,
                                                     nri::Format depthFormat,
                                                     uint8_t sampleCount,
                                                     bool reflectionTerms,
                                                     bool sssTerms,
                                                     bool reverseWinding,
                                                     uint32_t& drawCallCount,
                                                     bool depthEqual) {
        if (!HasOpaqueMeshDraws()) return true;
        if (!m_Initialized || !fs.ForwardPass || !fs.EnvCoordinator) return false;
        auto& activeSlot = m_Slots[m_ActiveSlot];

        const RHIPipelineLayout* currentLayout = nullptr;
        nri::Pipeline* currentPipeline = nullptr;
        nri::DescriptorSet* currentSpace7Set = activeSlot.Space7Set;
        auto bindBuiltinOpaqueGlobals = [&]() -> bool {
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
            activeSlot.DescriptorPool.Bind(commands.GetNative());
            commands.SetRootDescriptor(1u, fs.ForwardPass->GetSceneConstantBuffer().GetCBV());
            commands.SetRootDescriptor(2u, fs.ForwardPass->GetLightBuffer().GetCBV());
            commands.SetRootDescriptor(3u, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV());
            commands.SetRootDescriptor(4u, m_DisabledFogCBV.GetCBV());
            commands.SetRootDescriptor(5u, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV());
            currentLayout = &m_PipelineLayout;
            currentSpace7Set = activeSlot.Space7Set;
            return recorder.BindDescriptor(1u, activeSlot.Space2Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(2u, activeSlot.Space5Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(3u, activeSlot.Space7Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(4u, activeSlot.Space3Set, nri::BindPoint::GRAPHICS);
        };

        for (const auto& draw : m_PreparedDraws) {
            if (!draw.IsOpaqueOrCutoutMesh || draw.ParticleCount == 0u || !draw.MeshView || !draw.MeshView->IsValid()) continue;

            if (draw.UseMaterialGraph && draw.GraphDrawIndex < activeSlot.GraphDraws.size()) {
                const auto& gres = activeSlot.GraphDraws[draw.GraphDrawIndex];
                nri::Pipeline* gpipe = (gres.Generation && gres.Layout)
                    ? CreateCustomMaterialParticlePipeline(
                        *gres.Generation, draw.BlendMode, colorFormat, depthFormat, sampleCount,
                        false, VFXGeometryMode::Mesh, false, draw.Cull, !depthEqual, reflectionTerms, sssTerms, reverseWinding)
                    : nullptr;
                if (gpipe && gres.Layout) {
                    commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *gres.Layout);
                    activeSlot.GraphDescriptorPool.Bind(commands.GetNative());
                    for (size_t i = 0; i < gres.Sets.size(); ++i) {
                        if (!recorder.BindDescriptor(static_cast<uint32_t>(i), gres.Sets[i], nri::BindPoint::GRAPHICS)) {
                            return false;
                        }
                    }
                    commands.SetPipeline(gpipe);
                    draw.MeshView->Bind(commands);
                    if (draw.IsGpuIndirect && draw.GpuIndirectArgsBuffer) {
                        (void)commands.RecordDrawIndexedIndirect(
                            *draw.GpuIndirectArgsBuffer, 0ull, 1u, static_cast<uint32_t>(sizeof(nri::DrawIndexedDesc)));
                    } else {
                        draw.MeshView->Draw(commands, draw.ParticleCount);
                    }
                    currentLayout = gres.Layout;
                    currentPipeline = gpipe;
                    drawCallCount += 1u;
                    m_LastDrawCallCount += 1u;
                    m_LastRenderedParticleCount += draw.ParticleCount;
                    continue;
                }
            }

            if (currentLayout != &m_PipelineLayout) {
                if (!bindBuiltinOpaqueGlobals()) return false;
                currentPipeline = nullptr;
            }
            nri::DescriptorSet* targetSpace7 = (draw.IsGpuIndirect && draw.GpuSpace7Set) ? draw.GpuSpace7Set : activeSlot.Space7Set;
            if (targetSpace7 != currentSpace7Set) {
                if (!recorder.BindDescriptor(3u, targetSpace7, nri::BindPoint::GRAPHICS)) return false;
                currentSpace7Set = targetSpace7;
            }
            nri::Pipeline* pipeline = GetOrCreatePipeline(
                draw.BlendMode, colorFormat, depthFormat, sampleCount,
                false, VFXGeometryMode::Mesh, false, draw.Cull, !depthEqual,
                reflectionTerms, sssTerms, reverseWinding, false, depthEqual);
            if (!pipeline) return false;
            if (pipeline != currentPipeline) {
                commands.SetPipeline(pipeline);
                currentPipeline = pipeline;
            }
            commands.SetRootDescriptor(0u, activeSlot.DrawCBVBuffer.GetCBV(), draw.DrawCBOffsetBytes);
            if (!recorder.BindDescriptor(0u, draw.MaterialSet, nri::BindPoint::GRAPHICS)) return false;
            draw.MeshView->Bind(commands);
            if (draw.IsGpuIndirect && draw.GpuIndirectArgsBuffer) {
                (void)commands.RecordDrawIndexedIndirect(
                    *draw.GpuIndirectArgsBuffer, 0ull, 1u, static_cast<uint32_t>(sizeof(nri::DrawIndexedDesc)));
            } else {
                draw.MeshView->Draw(commands, draw.ParticleCount);
            }
            drawCallCount += 1u;
            m_LastDrawCallCount += 1u;
            m_LastRenderedParticleCount += draw.ParticleCount;
        }
        return commands.IsRecording();
    }

    bool VFXTranslucentPass::RecordOpaqueMeshReceiverPrepDraws(RHI::RHICommandBuffer& commands,
                                                                 PassRecorder& recorder,
                                                                 SceneFrameState& fs,
                                                                 nri::Format depthFormat,
                                                                 uint8_t sampleCount,
                                                                 bool reverseWinding,
                                                                 uint32_t& drawCallCount) {
        if (!HasOpaqueMeshDraws()) return true;
        if (!m_Initialized || !fs.ForwardPass || !fs.EnvCoordinator) return false;
        auto& activeSlot = m_Slots[m_ActiveSlot];

        bool globalsBound = false;
        nri::Pipeline* currentPipeline = nullptr;
        nri::DescriptorSet* currentSpace7Set = activeSlot.Space7Set;

        for (const auto& draw : m_PreparedDraws) {
            if (!draw.IsOpaqueOrCutoutMesh || draw.ParticleCount == 0u || !draw.MeshView || !draw.MeshView->IsValid()) continue;
            if (draw.UseMaterialGraph) continue;

            if (!globalsBound) {
                commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
                activeSlot.DescriptorPool.Bind(commands.GetNative());
                commands.SetRootDescriptor(1u, fs.ForwardPass->GetSceneConstantBuffer().GetCBV());
                commands.SetRootDescriptor(2u, fs.ForwardPass->GetLightBuffer().GetCBV());
                commands.SetRootDescriptor(3u, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV());
                commands.SetRootDescriptor(4u, m_DisabledFogCBV.GetCBV());
                commands.SetRootDescriptor(5u, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV());
                if (!recorder.BindDescriptor(1u, activeSlot.Space2Set, nri::BindPoint::GRAPHICS) ||
                    !recorder.BindDescriptor(2u, activeSlot.Space5Set, nri::BindPoint::GRAPHICS) ||
                    !recorder.BindDescriptor(3u, activeSlot.Space7Set, nri::BindPoint::GRAPHICS) ||
                    !recorder.BindDescriptor(4u, activeSlot.Space3Set, nri::BindPoint::GRAPHICS)) {
                    return false;
                }
                globalsBound = true;
            }
            nri::DescriptorSet* targetSpace7 = (draw.IsGpuIndirect && draw.GpuSpace7Set) ? draw.GpuSpace7Set : activeSlot.Space7Set;
            if (targetSpace7 != currentSpace7Set) {
                if (!recorder.BindDescriptor(3u, targetSpace7, nri::BindPoint::GRAPHICS)) return false;
                currentSpace7Set = targetSpace7;
            }
            nri::Pipeline* pipeline = GetOrCreatePipeline(
                draw.BlendMode, nri::Format::RGBA16_SFLOAT, depthFormat, sampleCount,
                false, VFXGeometryMode::Mesh, false, draw.Cull, true,
                false, false, reverseWinding, true, false);
            if (!pipeline) return false;
            if (pipeline != currentPipeline) {
                commands.SetPipeline(pipeline);
                currentPipeline = pipeline;
            }
            commands.SetRootDescriptor(0u, activeSlot.DrawCBVBuffer.GetCBV(), draw.DrawCBOffsetBytes);
            if (!recorder.BindDescriptor(0u, draw.MaterialSet, nri::BindPoint::GRAPHICS)) return false;
            draw.MeshView->Bind(commands);
            if (draw.IsGpuIndirect && draw.GpuIndirectArgsBuffer) {
                (void)commands.RecordDrawIndexedIndirect(
                    *draw.GpuIndirectArgsBuffer, 0ull, 1u, static_cast<uint32_t>(sizeof(nri::DrawIndexedDesc)));
            } else {
                draw.MeshView->Draw(commands, draw.ParticleCount);
            }
            drawCallCount += 1u;
        }
        return commands.IsRecording();
    }

    bool VFXTranslucentPass::RecordOpaqueMeshNormalDraws(RHICommandBuffer& commands,
                                                           PassRecorder& recorder,
                                                           SceneFrameState& fs,
                                                           nri::Format normalFormat,
                                                           nri::Format depthFormat,
                                                           uint8_t sampleCount,
                                                           bool useGTAO,
                                                           bool reverseWinding,
                                                           uint32_t& drawCallCount) {
        if (!HasOpaqueMeshDraws()) return true;
        if (!m_Initialized || !fs.ForwardPass || !fs.EnvCoordinator) return false;
        auto& activeSlot = m_Slots[m_ActiveSlot];

        const RHIPipelineLayout* currentLayout = nullptr;
        nri::Pipeline* currentPipeline = nullptr;
        nri::DescriptorSet* currentSpace7Set = activeSlot.Space7Set;
        auto bindBuiltinNormalGlobals = [&]() -> bool {
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
            activeSlot.DescriptorPool.Bind(commands.GetNative());
            commands.SetRootDescriptor(1u, fs.ForwardPass->GetSceneConstantBuffer().GetCBV());
            commands.SetRootDescriptor(2u, fs.ForwardPass->GetLightBuffer().GetCBV());
            commands.SetRootDescriptor(3u, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV());
            commands.SetRootDescriptor(4u, m_DisabledFogCBV.GetCBV());
            commands.SetRootDescriptor(5u, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV());
            currentLayout = &m_PipelineLayout;
            currentSpace7Set = activeSlot.Space7Set;
            return recorder.BindDescriptor(1u, activeSlot.Space2Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(2u, activeSlot.Space5Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(3u, activeSlot.Space7Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(4u, activeSlot.Space3Set, nri::BindPoint::GRAPHICS);
        };

        for (const auto& draw : m_PreparedDraws) {
            if (!draw.IsOpaqueOrCutoutMesh || draw.ParticleCount == 0u || !draw.MeshView || !draw.MeshView->IsValid()) continue;

            if (draw.UseMaterialGraph && draw.GraphDrawIndex < activeSlot.GraphDraws.size()) {
                const auto& gres = activeSlot.GraphDraws[draw.GraphDrawIndex];
                nri::Pipeline* normPipe = (gres.Generation && gres.Layout && gres.Generation->HasParticleNormalPass)
                    ? CreateCustomMaterialParticlePipeline(
                        *gres.Generation, draw.BlendMode, normalFormat, depthFormat, sampleCount,
                        false, VFXGeometryMode::Mesh, true, draw.Cull, useGTAO, false, false, reverseWinding)
                    : nullptr;
                if (normPipe && gres.Layout) {
                    commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *gres.Layout);
                    activeSlot.GraphDescriptorPool.Bind(commands.GetNative());
                    for (size_t i = 0; i < gres.Sets.size(); ++i) {
                        if (!recorder.BindDescriptor(static_cast<uint32_t>(i), gres.Sets[i], nri::BindPoint::GRAPHICS)) {
                            return false;
                        }
                    }
                    commands.SetPipeline(normPipe);
                    draw.MeshView->Bind(commands);
                    draw.MeshView->Draw(commands, draw.ParticleCount);
                    currentLayout = gres.Layout;
                    currentPipeline = normPipe;
                    drawCallCount += 1u;
                    continue;
                }
            }

            if (currentLayout != &m_PipelineLayout) {
                if (!bindBuiltinNormalGlobals()) return false;
                currentPipeline = nullptr;
            }
            nri::DescriptorSet* targetSpace7 = (draw.IsGpuIndirect && draw.GpuSpace7Set) ? draw.GpuSpace7Set : activeSlot.Space7Set;
            if (targetSpace7 != currentSpace7Set) {
                if (!recorder.BindDescriptor(3u, targetSpace7, nri::BindPoint::GRAPHICS)) return false;
                currentSpace7Set = targetSpace7;
            }
            nri::Pipeline* pipeline = GetOrCreatePipeline(
                draw.BlendMode, normalFormat, depthFormat, sampleCount,
                false, VFXGeometryMode::Mesh, true, draw.Cull, useGTAO, false, false, reverseWinding);
            if (!pipeline) return false;
            if (pipeline != currentPipeline) {
                commands.SetPipeline(pipeline);
                currentPipeline = pipeline;
            }
            commands.SetRootDescriptor(0u, activeSlot.DrawCBVBuffer.GetCBV(), draw.DrawCBOffsetBytes);
            if (!recorder.BindDescriptor(0u, draw.MaterialSet, nri::BindPoint::GRAPHICS)) return false;
            draw.MeshView->Bind(commands);
            if (draw.IsGpuIndirect && draw.GpuIndirectArgsBuffer) {
                (void)commands.RecordDrawIndexedIndirect(
                    *draw.GpuIndirectArgsBuffer, 0ull, 1u, static_cast<uint32_t>(sizeof(nri::DrawIndexedDesc)));
            } else {
                draw.MeshView->Draw(commands, draw.ParticleCount);
            }
            drawCallCount += 1u;
        }
        return commands.IsRecording();
    }

    bool VFXTranslucentPass::RecordOpaqueMeshVelocityDraws(RHICommandBuffer& commands,
                                                             PassRecorder& recorder,
                                                             SceneFrameState& fs,
                                                             nri::Descriptor* velocitySceneCBV,
                                                             nri::Format depthFormat,
                                                             bool reverseWinding,
                                                             uint32_t& drawCallCount) {
        (void)fs;
        if (!HasOpaqueMeshDraws()) return true;
        if (!m_Initialized || !velocitySceneCBV || !m_VelocityParticlePipelineLayout.IsValid()) return false;
        auto& activeSlot = m_Slots[m_ActiveSlot];

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_VelocityParticlePipelineLayout);
        activeSlot.DescriptorPool.Bind(commands.GetNative());
        commands.SetRootDescriptor(0u, velocitySceneCBV);
        if (!recorder.BindDescriptor(1u, activeSlot.Space7Set, nri::BindPoint::GRAPHICS) ||
            !recorder.BindDescriptor(2u, activeSlot.VelocitySpace2Set, nri::BindPoint::GRAPHICS)) {
            return false;
        }

        nri::Pipeline* currentPipeline = nullptr;
        nri::DescriptorSet* currentSpace7Set = activeSlot.Space7Set;
        for (const auto& draw : m_PreparedDraws) {
            if (!draw.IsOpaqueOrCutoutMesh || draw.ParticleCount == 0u || !draw.MeshView || !draw.MeshView->IsValid()) continue;
            nri::DescriptorSet* targetSpace7 = (draw.IsGpuIndirect && draw.GpuSpace7Set) ? draw.GpuSpace7Set : activeSlot.Space7Set;
            if (targetSpace7 != currentSpace7Set) {
                if (!recorder.BindDescriptor(1u, targetSpace7, nri::BindPoint::GRAPHICS)) return false;
                currentSpace7Set = targetSpace7;
            }
            nri::Pipeline* pipeline = GetOrCreateVelocityMeshPipeline(depthFormat, draw.Cull, reverseWinding);
            if (!pipeline) return false;
            if (pipeline != currentPipeline) {
                commands.SetPipeline(pipeline);
                currentPipeline = pipeline;
            }
            commands.SetRootDescriptor(1u, activeSlot.VelocityMatBuffer.GetCBV(), draw.VelocityMatSliceOffset);
            commands.SetRootDescriptor(2u, activeSlot.DrawCBVBuffer.GetCBV(), draw.DrawCBOffsetBytes);
            if (!recorder.BindDescriptor(0u, draw.MaterialSet, nri::BindPoint::GRAPHICS)) return false;
            draw.MeshView->Bind(commands);
            if (draw.IsGpuIndirect && draw.GpuIndirectArgsBuffer) {
                (void)commands.RecordDrawIndexedIndirect(
                    *draw.GpuIndirectArgsBuffer, 0ull, 1u, static_cast<uint32_t>(sizeof(nri::DrawIndexedDesc)));
            } else {
                draw.MeshView->Draw(commands, draw.ParticleCount);
            }
            drawCallCount += 1u;
        }
        return commands.IsRecording();
    }

} // namespace Kite::Passes
