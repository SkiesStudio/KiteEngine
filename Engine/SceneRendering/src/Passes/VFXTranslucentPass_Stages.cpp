#include "VFXTranslucentPassInternal.hpp"

namespace Kite::Passes {
    using namespace Kite::RHI;
    using namespace Kite::Passes::Detail;


    bool VFXTranslucentPass::DeclareReactiveReads(RenderGraph& graph,
                                                    const char* passName,
                                                    const SceneFrameState& fs) const {
        if (m_PreparedDraws.empty() || !m_Initialized || !fs.ForwardPass || !fs.EnvCoordinator) return true;
        const auto& activeSlot = m_Slots[m_ActiveSlot];
        if (!activeSlot.Space2Set || !activeSlot.Space5Set || !activeSlot.Space7Set) return true;

        nri::Descriptor* fogCBV = (fs.UseFog && fs.TransparentFogCBV)
            ? fs.TransparentFogCBV : m_DisabledFogCBV.GetCBV();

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
            !graph.DeclareBuffer(passName, activeSlot.ParticlesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, activeSlot.IndicesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, m_DummyRibbonBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, activeSlot.HeadersBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, activeSlot.CustomDataBuffer.IsValid() ? activeSlot.CustomDataBuffer.AcquireLease() : m_DummyCustomDataBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, m_DummyCustomDataBuffer.AcquireLease(), RHIAccess::ShaderResourceRead)) {
            return false;
        }
        for (const auto& draw : m_PreparedDraws) {
            if (draw.IsOpaqueOrCutoutMesh) continue;
            if (draw.IsGpuIndirect) {
                if (!draw.GpuSpace7Set || !draw.GpuParticlesBuffer || !draw.GpuAliveIndicesBuffer || !draw.GpuIndirectArgsBuffer ||
                    !graph.DeclareRead(passName, draw.GpuSpace7Set) ||
                    !graph.DeclareBuffer(passName, draw.GpuParticlesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead) ||
                    !graph.DeclareBuffer(passName, draw.GpuAliveIndicesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead) ||
                    !graph.DeclareBuffer(passName, draw.GpuIndirectArgsBuffer->AcquireLease(), RHIAccess::ArgumentBuffer)) {
                    return false;
                }
                if (draw.GeometryMode == VFXGeometryMode::Ribbon &&
                    (!draw.GpuRibbonNodesBuffer || !draw.GpuRibbonIndicesBuffer ||
                     !graph.DeclareBuffer(passName, draw.GpuRibbonNodesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead) ||
                     !graph.DeclareBuffer(passName, draw.GpuRibbonIndicesBuffer->AcquireLease(), RHIAccess::IndexBuffer))) {
                    return false;
                }
            }
            if (draw.UseMaterialGraph && draw.GraphDrawIndex < activeSlot.GraphDraws.size()) {
                const auto& gres = activeSlot.GraphDraws[draw.GraphDrawIndex];
                if (gres.ReactivePipeline) {
                    for (const auto& buf : gres.ConstantBuffers) {
                        if (!graph.DeclareRead(passName, buf.GetCBV())) return false;
                    }
                    for (auto* set : gres.Sets) {
                        if (!graph.DeclareRead(passName, set)) return false;
                    }
                    for (const auto& tex : gres.Textures) {
                        if (tex && tex->GetSRV() && !graph.DeclareRead(passName, tex->GetSRV())) return false;
                    }
                    continue;
                }
            }
            if (!graph.DeclareRead(passName, draw.MaterialSet) ||
                !graph.DeclareRead(passName, draw.TextureSRV) ||
                !graph.DeclareRead(passName, draw.NormalSRV) ||
                !graph.DeclareRead(passName, draw.FlowMapSRV)) {
                return false;
            }
        }
        return true;
    }

    bool VFXTranslucentPass::RecordReactiveDraws(RHICommandBuffer& commands,
                                                   PassRecorder& recorder,
                                                   SceneFrameState& fs,
                                                   nri::Format depthFormat,
                                                   uint8_t sampleCount,
                                                   uint32_t& drawCallCount) {
        if (m_PreparedDraws.empty()) return true;
        if (!m_Initialized || !fs.ForwardPass || !fs.EnvCoordinator) return false;
        auto& activeSlot = m_Slots[m_ActiveSlot];

        nri::Pipeline* pipeline = GetOrCreatePipeline(
            VFXBlendMode::AlphaBlend, nri::Format::R8_UNORM, depthFormat, sampleCount, true);
        if (!pipeline) return false;

        commands.SetPipeline(pipeline);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
        activeSlot.DescriptorPool.Bind(commands.GetNative());

        nri::Descriptor* fogCBV = (fs.UseFog && fs.TransparentFogCBV)
            ? fs.TransparentFogCBV : m_DisabledFogCBV.GetCBV();
        commands.SetRootDescriptor(1u, fs.ForwardPass->GetSceneConstantBuffer().GetCBV());
        commands.SetRootDescriptor(2u, fs.ForwardPass->GetLightBuffer().GetCBV());
        commands.SetRootDescriptor(3u, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV());
        commands.SetRootDescriptor(4u, fogCBV);
        commands.SetRootDescriptor(5u, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV());

        if (!recorder.BindDescriptor(1u, activeSlot.Space2Set, nri::BindPoint::GRAPHICS) ||
            !recorder.BindDescriptor(2u, activeSlot.Space5Set, nri::BindPoint::GRAPHICS) ||
            !recorder.BindDescriptor(3u, activeSlot.Space7Set, nri::BindPoint::GRAPHICS) ||
            !recorder.BindDescriptor(4u, activeSlot.Space3Set, nri::BindPoint::GRAPHICS)) {
            return false;
        }
        commands.SetIndexBuffer(m_QuadIndexBuffer, 0u, nri::IndexType::UINT16);

        const RHIPipelineLayout* activeLayout = &m_PipelineLayout;
        nri::Pipeline* activePipeline = nullptr;
        nri::Buffer* boundIB = nullptr;
        nri::IndexType boundIT = nri::IndexType::UINT16;
        nri::DescriptorSet* currentSpace7Set = activeSlot.Space7Set;
        auto bindBuiltinGlobals = [&]() -> bool {
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
            activeSlot.DescriptorPool.Bind(commands.GetNative());
            commands.SetRootDescriptor(1u, fs.ForwardPass->GetSceneConstantBuffer().GetCBV());
            commands.SetRootDescriptor(2u, fs.ForwardPass->GetLightBuffer().GetCBV());
            commands.SetRootDescriptor(3u, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV());
            commands.SetRootDescriptor(4u, fogCBV);
            commands.SetRootDescriptor(5u, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV());
            activeLayout = &m_PipelineLayout;
            currentSpace7Set = activeSlot.Space7Set;
            return recorder.BindDescriptor(1u, activeSlot.Space2Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(2u, activeSlot.Space5Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(3u, activeSlot.Space7Set, nri::BindPoint::GRAPHICS) &&
                   recorder.BindDescriptor(4u, activeSlot.Space3Set, nri::BindPoint::GRAPHICS);
        };

        for (const auto& draw : m_PreparedDraws) {
            if (draw.IsOpaqueOrCutoutMesh) continue;
            const uint32_t itemCount = (draw.GeometryMode == VFXGeometryMode::Ribbon) ? draw.RibbonIndexCount : draw.ParticleCount;
            if (itemCount == 0u) continue;
            if (draw.UseMaterialGraph && draw.GraphDrawIndex < activeSlot.GraphDraws.size()) {
                const auto& gres = activeSlot.GraphDraws[draw.GraphDrawIndex];
                nri::Pipeline* rPipe = gres.ReactivePipeline;
                if (draw.GeometryMode != VFXGeometryMode::Billboard && gres.Generation && gres.Layout) {
                    rPipe = CreateCustomMaterialParticlePipeline(
                        *gres.Generation, draw.BlendMode, nri::Format::R8_UNORM, depthFormat, sampleCount, true,
                        draw.GeometryMode);
                }
                if (rPipe && gres.Layout) {
                    commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *gres.Layout);
                    activeSlot.GraphDescriptorPool.Bind(commands.GetNative());
                    for (size_t i = 0; i < gres.Sets.size(); ++i) {
                        if (!recorder.BindDescriptor(static_cast<uint32_t>(i), gres.Sets[i], nri::BindPoint::GRAPHICS)) return false;
                    }
                    commands.SetPipeline(rPipe);
                    RecordGeometryDraw(commands, draw, m_QuadIndexBuffer, activeSlot.RibbonIndexBuffer, boundIB, boundIT);
                    activeLayout = gres.Layout;
                    activePipeline = rPipe;
                    drawCallCount += 1u;
                    continue;
                }
            }
            if (activeLayout != &m_PipelineLayout) {
                if (!bindBuiltinGlobals()) return false;
            }
            nri::DescriptorSet* targetSpace7 = (draw.IsGpuIndirect && draw.GpuSpace7Set) ? draw.GpuSpace7Set : activeSlot.Space7Set;
            if (targetSpace7 != currentSpace7Set) {
                if (!recorder.BindDescriptor(3u, targetSpace7, nri::BindPoint::GRAPHICS)) return false;
                currentSpace7Set = targetSpace7;
            }
            nri::Pipeline* reactivePipe = GetOrCreatePipeline(
                VFXBlendMode::AlphaBlend, nri::Format::R8_UNORM, depthFormat, sampleCount, true,
                draw.GeometryMode, false, draw.Cull, false);
            if (!reactivePipe) return false;
            if (activePipeline != reactivePipe) {
                commands.SetPipeline(reactivePipe);
                activePipeline = reactivePipe;
            }
            commands.SetRootDescriptor(0u, activeSlot.DrawCBVBuffer.GetCBV(), draw.DrawCBOffsetBytes);
            if (!recorder.BindDescriptor(0u, draw.MaterialSet, nri::BindPoint::GRAPHICS)) return false;
            RecordGeometryDraw(commands, draw, m_QuadIndexBuffer, activeSlot.RibbonIndexBuffer, boundIB, boundIT);
            drawCallCount += 1u;
        }
        return commands.IsRecording();
    }

    RenderPassResult VFXTranslucentPass::StagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->IsInitialized()) {
            return RenderPassResult::Failed("VFXTranslucent: uninitialized");
        }
        if (!m_Binding.has_value() || !m_Binding->Enabled || !m_Binding->FrameState) {
            return {RenderPassStatus::Disabled, m_PreTransparent ? "VFXTranslucentPre: disabled" : "VFXTranslucent: disabled"};
        }
        if (!context.World || !context.Camera || !context.Settings || !context.View ||
            !context.Graph || !context.Commands || !context.Commands->IsRecording()) {
            return RenderPassResult::Failed("VFXTranslucent: incomplete active frame context");
        }
        return {};
    }

    void VFXTranslucentPass::StagePass::Declare(RenderGraph& graph) {
        m_ActiveHalfRes = false;
        m_ActiveQuarterRes = false;
        if (!m_Binding.has_value() || !m_Binding->Enabled) return;
        const auto& b = *m_Binding;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        if (b.CopyDepth) {
            graph.AddPass("VFXDepthCopy", {
                {b.SceneDepth, Layout::CopySource},
                {b.SoftDepth, Layout::CopyDest, Access::Write}});
        }

        auto appendSharedShaderReads = [&](std::vector<RenderGraph::Use>& u) {
            if (b.UseSoftDepth) {
                u.push_back({b.SoftDepth, Layout::ShaderResource});
            }
            if (b.UseFog) {
                u.push_back({b.FogIntegrated, Layout::ShaderResource});
                u.push_back({b.FogResolved, Layout::ShaderResource});
            }
            if (b.FrameState) {
                if (b.FrameState->Shadows.SampledCascadeAtlas) {
                    u.push_back({b.FrameState->Shadows.CascadeAtlas, Layout::ShaderResource});
                }
                if (b.FrameState->Shadows.SampledLocalAtlas) {
                    u.push_back({b.FrameState->Shadows.LocalShadowAtlas, Layout::ShaderResource});
                }
                if (b.FrameState->UseDDGI) {
                    u.push_back({b.DDGIOutput, Layout::ShaderResource});
                    u.push_back({b.DDGIDistanceOutput, Layout::ShaderResource});
                }
            }
        };

        const bool allowOffscreen = m_Owner && b.SampleCount == 1u && b.UseSoftDepth &&
            b.SoftDepthTexture && b.SoftDepthTexture->IsValid() && b.SoftDepthTexture->GetSRV() &&
            (b.ViewportPixelRect.IsEmpty() || b.ViewportPixelRect.IsFullTarget(b.Width, b.Height));
        m_ActiveHalfRes = allowOffscreen && b.HasHalfRes &&
            m_Owner->EnsureOffscreenTierTargets(VFXRenderResolution::Half, b.Width, b.Height);
        m_ActiveQuarterRes = allowOffscreen && b.HasQuarterRes &&
            m_Owner->EnsureOffscreenTierTargets(VFXRenderResolution::Quarter, b.Width, b.Height);

        const std::array<std::pair<VFXRenderResolution, bool>, 2> offTiers = {{
            { VFXRenderResolution::Half, m_ActiveHalfRes },
            { VFXRenderResolution::Quarter, m_ActiveQuarterRes }
        }};
        for (const auto& [res, active] : offTiers) {
            if (!active) continue;
            const size_t tierIdx = (res == VFXRenderResolution::Quarter) ? 1u : 0u;
            const auto& t = m_Owner->m_OffscreenTargets[tierIdx];
            const char* tierTag = (res == VFXRenderResolution::Quarter) ? "Quarter" : "Half";
            const char* stageTag = m_PreTransparent ? "Pre" : "Post";
            const auto colRes = graph.Import(std::string("VFXOffColor_") + stageTag + "_" + tierTag, t.ColorTex.GetNative(), false);
            const auto linRes = graph.Import(std::string("VFXOffLinDepth_") + stageTag + "_" + tierTag, t.LinearDepthTex.GetNative(), false);
            const auto depRes = graph.Import(std::string("VFXOffDepth_") + stageTag + "_" + tierTag, t.DepthTex.GetNative(), false);

            graph.AddPass(OffscreenDepthDSName(m_PreTransparent, res), {
                {b.SoftDepth, Layout::ShaderResource},
                {linRes, Layout::ColorAttachment, Access::Write, Load::Clear},
                {depRes, Layout::DepthStencilWrite, Access::Write, Load::Clear}
            });

            std::vector<RenderGraph::Use> accumUses{
                {colRes, Layout::ColorAttachment, Access::Write, Load::Clear},
                {depRes, Layout::DepthStencilWrite, Access::Write, Load::Load}
            };
            appendSharedShaderReads(accumUses);
            graph.AddPass(OffscreenAccumName(m_PreTransparent, res), std::move(accumUses));

            graph.AddPass(OffscreenCompositeName(m_PreTransparent, res), {
                {b.SceneColor, Layout::ColorAttachment, Access::Write, Load::Load},
                {colRes, Layout::ShaderResource},
                {linRes, Layout::ShaderResource},
                {b.SoftDepth, Layout::ShaderResource}
            });
        }

        std::vector<RenderGraph::Use> uses{{b.SceneColor, Layout::ColorAttachment, Access::Write, Load::Load}};
        if (b.SceneDepthDSV) {
            uses.push_back({b.SceneDepth, Layout::DepthStencilWrite, Access::Write, Load::Load});
        }
        appendSharedShaderReads(uses);
        graph.AddPass(GetName(), std::move(uses));
    }

    RenderPassResult VFXTranslucentPass::StagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !m_Binding.has_value() || !m_Binding->Enabled || !m_Binding->FrameState) {
            return RenderPassResult::Failed("VFXTranslucent: missing frame binding");
        }
        m_Recorder.Reset(&context);
        const auto& b = *m_Binding;
        auto& fs = *b.FrameState;

        if (!fs.PrepareSceneQueues(*context.Graph)) {
            return RenderPassResult::Failed(fs.QueuesPrepareError.empty()
                ? "VFXTranslucent: queue preparation failed"
                : fs.QueuesPrepareError);
        }

        std::string prepError;
        if (!m_Owner->PrepareViewData(
                *context.Graph, fs, GetName(), m_PreTransparent,
                b.UseSoftDepth, b.UseFog, b.SoftDepthTexture, b.Width, b.Height,
                *context.View, prepError, m_ActiveHalfRes, m_ActiveQuarterRes)) {
            return RenderPassResult::Failed(prepError.empty() ? "VFXTranslucent: prepare failed" : prepError);
        }
        return {};
    }

    RenderPassResult VFXTranslucentPass::StagePass::Record(const RenderPassContext& context) {
        if (!m_Owner || !m_Binding.has_value() || !m_Binding->FrameState || !context.Commands) {
            return RenderPassResult::Failed("VFXTranslucent: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        const auto& b = *m_Binding;
        auto& fs = *b.FrameState;
        auto& commands = *context.Commands;

        if (b.CopyDepth) {
            if (!m_Recorder.BeginPass("VFXDepthCopy") || !b.SoftDepthTexture || !b.SceneDepthTexture) {
                return RenderPassResult::Failed("VFXDepthCopy: recording failed");
            }
            commands.CopyTexture(*b.SoftDepthTexture->GetNative(), nullptr, *b.SceneDepthTexture, nullptr);
        }

        auto& activeSlot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];
        nri::Descriptor* fogCBV = (b.UseFog && fs.TransparentFogCBV)
            ? fs.TransparentFogCBV : m_Owner->m_DisabledFogCBV.GetCBV();

        const std::array<std::pair<VFXRenderResolution, bool>, 2> offTiers = {{
            { VFXRenderResolution::Half, m_ActiveHalfRes },
            { VFXRenderResolution::Quarter, m_ActiveQuarterRes }
        }};
        for (const auto& [res, active] : offTiers) {
            if (!active) continue;
            const char* dsName = OffscreenDepthDSName(m_PreTransparent, res);
            const char* accumName = OffscreenAccumName(m_PreTransparent, res);
            const char* compName = OffscreenCompositeName(m_PreTransparent, res);
            const size_t tierIdx = (res == VFXRenderResolution::Quarter) ? 1u : 0u;
            const size_t slotIdx = (m_PreTransparent ? 0u : 2u) + tierIdx;
            const auto& t = m_Owner->m_OffscreenTargets[tierIdx];
            const bool hasTierDraws = HasStageTierDraws(
                m_Owner->m_PreparedDraws, m_PreTransparent, res, m_ActiveHalfRes, m_ActiveQuarterRes);

            // 1. Depth Downsample
            if (!m_Recorder.BeginPass(dsName)) {
                return RenderPassResult::Failed("VFXOffscreenDepthDS: begin pass failed");
            }
            if (hasTierDraws) {
                nri::Pipeline* dsPipe = m_Owner->GetOrCreateOffscreenDepthDownsamplePipeline();
                if (!dsPipe) {
                    return RenderPassResult::Failed("VFXOffscreenDepthDS: pipeline creation failed");
                }
                nri::AttachmentDesc linAtt{};
                linAtt.descriptor = t.LinearDepthTex.GetRTV();
                linAtt.loadOp = nri::LoadOp::CLEAR;
                linAtt.storeOp = nri::StoreOp::STORE;
                linAtt.clearValue.color.f = { 65000.0f, 65000.0f, 0.0f, 1.0f };
                nri::AttachmentDesc depAtt{};
                depAtt.descriptor = t.DepthTex.GetDSV();
                depAtt.loadOp = nri::LoadOp::CLEAR;
                depAtt.storeOp = nri::StoreOp::STORE;
                depAtt.clearValue.depthStencil.depth = 0.0f;
                nri::RenderingDesc dsDesc{};
                dsDesc.colors = &linAtt;
                dsDesc.colorNum = 1;
                dsDesc.depth = depAtt;
                m_Recorder.BeginRendering(dsDesc);
                commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(t.Width), static_cast<float>(t.Height), 0.0f, 1.0f });
                commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(t.Width), static_cast<nri::Dim_t>(t.Height) });
                commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Owner->m_OffscreenLayout);
                activeSlot.OffscreenDescPool.Bind(commands.GetNative());
                commands.SetRootDescriptor(0u, activeSlot.OffscreenCBVBuffer.GetCBV(),
                    static_cast<uint32_t>(slotIdx * sizeof(VFXOffscreenCompositeConstants)));
                if (!m_Recorder.BindDescriptor(0u, activeSlot.OffscreenDSSets[slotIdx], nri::BindPoint::GRAPHICS)) {
                    m_Recorder.EndRendering();
                    return RenderPassResult::Failed("VFXOffscreenDepthDS: descriptor bind failed");
                }
                commands.SetPipeline(dsPipe);
                commands.Draw(3u, 1u, 0u, 0u);
                m_Recorder.EndRendering();
            }

            // 2. Offscreen Accumulation
            if (!m_Recorder.BeginPass(accumName)) {
                return RenderPassResult::Failed("VFXOffscreenAccum: begin pass failed");
            }
            if (hasTierDraws) {
                nri::AttachmentDesc offColAtt{};
                offColAtt.descriptor = t.ColorTex.GetRTV();
                offColAtt.loadOp = nri::LoadOp::CLEAR;
                offColAtt.storeOp = nri::StoreOp::STORE;
                offColAtt.clearValue.color.f = { 0.0f, 0.0f, 0.0f, 1.0f };
                nri::AttachmentDesc offDepAtt{};
                offDepAtt.descriptor = t.DepthTex.GetDSV();
                offDepAtt.loadOp = nri::LoadOp::LOAD;
                offDepAtt.storeOp = nri::StoreOp::STORE;
                nri::RenderingDesc offDesc{};
                offDesc.colors = &offColAtt;
                offDesc.colorNum = 1;
                offDesc.depth = offDepAtt;
                m_Recorder.BeginRendering(offDesc);
                commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(t.Width), static_cast<float>(t.Height), 0.0f, 1.0f });
                commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(t.Width), static_cast<nri::Dim_t>(t.Height) });

                commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Owner->m_PipelineLayout);
                activeSlot.DescriptorPool.Bind(commands.GetNative());
                commands.SetRootDescriptor(1u, fs.ForwardPass->GetSceneConstantBuffer().GetCBV());
                commands.SetRootDescriptor(2u, fs.ForwardPass->GetLightBuffer().GetCBV());
                commands.SetRootDescriptor(3u, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV());
                commands.SetRootDescriptor(4u, fogCBV);
                commands.SetRootDescriptor(5u, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_Owner->m_DisabledDDGICBV.GetCBV());
                if (!m_Recorder.BindDescriptor(1u, activeSlot.Space2Set, nri::BindPoint::GRAPHICS) ||
                    !m_Recorder.BindDescriptor(2u, activeSlot.Space5Set, nri::BindPoint::GRAPHICS) ||
                    !m_Recorder.BindDescriptor(3u, activeSlot.Space7Set, nri::BindPoint::GRAPHICS) ||
                    !m_Recorder.BindDescriptor(4u, activeSlot.Space3Set, nri::BindPoint::GRAPHICS)) {
                    m_Recorder.EndRendering();
                    return RenderPassResult::Failed("VFXOffscreenAccum: descriptor binding failed");
                }
                commands.SetIndexBuffer(m_Owner->m_QuadIndexBuffer, 0u, nri::IndexType::UINT16);
                nri::DescriptorSet* currentSpace7Set = activeSlot.Space7Set;
                nri::Pipeline* currentPipeline = nullptr;
                nri::Buffer* boundIB = m_Owner->m_QuadIndexBuffer.GetNative();
                nri::IndexType boundIT = nri::IndexType::UINT16;
                for (const auto& draw : m_Owner->m_PreparedDraws) {
                    const uint32_t count = (draw.GeometryMode == VFXGeometryMode::Ribbon) ? draw.RibbonIndexCount : draw.ParticleCount;
                    if (draw.IsOpaqueOrCutoutMesh || draw.PreTransparent != m_PreTransparent || count == 0u ||
                        draw.UseMaterialGraph || draw.RenderResolution != res) {
                        continue;
                    }
                    nri::DescriptorSet* targetSpace7 = (draw.IsGpuIndirect && draw.GpuSpace7Set) ? draw.GpuSpace7Set : activeSlot.Space7Set;
                    if (targetSpace7 != currentSpace7Set) {
                        if (!m_Recorder.BindDescriptor(3u, targetSpace7, nri::BindPoint::GRAPHICS)) {
                            m_Recorder.EndRendering();
                            return RenderPassResult::Failed("VFXOffscreenAccum: gpu space7 descriptor bind failed");
                        }
                        currentSpace7Set = targetSpace7;
                    }
                    nri::Pipeline* pipeline = m_Owner->GetOrCreatePipeline(
                        draw.BlendMode, nri::Format::RGBA16_SFLOAT, nri::Format::D32_SFLOAT, 1u, false,
                        draw.GeometryMode, false, draw.Cull, false, false, false, false, false, false, true);
                    if (!pipeline) {
                        m_Recorder.EndRendering();
                        return RenderPassResult::Failed("VFXOffscreenAccum: pipeline creation failed");
                    }
                    if (pipeline != currentPipeline) {
                        commands.SetPipeline(pipeline);
                        currentPipeline = pipeline;
                    }
                    commands.SetRootDescriptor(0u, activeSlot.DrawCBVBuffer.GetCBV(), draw.DrawCBOffsetBytes);
                    if (!m_Recorder.BindDescriptor(0u, draw.MaterialSet, nri::BindPoint::GRAPHICS)) {
                        m_Recorder.EndRendering();
                        return RenderPassResult::Failed("VFXOffscreenAccum: material descriptor bind failed");
                    }
                    RecordGeometryDraw(commands, draw, m_Owner->m_QuadIndexBuffer, activeSlot.RibbonIndexBuffer, boundIB, boundIT);
                    m_Owner->m_LastOffscreenDrawCount += 1u;
                    m_Owner->m_LastDrawCallCount += 1u;
                    m_Owner->m_LastRenderedParticleCount += (draw.GeometryMode == VFXGeometryMode::Ribbon) ? 1u : draw.ParticleCount;
                    if (b.DrawCallCount) *b.DrawCallCount += 1u;
                }
                m_Recorder.EndRendering();
            }

            // 3. Bilateral Upsample & Premultiplied Transmittance Composite onto SceneColor
            if (!m_Recorder.BeginPass(compName)) {
                return RenderPassResult::Failed("VFXOffscreenComposite: begin pass failed");
            }
            if (hasTierDraws) {
                nri::Pipeline* compPipe = m_Owner->GetOrCreateOffscreenCompositePipeline(b.SceneTargetFormat);
                if (!compPipe) {
                    return RenderPassResult::Failed("VFXOffscreenComposite: pipeline creation failed");
                }
                nri::AttachmentDesc compAtt{};
                compAtt.descriptor = b.SceneTargetRTV;
                compAtt.loadOp = nri::LoadOp::LOAD;
                compAtt.storeOp = nri::StoreOp::STORE;
                nri::RenderingDesc compDesc{};
                compDesc.colors = &compAtt;
                compDesc.colorNum = 1;
                m_Recorder.BeginRendering(compDesc);
                commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(b.Width), static_cast<float>(b.Height), 0.0f, 1.0f });
                commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(b.Width), static_cast<nri::Dim_t>(b.Height) });
                commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Owner->m_OffscreenLayout);
                activeSlot.OffscreenDescPool.Bind(commands.GetNative());
                commands.SetRootDescriptor(0u, activeSlot.OffscreenCBVBuffer.GetCBV(),
                    static_cast<uint32_t>(slotIdx * sizeof(VFXOffscreenCompositeConstants)));
                if (!m_Recorder.BindDescriptor(0u, activeSlot.OffscreenCompSets[slotIdx], nri::BindPoint::GRAPHICS)) {
                    m_Recorder.EndRendering();
                    return RenderPassResult::Failed("VFXOffscreenComposite: descriptor bind failed");
                }
                commands.SetPipeline(compPipe);
                commands.Draw(3u, 1u, 0u, 0u);
                m_Recorder.EndRendering();
            }
        }

        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VFXTranslucent: begin pass failed");
        }

        const bool anyFullForStage = HasStageTierDraws(
            m_Owner->m_PreparedDraws, m_PreTransparent, VFXRenderResolution::Full, m_ActiveHalfRes, m_ActiveQuarterRes);
        if (!anyFullForStage) {
            return {};
        }

        nri::AttachmentDesc colorAtt{};
        colorAtt.descriptor = b.SceneTargetRTV;
        colorAtt.loadOp = nri::LoadOp::LOAD;
        colorAtt.storeOp = nri::StoreOp::STORE;
        nri::RenderingDesc renderDesc{};
        renderDesc.colors = &colorAtt;
        renderDesc.colorNum = 1;
        nri::AttachmentDesc depthAtt{};
        if (b.SceneDepthDSV) {
            depthAtt.descriptor = b.SceneDepthDSV;
            depthAtt.loadOp = nri::LoadOp::LOAD;
            depthAtt.storeOp = nri::StoreOp::STORE;
            renderDesc.depth = depthAtt;
        }
        m_Recorder.BeginRendering(renderDesc);

        const ViewPixelRect vpRect = b.ViewportPixelRect.IsEmpty()
            ? ViewPixelRect{0u, 0u, b.Width, b.Height}
            : b.ViewportPixelRect;
        commands.SetViewport({
            static_cast<float>(vpRect.X),
            static_cast<float>(vpRect.Y),
            static_cast<float>(vpRect.Width),
            static_cast<float>(vpRect.Height),
            0.0f, 1.0f});
        commands.SetScissor({
            static_cast<int16_t>(vpRect.X),
            static_cast<int16_t>(vpRect.Y),
            static_cast<nri::Dim_t>(vpRect.Width),
            static_cast<nri::Dim_t>(vpRect.Height)});

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Owner->m_PipelineLayout);
        activeSlot.DescriptorPool.Bind(commands.GetNative());

        nri::DescriptorSet* currentSpace7Set = activeSlot.Space7Set;
        auto bindBuiltinStageGlobals = [&]() -> bool {
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Owner->m_PipelineLayout);
            activeSlot.DescriptorPool.Bind(commands.GetNative());
            commands.SetRootDescriptor(1u, fs.ForwardPass->GetSceneConstantBuffer().GetCBV());
            commands.SetRootDescriptor(2u, fs.ForwardPass->GetLightBuffer().GetCBV());
            commands.SetRootDescriptor(3u, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV());
            commands.SetRootDescriptor(4u, fogCBV);
            commands.SetRootDescriptor(5u, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_Owner->m_DisabledDDGICBV.GetCBV());
            currentSpace7Set = activeSlot.Space7Set;
            return m_Recorder.BindDescriptor(1u, activeSlot.Space2Set, nri::BindPoint::GRAPHICS) &&
                   m_Recorder.BindDescriptor(2u, activeSlot.Space5Set, nri::BindPoint::GRAPHICS) &&
                   m_Recorder.BindDescriptor(3u, activeSlot.Space7Set, nri::BindPoint::GRAPHICS) &&
                   m_Recorder.BindDescriptor(4u, activeSlot.Space3Set, nri::BindPoint::GRAPHICS);
        };
        if (!bindBuiltinStageGlobals()) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("VFXTranslucent: descriptor binding failed");
        }
        commands.SetIndexBuffer(m_Owner->m_QuadIndexBuffer, 0u, nri::IndexType::UINT16);

        const RHIPipelineLayout* currentLayout = &m_Owner->m_PipelineLayout;
        nri::Pipeline* currentPipeline = nullptr;
        nri::Buffer* boundIB = m_Owner->m_QuadIndexBuffer.GetNative();
        nri::IndexType boundIT = nri::IndexType::UINT16;
        for (const auto& draw : m_Owner->m_PreparedDraws) {
            const uint32_t count = (draw.GeometryMode == VFXGeometryMode::Ribbon) ? draw.RibbonIndexCount : draw.ParticleCount;
            if (draw.IsOpaqueOrCutoutMesh || draw.PreTransparent != m_PreTransparent || count == 0u) continue;
            if (!draw.UseMaterialGraph &&
                ((m_ActiveHalfRes && draw.RenderResolution == VFXRenderResolution::Half) ||
                 (m_ActiveQuarterRes && draw.RenderResolution == VFXRenderResolution::Quarter))) {
                continue;
            }

            if (draw.UseMaterialGraph && draw.GraphDrawIndex < activeSlot.GraphDraws.size()) {
                const auto& gres = activeSlot.GraphDraws[draw.GraphDrawIndex];
                if (gres.Layout && gres.Pipeline && gres.PipelineLease.IsLive()) {
                    commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, *gres.Layout);
                    activeSlot.GraphDescriptorPool.Bind(commands.GetNative());
                    for (size_t i = 0; i < gres.Sets.size(); ++i) {
                        if (!m_Recorder.BindDescriptor(static_cast<uint32_t>(i), gres.Sets[i], nri::BindPoint::GRAPHICS)) {
                            m_Recorder.EndRendering();
                            return RenderPassResult::Failed("VFXTranslucent: graph descriptor bind failed");
                        }
                    }
                    commands.SetPipeline(gres.Pipeline);
                    RecordGeometryDraw(commands, draw, m_Owner->m_QuadIndexBuffer, activeSlot.RibbonIndexBuffer, boundIB, boundIT);
                    currentLayout = gres.Layout;
                    currentPipeline = gres.Pipeline;
                    m_Owner->m_LastFullResDrawCount += 1u;
                    m_Owner->m_LastDrawCallCount += 1u;
                    m_Owner->m_LastRenderedParticleCount += (draw.GeometryMode == VFXGeometryMode::Ribbon) ? 1u : draw.ParticleCount;
                    if (b.DrawCallCount) *b.DrawCallCount += 1u;
                    continue;
                }
            }

            if (currentLayout != &m_Owner->m_PipelineLayout) {
                if (!bindBuiltinStageGlobals()) {
                    m_Recorder.EndRendering();
                    return RenderPassResult::Failed("VFXTranslucent: descriptor binding failed");
                }
                currentLayout = &m_Owner->m_PipelineLayout;
                currentPipeline = nullptr;
            }
            nri::DescriptorSet* targetSpace7 = (draw.IsGpuIndirect && draw.GpuSpace7Set) ? draw.GpuSpace7Set : activeSlot.Space7Set;
            if (targetSpace7 != currentSpace7Set) {
                if (!m_Recorder.BindDescriptor(3u, targetSpace7, nri::BindPoint::GRAPHICS)) {
                    m_Recorder.EndRendering();
                    return RenderPassResult::Failed("VFXTranslucent: gpu space7 descriptor bind failed");
                }
                currentSpace7Set = targetSpace7;
            }

            nri::Pipeline* pipeline = m_Owner->GetOrCreatePipeline(
                draw.BlendMode, b.SceneTargetFormat, b.DepthFormat, b.SampleCount, false,
                draw.GeometryMode, false, draw.Cull, false);
            if (!pipeline) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("VFXTranslucent: pipeline creation failed");
            }
            if (pipeline != currentPipeline) {
                commands.SetPipeline(pipeline);
                currentPipeline = pipeline;
            }
            commands.SetRootDescriptor(0u, activeSlot.DrawCBVBuffer.GetCBV(), draw.DrawCBOffsetBytes);
            if (!m_Recorder.BindDescriptor(0u, draw.MaterialSet, nri::BindPoint::GRAPHICS)) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("VFXTranslucent: material descriptor bind failed");
            }
            RecordGeometryDraw(commands, draw, m_Owner->m_QuadIndexBuffer, activeSlot.RibbonIndexBuffer, boundIB, boundIT);
            m_Owner->m_LastFullResDrawCount += 1u;
            m_Owner->m_LastDrawCallCount += 1u;
            m_Owner->m_LastRenderedParticleCount += (draw.GeometryMode == VFXGeometryMode::Ribbon) ? 1u : draw.ParticleCount;
            if (b.DrawCallCount) *b.DrawCallCount += 1u;
        }

        m_Recorder.EndRendering();
        return commands.IsRecording()
            ? RenderPassResult{}
            : RenderPassResult::Failed("VFXTranslucent: command recording error");
    }

    void VFXTranslucentPass::StagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Binding.reset();
        m_ActiveHalfRes = false;
        m_ActiveQuarterRes = false;
    }

} // namespace Kite::Passes
