#include "ForwardOpaquePassInternal.hpp"
#include <Kite/RenderFrameBlackboard.hpp>

namespace Kite::Passes {
    using namespace Kite::RHI;
    using namespace Kite::Passes::Detail;


    RenderPassResult ForwardOpaquePass::PreOpaqueStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState) {
            return RenderPassResult::Failed("PreOpaqueReceiverPrep: missing frame binding");
        }
        const auto& fs = *m_Owner->m_Frame->FrameState;
        if (!fs.UseDecals) {
            return { RenderPassStatus::Disabled, "PreOpaqueReceiverPrep: disabled" };
        }
        if (!m_Owner->IsInitialized() || !m_Owner->m_ShadowPass || !m_Owner->m_Environment ||
            !m_Owner->m_DrawListBuilder || !fs.Stage1ReceiverGeomNormal || !fs.Stage1ReceiverLayerMask ||
            fs.Stage1ReceiverGeomNormalRes == UINT32_MAX || fs.Stage1ReceiverLayerMaskRes == UINT32_MAX) {
            return RenderPassResult::Failed("PreOpaqueReceiverPrep: missing Stage 1 targets or pass dependencies");
        }
        return {};
    }

    void ForwardOpaquePass::PreOpaqueStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState) return;
        const auto& f = *m_Owner->m_Frame;
        const auto& fs = *f.FrameState;
        if (!fs.UseDecals) return;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        const Load rtLoad = fs.ClearStage1Targets ? Load::Clear : Load::Load;
        const Load depthLoad = f.PreserveDepth ? Load::Load : Load::Clear;
        std::vector<RenderGraph::Use> uses{
            {fs.Stage1ReceiverGeomNormalRes, Layout::ColorAttachment, Access::Write, rtLoad},
            {fs.Stage1ReceiverLayerMaskRes, Layout::ColorAttachment, Access::Write, rtLoad}
        };
        if (f.SceneDepthDSV) {
            uses.push_back({f.SceneDepth, Layout::DepthStencilWrite, Access::Write, depthLoad});
        }
        if (fs.Shadows.SampledLocalAtlas) uses.push_back({fs.Shadows.LocalShadowAtlas, Layout::ShaderResource});
        if (fs.Shadows.SampledCascadeAtlas) uses.push_back({fs.Shadows.CascadeAtlas, Layout::ShaderResource});
        graph.AddPass("PreOpaqueReceiverPrep", std::move(uses));
    }

    RenderPassResult ForwardOpaquePass::PreOpaqueStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState) {
            return RenderPassResult::Failed("PreOpaqueReceiverPrep: missing frame binding");
        }
        m_Recorder.Reset(&context);
        auto& fs = *m_Owner->m_Frame->FrameState;
        if (!fs.UseDecals) return {};
        if (!fs.PrepareSceneQueues(*context.Graph)) {
            return RenderPassResult::Failed(fs.QueuesPrepareError.empty()
                ? "PreOpaqueReceiverPrep: scene queue preparation failed"
                : fs.QueuesPrepareError);
        }
        if (!fs.OpaqueBatchesPrepared && fs.DrawListBuilder && context.View) {
            SceneDrawListBuilder::SortOpaqueQueue(fs.DrawList);
            if (!fs.DrawListBuilder->PrepareOpaqueBatches(*context.View, fs.DrawList)) {
                return RenderPassResult::Failed("PreOpaqueReceiverPrep: opaque batch preparation failed");
            }
            fs.OpaqueBatchesPrepared = true;
            ++fs.OpaqueBatchPrepCount;
        }
        if (!m_Owner->DeclareForwardSceneReads(*context.Graph, "PreOpaqueReceiverPrep", fs)) {
            return RenderPassResult::Failed("PreOpaqueReceiverPrep: forward resource declaration failed");
        }
        if (context.Settings->EnableParticles && fs.VFXPass && context.World->VFX.HasOpaqueMeshes()) {
            std::string vfxErr;
            if (!fs.VFXPass->PrepareSharedGeometryAndDraws(
                    fs, false, false, nullptr, fs.Width, fs.Height, *context.View, vfxErr) ||
                !fs.VFXPass->DeclareOpaqueMeshReads(*context.Graph, "PreOpaqueReceiverPrep", fs, true, false)) {
                return RenderPassResult::Failed(vfxErr.empty()
                    ? "PreOpaqueReceiverPrep: opaque mesh VFX prepare/declare failed"
                    : vfxErr);
            }
        }
        return {};
    }

    RenderPassResult ForwardOpaquePass::PreOpaqueStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState || !context.Commands) {
            return RenderPassResult::Failed("PreOpaqueReceiverPrep: missing record inputs");
        }
        const auto& f = *m_Owner->m_Frame;
        auto& fs = *f.FrameState;
        if (!fs.UseDecals) return {};
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass("PreOpaqueReceiverPrep")) {
            return RenderPassResult::Failed("PreOpaqueReceiverPrep: begin pass failed");
        }
        auto& commands = *context.Commands;
        nri::AttachmentDesc attachments[2]{};
        attachments[0].descriptor = fs.Stage1ReceiverGeomNormal->GetRTV();
        attachments[0].loadOp = fs.ClearStage1Targets ? nri::LoadOp::CLEAR : nri::LoadOp::LOAD;
        attachments[0].storeOp = nri::StoreOp::STORE;
        attachments[0].clearValue.color.f = { 0.0f, 0.0f, 0.0f, 0.0f };
        attachments[1].descriptor = fs.Stage1ReceiverLayerMask->GetRTV();
        attachments[1].loadOp = fs.ClearStage1Targets ? nri::LoadOp::CLEAR : nri::LoadOp::LOAD;
        attachments[1].storeOp = nri::StoreOp::STORE;
        attachments[1].clearValue.color.ui = { 0u, 0u, 0u, 0u };

        nri::AttachmentDesc depthAttachment{};
        if (f.SceneDepthDSV) {
            depthAttachment.descriptor = f.SceneDepthDSV;
            depthAttachment.loadOp = f.PreserveDepth ? nri::LoadOp::LOAD : nri::LoadOp::CLEAR;
            depthAttachment.storeOp = nri::StoreOp::STORE;
            depthAttachment.clearValue.depthStencil.depth = 0.0f;
            depthAttachment.clearValue.depthStencil.stencil = 0;
        }
        nri::RenderingDesc rendering{};
        rendering.colors = attachments;
        rendering.colorNum = 2u;
        if (f.SceneDepthDSV) {
            rendering.depth = depthAttachment;
        }
        const ViewPixelRect vpRect = f.ViewportPixelRect.IsEmpty()
            ? ViewPixelRect{ 0u, 0u, f.Width, f.Height }
            : f.ViewportPixelRect;
        const nri::Rect scissorRect{
            static_cast<int16_t>(vpRect.X),
            static_cast<int16_t>(vpRect.Y),
            static_cast<nri::Dim_t>(vpRect.Width),
            static_cast<nri::Dim_t>(vpRect.Height)
        };
        m_Recorder.BeginRendering(rendering);
        if (f.ClearDepthSubRect && f.SceneDepthDSV) {
            std::vector<nri::ClearAttachmentDesc> subClears;
            if (fs.ClearStage1Targets) {
                nri::ClearAttachmentDesc clearNorm{};
                clearNorm.planes = nri::PlaneBits::COLOR;
                clearNorm.colorAttachmentIndex = 0u;
                clearNorm.value.color.f = { 0.0f, 0.0f, 0.0f, 0.0f };
                nri::ClearAttachmentDesc clearMask{};
                clearMask.planes = nri::PlaneBits::COLOR;
                clearMask.colorAttachmentIndex = 1u;
                clearMask.value.color.ui = { 0u, 0u, 0u, 0u };
                subClears.push_back(clearNorm);
                subClears.push_back(clearMask);
            }
            nri::ClearAttachmentDesc clearDepth{};
            clearDepth.planes = nri::PlaneBits::DEPTH;
            clearDepth.value.depthStencil.depth = 0.0f;
            clearDepth.value.depthStencil.stencil = 0;
            subClears.push_back(clearDepth);
            commands.ClearAttachments(subClears.data(), static_cast<uint32_t>(subClears.size()), &scissorRect, 1u);
        }
        commands.SetViewport({
            static_cast<float>(vpRect.X),
            static_cast<float>(vpRect.Y),
            static_cast<float>(vpRect.Width),
            static_cast<float>(vpRect.Height),
            0.0f, 1.0f });
        commands.SetScissor(scissorRect);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Owner->m_PipelineLayout);

        auto& activeSlot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];
        if (activeSlot.SceneConstantBuffer.IsValid() && activeSlot.SceneConstantBuffer.GetCBV()) {
            commands.SetRootDescriptor(0, activeSlot.SceneConstantBuffer.GetCBV());
        }
        if (activeSlot.LightBuffer.IsValid() && activeSlot.LightBuffer.GetCBV()) {
            commands.SetRootDescriptor(1, activeSlot.LightBuffer.GetCBV());
        }
        commands.SetRootDescriptor(3, m_Owner->m_ShadowPass->GetCascadedShadows().GetConstantsCBV());
        commands.SetRootDescriptor(4, m_Owner->m_ShadowPass->GetLocalShadows().GetConstantsCBV());
        commands.SetRootDescriptor(5, m_Owner->m_Environment->GetReflectionProbeBuffer().GetCBV());
        commands.SetRootDescriptor(6, m_Owner->m_DisabledFogConstantBuffer.GetCBV());
        commands.SetRootDescriptor(7, fs.ActiveForwardDDGICBV);
        commands.SetRootDescriptor(8, m_Owner->m_DefaultInstanceBuffer.GetCBV());
        if (activeSlot.DescriptorPool.IsValid()) {
            activeSlot.DescriptorPool.Bind(commands.GetNative());
            if (activeSlot.DefaultDescriptorSet && !m_Recorder.BindDescriptor(0, activeSlot.DefaultDescriptorSet)) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("PreOpaqueReceiverPrep: default descriptor set bind failed");
            }
        }

        uint32_t localDraws = 0, localEntities = 0;
        uint64_t localBytes = 0;
        uint32_t& drawRef = fs.DrawCallCount ? *fs.DrawCallCount : localDraws;
        uint32_t& entityRef = fs.RenderedEntityCount ? *fs.RenderedEntityCount : localEntities;
        uint64_t& byteRef = fs.StreamedTransformBytes ? *fs.StreamedTransformBytes : localBytes;
        std::string indirectErr;
        if (!m_Owner->BindCameraIndirectAndDraw(commands, m_Recorder, fs, true, false, drawRef, entityRef, byteRef, indirectErr)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("PreOpaqueReceiverPrep: " + indirectErr);
        }

        const ForwardDrawBindState drawBindState{
            &m_Owner->m_PipelineLayout,
            &activeSlot.DescriptorPool,
            activeSlot.SceneConstantBuffer.GetCBV(),
            activeSlot.LightBuffer.GetCBV(),
            m_Owner->m_ShadowPass->GetCascadedShadows().GetConstantsCBV(),
            m_Owner->m_ShadowPass->GetLocalShadows().GetConstantsCBV(),
            m_Owner->m_Environment->GetReflectionProbeBuffer().GetCBV(),
            m_Owner->m_DisabledFogConstantBuffer.GetCBV(),
            fs.ActiveForwardDDGICBV,
            m_Owner->m_DefaultInstanceBuffer.GetCBV(),
            activeSlot.DDGICaptureOcclusionSet,
            activeSlot.ForwardFogFallbackDescriptorSet,
            fs.Skinning.ForwardSkinningSet,
            fs.Skinning.DrawConstantsCBV,
            fs.ActiveClusteredLightSet ? fs.ActiveClusteredLightSet : activeSlot.ClusteredLightFallbackDescriptorSet,
            activeSlot.VSMFallbackDescriptorSet,
            activeSlot.BindlessSpace9Set};

        if (!m_Owner->m_DrawListBuilder->RenderPreOpaqueBatches(
                commands, fs.DrawList, drawBindState, m_Recorder, drawRef, entityRef, byteRef)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("PreOpaqueReceiverPrep: draw recording failed");
        }
        if (context.Settings->EnableParticles && fs.VFXPass && fs.VFXPass->HasOpaqueMeshDraws()) {
            if (!fs.VFXPass->RecordOpaqueMeshReceiverPrepDraws(
                    commands, m_Recorder, fs, f.DepthFormat, f.SampleCount, fs.ReverseWinding, drawRef)) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("PreOpaqueReceiverPrep: opaque mesh VFX recording failed");
            }
        }
        m_Recorder.EndRendering();
        return {};
    }

    void ForwardOpaquePass::PreOpaqueStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
    }

    RenderPassResult ForwardOpaquePass::ForwardDepthPrepassStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState) {
            return RenderPassResult::Failed("ForwardDepthPrepass: missing frame binding");
        }
        const auto& fs = *m_Owner->m_Frame->FrameState;
        if (!fs.UseForwardDepthPrepass) {
            return { RenderPassStatus::Disabled, "ForwardDepthPrepass: disabled" };
        }
        if (!m_Owner->IsInitialized() || !m_Owner->m_ShadowPass || !m_Owner->m_Environment ||
            !m_Owner->m_DrawListBuilder || !m_Owner->m_Frame->SceneDepthDSV) {
            return RenderPassResult::Failed("ForwardDepthPrepass: missing depth target or pass dependencies");
        }
        return {};
    }

    void ForwardOpaquePass::ForwardDepthPrepassStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState) return;
        const auto& f = *m_Owner->m_Frame;
        const auto& fs = *f.FrameState;
        if (!fs.UseForwardDepthPrepass || !f.SceneDepthDSV) return;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        const Load depthLoad = f.PreserveDepth ? Load::Load : Load::Clear;
        std::vector<RenderGraph::Use> uses{
            { f.SceneDepth, Layout::DepthStencilWrite, Access::Write, depthLoad }
        };
        if (fs.Shadows.SampledLocalAtlas) uses.push_back({ fs.Shadows.LocalShadowAtlas, Layout::ShaderResource });
        if (fs.Shadows.SampledCascadeAtlas) uses.push_back({ fs.Shadows.CascadeAtlas, Layout::ShaderResource });
        graph.AddPass("ForwardDepthPrepass", std::move(uses));
    }

    RenderPassResult ForwardOpaquePass::ForwardDepthPrepassStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState) {
            return RenderPassResult::Failed("ForwardDepthPrepass: missing frame binding");
        }
        m_Recorder.Reset(&context);
        auto& fs = *m_Owner->m_Frame->FrameState;
        if (!fs.UseForwardDepthPrepass) return {};
        if (!fs.PrepareSceneQueues(*context.Graph)) {
            return RenderPassResult::Failed(fs.QueuesPrepareError.empty()
                ? "ForwardDepthPrepass: scene queue preparation failed"
                : fs.QueuesPrepareError);
        }
        if (!fs.OpaqueBatchesPrepared && fs.DrawListBuilder && context.View) {
            SceneDrawListBuilder::SortOpaqueQueue(fs.DrawList);
            if (!fs.DrawListBuilder->PrepareOpaqueBatches(*context.View, fs.DrawList)) {
                return RenderPassResult::Failed("ForwardDepthPrepass: opaque batch preparation failed");
            }
            fs.OpaqueBatchesPrepared = true;
            ++fs.OpaqueBatchPrepCount;
        }
        if (!m_Owner->DeclareForwardSceneReads(*context.Graph, "ForwardDepthPrepass", fs)) {
            return RenderPassResult::Failed("ForwardDepthPrepass: forward resource declaration failed");
        }
        return {};
    }

    RenderPassResult ForwardOpaquePass::ForwardDepthPrepassStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->FrameState || !context.Commands) {
            return RenderPassResult::Failed("ForwardDepthPrepass: missing record inputs");
        }
        const auto& f = *m_Owner->m_Frame;
        auto& fs = *f.FrameState;
        if (!fs.UseForwardDepthPrepass || !f.SceneDepthDSV) return {};
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass("ForwardDepthPrepass")) {
            return RenderPassResult::Failed("ForwardDepthPrepass: begin pass failed");
        }
        auto& commands = *context.Commands;

        nri::AttachmentDesc depthAttachment{};
        depthAttachment.descriptor = f.SceneDepthDSV;
        depthAttachment.loadOp = f.PreserveDepth ? nri::LoadOp::LOAD : nri::LoadOp::CLEAR;
        depthAttachment.storeOp = nri::StoreOp::STORE;
        depthAttachment.clearValue.depthStencil.depth = 0.0f;
        depthAttachment.clearValue.depthStencil.stencil = 0;

        nri::RenderingDesc rendering{};
        rendering.colors = nullptr;
        rendering.colorNum = 0u;
        rendering.depth = depthAttachment;

        const ViewPixelRect vpRect = f.ViewportPixelRect.IsEmpty()
            ? ViewPixelRect{ 0u, 0u, f.Width, f.Height }
            : f.ViewportPixelRect;
        const nri::Rect scissorRect{
            static_cast<int16_t>(vpRect.X),
            static_cast<int16_t>(vpRect.Y),
            static_cast<nri::Dim_t>(vpRect.Width),
            static_cast<nri::Dim_t>(vpRect.Height)
        };
        m_Recorder.BeginRendering(rendering);
        if (f.ClearDepthSubRect) {
            nri::ClearAttachmentDesc clearDepth{};
            clearDepth.planes = nri::PlaneBits::DEPTH;
            clearDepth.value.depthStencil.depth = 0.0f;
            clearDepth.value.depthStencil.stencil = 0;
            commands.ClearAttachments(&clearDepth, 1u, &scissorRect, 1u);
        }
        commands.SetViewport({
            static_cast<float>(vpRect.X),
            static_cast<float>(vpRect.Y),
            static_cast<float>(vpRect.Width),
            static_cast<float>(vpRect.Height),
            0.0f, 1.0f });
        commands.SetScissor(scissorRect);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Owner->m_PipelineLayout);

        auto& activeSlot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];
        if (activeSlot.SceneConstantBuffer.IsValid() && activeSlot.SceneConstantBuffer.GetCBV()) {
            commands.SetRootDescriptor(0, activeSlot.SceneConstantBuffer.GetCBV());
        }
        if (activeSlot.LightBuffer.IsValid() && activeSlot.LightBuffer.GetCBV()) {
            commands.SetRootDescriptor(1, activeSlot.LightBuffer.GetCBV());
        }
        commands.SetRootDescriptor(3, m_Owner->m_ShadowPass->GetCascadedShadows().GetConstantsCBV());
        commands.SetRootDescriptor(4, m_Owner->m_ShadowPass->GetLocalShadows().GetConstantsCBV());
        commands.SetRootDescriptor(5, m_Owner->m_Environment->GetReflectionProbeBuffer().GetCBV());
        commands.SetRootDescriptor(6, m_Owner->m_DisabledFogConstantBuffer.GetCBV());
        commands.SetRootDescriptor(7, fs.ActiveForwardDDGICBV);
        commands.SetRootDescriptor(8, m_Owner->m_DefaultInstanceBuffer.GetCBV());
        if (activeSlot.DescriptorPool.IsValid()) {
            activeSlot.DescriptorPool.Bind(commands.GetNative());
            if (activeSlot.DefaultDescriptorSet && !m_Recorder.BindDescriptor(0, activeSlot.DefaultDescriptorSet)) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("ForwardDepthPrepass: default descriptor set bind failed");
            }
        }

        uint32_t localDraws = 0, localEntities = 0;
        uint64_t localBytes = 0;
        uint32_t& drawRef = fs.DrawCallCount ? *fs.DrawCallCount : localDraws;
        uint32_t& entityRef = fs.RenderedEntityCount ? *fs.RenderedEntityCount : localEntities;
        uint64_t& byteRef = fs.StreamedTransformBytes ? *fs.StreamedTransformBytes : localBytes;
        std::string indirectErr;
        if (!m_Owner->BindCameraIndirectAndDraw(commands, m_Recorder, fs, false, true, drawRef, entityRef, byteRef, indirectErr)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("ForwardDepthPrepass: " + indirectErr);
        }

        const ForwardDrawBindState drawBindState{
            &m_Owner->m_PipelineLayout,
            &activeSlot.DescriptorPool,
            activeSlot.SceneConstantBuffer.GetCBV(),
            activeSlot.LightBuffer.GetCBV(),
            m_Owner->m_ShadowPass->GetCascadedShadows().GetConstantsCBV(),
            m_Owner->m_ShadowPass->GetLocalShadows().GetConstantsCBV(),
            m_Owner->m_Environment->GetReflectionProbeBuffer().GetCBV(),
            m_Owner->m_DisabledFogConstantBuffer.GetCBV(),
            fs.ActiveForwardDDGICBV,
            m_Owner->m_DefaultInstanceBuffer.GetCBV(),
            activeSlot.DDGICaptureOcclusionSet,
            activeSlot.ForwardFogFallbackDescriptorSet,
            fs.Skinning.ForwardSkinningSet,
            fs.Skinning.DrawConstantsCBV,
            fs.ActiveClusteredLightSet ? fs.ActiveClusteredLightSet : activeSlot.ClusteredLightFallbackDescriptorSet,
            activeSlot.VSMFallbackDescriptorSet,
            activeSlot.BindlessSpace9Set};

        if (!m_Owner->m_DrawListBuilder->RenderDepthPrepassBatches(
                commands, fs.DrawList, drawBindState, m_Recorder, drawRef, entityRef, byteRef)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("ForwardDepthPrepass: draw recording failed");
        }
        m_Recorder.EndRendering();
        return {};
    }

    void ForwardOpaquePass::ForwardDepthPrepassStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
    }

    void ForwardOpaquePass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->FrameState) return;
        const auto& f = *m_Frame;
        const auto& fs = *f.FrameState;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        const Load colorLoad = f.PreserveColor ? Load::Load : Load::Clear;
        const bool preDepthRan = f.Stage1PreOpaqueRan || f.ForwardDepthPrepassRan;
        const Load depthLoad = (f.PreserveDepth || preDepthRan) ? Load::Load : Load::Clear;
        std::vector<RenderGraph::Use> opaqueUses{{f.SceneColor, Layout::ColorAttachment, Access::Write, colorLoad}};
        if (f.SceneDepthDSV) {
            opaqueUses.push_back({f.SceneDepth, Layout::DepthStencilWrite, Access::Write, depthLoad});
        }
        if (f.UseSSR || f.UsePlanarResolve) {
            opaqueUses.push_back({f.ReflectionEnvironment, Layout::ColorAttachment, Access::Write, Load::Clear});
            opaqueUses.push_back({f.ReflectionResponse, Layout::ColorAttachment, Access::Write, Load::Clear});
        }
        if (f.UseSSS) {
            opaqueUses.push_back({f.SSSDiffuse, Layout::ColorAttachment, Access::Write, Load::Clear});
            opaqueUses.push_back({f.SSSControl, Layout::ColorAttachment, Access::Write, Load::Clear});
            opaqueUses.push_back({f.SSSCrisp, Layout::ColorAttachment, Access::Write, Load::Clear});
        }
        if (fs.Shadows.SampledLocalAtlas) opaqueUses.push_back({fs.Shadows.LocalShadowAtlas, Layout::ShaderResource});
        if (fs.Shadows.SampledCascadeAtlas) opaqueUses.push_back({fs.Shadows.CascadeAtlas, Layout::ShaderResource});
        if (f.UseDDGI) {
            opaqueUses.push_back({f.DDGIOutput, Layout::ShaderResource});
            opaqueUses.push_back({f.DDGIDistanceOutput, Layout::ShaderResource});
        }
        if (fs.UseDecals && fs.DecalDBufferBaseColorRes != UINT32_MAX &&
            fs.DecalDBufferNormalRes != UINT32_MAX && fs.DecalDBufferRoughMetalRes != UINT32_MAX) {
            opaqueUses.push_back({fs.DecalDBufferBaseColorRes, Layout::ShaderResource});
            opaqueUses.push_back({fs.DecalDBufferNormalRes, Layout::ShaderResource});
            opaqueUses.push_back({fs.DecalDBufferRoughMetalRes, Layout::ShaderResource});
        }
        if (fs.Atmosphere && fs.Atmosphere->UsePhysicalAtmosphere) {
            if (fs.Atmosphere->SkyViewRes != UINT32_MAX) {
                opaqueUses.push_back({fs.Atmosphere->SkyViewRes, Layout::ShaderResource});
            }
            if (fs.Atmosphere->TransmittanceRes != UINT32_MAX) {
                opaqueUses.push_back({fs.Atmosphere->TransmittanceRes, Layout::ShaderResource});
            }
            if (fs.Atmosphere->PublishedDynamicIBLIrradRes != UINT32_MAX) {
                opaqueUses.push_back({fs.Atmosphere->PublishedDynamicIBLIrradRes, Layout::ShaderResource});
            }
            if (fs.Atmosphere->PublishedDynamicIBLPrefilterRes != UINT32_MAX) {
                opaqueUses.push_back({fs.Atmosphere->PublishedDynamicIBLPrefilterRes, Layout::ShaderResource});
            }
        }
        if (fs.Atmosphere && fs.Atmosphere->UseCloudShadows && fs.Atmosphere->CloudShadowMapRes != UINT32_MAX) {
            opaqueUses.push_back({fs.Atmosphere->CloudShadowMapRes, Layout::ShaderResource});
        }
        if (!fs.UseVisibilityBuffer && fs.UseRTShadows && fs.RTShadowMaskRes != UINT32_MAX) {
            opaqueUses.push_back({ fs.RTShadowMaskRes, Layout::ShaderResource });
        }
        std::vector<std::string> afterPasses;
        if (fs.UseVSM) {
            afterPasses.emplace_back("VSMMarkPages");
            if (fs.ActiveVSMManager && fs.ActiveVSMManager->IsInitialized() &&
                fs.ActiveVSMManager->GetPhysicalPagePoolTexture().IsValid()) {
                const auto vsmRes = graph.Import("VSMPhysicalPagePool", fs.ActiveVSMManager->GetPhysicalPagePoolTexture().GetNative(), true);
                opaqueUses.push_back({vsmRes, Layout::ShaderResource, Access::Read});
            }
        }
        graph.AddPass("OpaqueAndSky", std::move(opaqueUses), std::move(afterPasses));
    }

    RenderPassResult ForwardOpaquePass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->FrameState) {
            return RenderPassResult::Failed("OpaqueAndSky: missing frame binding");
        }
        m_Recorder.Reset(&context);
        auto& fs = *m_Frame->FrameState;
        if (!fs.PrepareSceneQueues(*context.Graph)) {
            return RenderPassResult::Failed(fs.QueuesPrepareError.empty()
                ? "OpaqueAndSky: scene queue preparation failed"
                : fs.QueuesPrepareError);
        }
        if (!fs.OpaqueBatchesPrepared && fs.DrawListBuilder && context.View) {
            SceneDrawListBuilder::SortOpaqueQueue(fs.DrawList);
            if (!fs.DrawListBuilder->PrepareOpaqueBatches(*context.View, fs.DrawList)) {
                return RenderPassResult::Failed("OpaqueAndSky: opaque batch preparation failed");
            }
            fs.OpaqueBatchesPrepared = true;
            ++fs.OpaqueBatchPrepCount;
        }
        if (m_FoliageImpostorPass && context.World && context.Camera &&
            m_FoliageImpostorPass->HasEligibleImpostors(*context.World)) {
            const glm::vec3 camPos3(fs.SceneConstants.CameraPosition);
            if (!m_FoliageImpostorPass->PrepareImpostors(*context.World, *context.Camera, &camPos3)) {
                return RenderPassResult::Failed("OpaqueAndSky: foliage impostor preparation failed");
            }
        }
        auto& graph = *context.Graph;
        if (!DeclareForwardSceneReads(graph, "OpaqueAndSky", fs)) {
            return RenderPassResult::Failed("OpaqueAndSky: forward resource declaration failed");
        }
        if (context.Settings->EnableSkybox && m_SkyboxPass->GetSkyboxPipeline() && fs.Lighting.Scene.Environment) {
            nri::Descriptor* atmoSkyViewSRV = (fs.Atmosphere && fs.Atmosphere->UsePhysicalAtmosphere &&
                                               fs.Atmosphere->SkyViewLUT && fs.Atmosphere->SkyViewLUT->IsValid())
                ? fs.Atmosphere->SkyViewLUT->GetSRV() : nullptr;
            nri::Descriptor* atmoTransSRV = (fs.Atmosphere && fs.Atmosphere->UsePhysicalAtmosphere &&
                                             fs.Atmosphere->TransmittanceLUT && fs.Atmosphere->TransmittanceLUT->IsValid())
                ? fs.Atmosphere->TransmittanceLUT->GetSRV() : nullptr;
            if (!m_SkyboxPass->UpdatePhysicalAtmosphereTextures(
                    m_Slots[m_ActiveSlot].DescriptorPool, atmoSkyViewSRV, atmoTransSRV) ||
                !graph.DeclareRead("OpaqueAndSky", m_SkyboxPass->GetSkyboxDescriptorSet()) ||
                !graph.DeclareRead("OpaqueAndSky", m_SkyboxPass->GetSkyboxConstantBuffer().GetCBV())) {
                return RenderPassResult::Failed("OpaqueAndSky: skybox resource declaration failed");
            }
        }
        if (context.Settings->EnableParticles && fs.VFXPass && context.World->VFX.HasOpaqueMeshes()) {
            std::string vfxErr;
            if (!fs.VFXPass->PrepareSharedGeometryAndDraws(
                    fs, false, false, nullptr, fs.Width, fs.Height, *context.View, vfxErr)) {
                return RenderPassResult::Failed(vfxErr.empty()
                    ? "OpaqueAndSky: opaque mesh VFX prepare failed"
                    : vfxErr);
            }
            if (!fs.VFXPass->DeclareOpaqueMeshReads(graph, "OpaqueAndSky", fs, true, false)) {
                return RenderPassResult::Failed("OpaqueAndSky: opaque mesh VFX read declaration failed");
            }
        }
        return {};
    }

    RenderPassResult ForwardOpaquePass::Record(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->FrameState || !context.Commands) {
            return RenderPassResult::Failed("OpaqueAndSky: missing frame inputs");
        }
        m_Recorder.SetContext(&context);
        const auto& f = *m_Frame;
        auto& fs = *f.FrameState;
        auto& commands = *context.Commands;

        if (!m_Recorder.BeginPass("OpaqueAndSky")) {
            return RenderPassResult::Failed("OpaqueAndSky: begin pass failed");
        }

        const auto viewTargets = fs.ViewTargets;
        nri::AttachmentDesc colorAttachment{};
        colorAttachment.descriptor = f.SceneTargetRTV;
        colorAttachment.loadOp = f.PreserveColor ? nri::LoadOp::LOAD : nri::LoadOp::CLEAR;
        colorAttachment.storeOp = nri::StoreOp::STORE;
        colorAttachment.clearValue.color.f = {
            context.Settings->ClearColor.r,
            context.Settings->ClearColor.g,
            context.Settings->ClearColor.b,
            context.Settings->ClearColor.a};

        const bool preDepthRan = f.Stage1PreOpaqueRan || f.ForwardDepthPrepassRan;
        nri::AttachmentDesc depthAttachment{};
        if (f.SceneDepthDSV) {
            depthAttachment.descriptor = f.SceneDepthDSV;
            depthAttachment.loadOp = (f.PreserveDepth || preDepthRan) ? nri::LoadOp::LOAD : nri::LoadOp::CLEAR;
            depthAttachment.storeOp = nri::StoreOp::STORE;
            depthAttachment.clearValue.depthStencil.depth = 0.0f;
            depthAttachment.clearValue.depthStencil.stencil = 0;
        }

        nri::RenderingDesc opaqueRendering{};
        nri::AttachmentDesc opaqueAttachments[6]{colorAttachment};
        const bool reflectionMRT = f.UseSSR || f.UsePlanarResolve;
        const bool sssMRT = f.UseSSS;
        uint32_t attCount = 1;
        if (reflectionMRT) {
            opaqueAttachments[attCount].descriptor = viewTargets->Get(RHIViewTarget::ReflectionEnvironment)->GetRTV();
            opaqueAttachments[attCount].loadOp = nri::LoadOp::CLEAR;
            opaqueAttachments[attCount].storeOp = nri::StoreOp::STORE;
            opaqueAttachments[attCount].clearValue.color.f = {0.0f, 0.0f, 0.0f, -1.0f};
            ++attCount;
            opaqueAttachments[attCount].descriptor = viewTargets->Get(RHIViewTarget::ReflectionResponse)->GetRTV();
            opaqueAttachments[attCount].loadOp = nri::LoadOp::CLEAR;
            opaqueAttachments[attCount].storeOp = nri::StoreOp::STORE;
            opaqueAttachments[attCount].clearValue.color.f = {0.0f, 0.0f, 0.0f, 1.0f};
            ++attCount;
        }
        if (sssMRT) {
            for (const auto* target : {viewTargets->GetSubsurfaceDiffuse(),
                                       viewTargets->GetSubsurfaceControl(),
                                       viewTargets->GetSubsurfaceCrisp()}) {
                auto& att = opaqueAttachments[attCount++];
                att.descriptor = target->GetRTV();
                att.loadOp = nri::LoadOp::CLEAR;
                att.storeOp = nri::StoreOp::STORE;
                att.clearValue.color.f = {0.0f, 0.0f, 0.0f, 0.0f};
            }
        }
        opaqueRendering.colors = opaqueAttachments;
        opaqueRendering.colorNum = attCount;
        if (f.SceneDepthDSV) {
            opaqueRendering.depth = depthAttachment;
        }

        const ViewPixelRect vpRect = f.ViewportPixelRect.IsEmpty()
            ? ViewPixelRect{0u, 0u, f.Width, f.Height}
            : f.ViewportPixelRect;
        const nri::Rect scissorRect{
            static_cast<int16_t>(vpRect.X),
            static_cast<int16_t>(vpRect.Y),
            static_cast<nri::Dim_t>(vpRect.Width),
            static_cast<nri::Dim_t>(vpRect.Height)
        };

        m_Recorder.BeginRendering(opaqueRendering);
        if (!preDepthRan && f.ClearDepthSubRect && f.SceneDepthDSV) {
            nri::ClearAttachmentDesc clearDepth{};
            clearDepth.planes = nri::PlaneBits::DEPTH;
            clearDepth.value.depthStencil.depth = 0.0f;
            clearDepth.value.depthStencil.stencil = 0;
            commands.ClearAttachments(&clearDepth, 1, &scissorRect, 1);
        }
        commands.SetViewport({
            static_cast<float>(vpRect.X),
            static_cast<float>(vpRect.Y),
            static_cast<float>(vpRect.Width),
            static_cast<float>(vpRect.Height),
            0.0f, 1.0f});
        commands.SetScissor(scissorRect);
        if (!reflectionMRT && !sssMRT && !preDepthRan) commands.SetPipeline(f.ActivePipeline);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);

        auto& activeSlot = m_Slots[m_ActiveSlot];
        if (activeSlot.SceneConstantBuffer.IsValid() && activeSlot.SceneConstantBuffer.GetCBV()) {
            commands.SetRootDescriptor(0, activeSlot.SceneConstantBuffer.GetCBV());
        }
        if (activeSlot.LightBuffer.IsValid() && activeSlot.LightBuffer.GetCBV()) {
            commands.SetRootDescriptor(1, activeSlot.LightBuffer.GetCBV());
        }
        commands.SetRootDescriptor(3, m_ShadowPass->GetCascadedShadows().GetConstantsCBV());
        commands.SetRootDescriptor(4, m_ShadowPass->GetLocalShadows().GetConstantsCBV());
        commands.SetRootDescriptor(5, m_Environment->GetReflectionProbeBuffer().GetCBV());
        commands.SetRootDescriptor(6, activeSlot.OpaqueFogConstantBuffer.GetCBV());
        commands.SetRootDescriptor(7, fs.ActiveForwardDDGICBV);
        commands.SetRootDescriptor(8, m_DefaultInstanceBuffer.GetCBV());

        if (activeSlot.DescriptorPool.IsValid()) {
            activeSlot.DescriptorPool.Bind(commands.GetNative());
            if (activeSlot.DefaultDescriptorSet && !m_Recorder.BindDescriptor(0, activeSlot.DefaultDescriptorSet)) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("OpaqueAndSky: default descriptor set bind failed");
            }
        }

        uint32_t localDraws = 0, localEntities = 0;
        uint64_t localBytes = 0;
        uint32_t& drawRef = fs.DrawCallCount ? *fs.DrawCallCount : localDraws;
        uint32_t& entityRef = fs.RenderedEntityCount ? *fs.RenderedEntityCount : localEntities;
        uint64_t& byteRef = fs.StreamedTransformBytes ? *fs.StreamedTransformBytes : localBytes;

        std::string indirectErr;
        if (!BindCameraIndirectAndDraw(commands, m_Recorder, fs, false, false, drawRef, entityRef, byteRef, indirectErr)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("OpaqueAndSky: " + indirectErr);
        }

        const ForwardDrawBindState drawBindState{
            &m_PipelineLayout,
            &activeSlot.DescriptorPool,
            activeSlot.SceneConstantBuffer.GetCBV(),
            activeSlot.LightBuffer.GetCBV(),
            m_ShadowPass->GetCascadedShadows().GetConstantsCBV(),
            m_ShadowPass->GetLocalShadows().GetConstantsCBV(),
            m_Environment->GetReflectionProbeBuffer().GetCBV(),
            activeSlot.OpaqueFogConstantBuffer.GetCBV(),
            fs.ActiveForwardDDGICBV,
            m_DefaultInstanceBuffer.GetCBV(),
            activeSlot.ForwardOcclusionDescriptorSet,
            activeSlot.ForwardFogFallbackDescriptorSet,
            fs.Skinning.ForwardSkinningSet,
            fs.Skinning.DrawConstantsCBV,
            fs.ActiveClusteredLightSet ? fs.ActiveClusteredLightSet : activeSlot.ClusteredLightFallbackDescriptorSet,
            (fs.UseVSM && fs.ActiveVSMManager) ? activeSlot.VSMDescriptorSet : activeSlot.VSMFallbackDescriptorSet,
            activeSlot.BindlessSpace9Set};

        if (!m_DrawListBuilder->RenderOpaqueBatches(commands, fs.DrawList, drawBindState, m_Recorder,
                                                    drawRef, entityRef, byteRef)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("OpaqueAndSky: opaque draw recording failed");
        }

        if (context.Settings->EnableParticles && fs.VFXPass && fs.VFXPass->HasOpaqueMeshDraws()) {
            if (!fs.VFXPass->RecordOpaqueMeshDraws(
                    commands, m_Recorder, fs,
                    f.SceneTargetFormat, f.DepthFormat, f.SampleCount,
                    reflectionMRT, sssMRT, fs.ReverseWinding, drawRef, f.Stage1PreOpaqueRan)) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("OpaqueAndSky: opaque mesh VFX recording failed");
            }
        }

        if (m_FoliageImpostorPass &&
            m_FoliageImpostorPass->HasEligibleImpostors(*context.World) &&
            !reflectionMRT && !sssMRT) {
            uint32_t impostorInstances = 0u;
            const std::array<nri::Format, 1> impostorColorFmts{ f.SceneTargetFormat };
            const glm::vec3 camPos3(fs.SceneConstants.CameraPosition);
            if (m_FoliageImpostorPass->RenderImpostors(
                    commands,
                    *context.World,
                    *context.Camera,
                    impostorColorFmts,
                    f.DepthFormat,
                    f.SampleCount,
                    true,
                    drawRef,
                    impostorInstances,
                    &fs.SceneConstants.ViewProjection,
                    &camPos3)) {
                entityRef += impostorInstances;
                if (activeSlot.DescriptorPool.IsValid()) {
                    commands.SetDescriptorPool(activeSlot.DescriptorPool.GetNative());
                }
            }
        }

        const bool linearHdrOutput = context.Settings->EnableToneMapping || fs.CaptureLinearHdr;
        if (!m_SkyboxPass->RecordSkybox(
                commands, activeSlot.DescriptorPool, m_Recorder,
                *context.World, *context.Camera, *context.Settings,
                fs.Lighting.Scene, *m_Environment, fs.SceneConstants.CameraPosition,
                fs.JitterX, fs.JitterY, linearHdrOutput, reflectionMRT, sssMRT,
                f.SceneTargetFormat, f.DepthFormat, f.SampleCount, drawRef)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("OpaqueAndSky: skybox recording failed");
        }

        m_Recorder.EndRendering();
        return {};
    }

    void ForwardOpaquePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
        m_InFrame = false;
    }

} // namespace Kite::Passes
