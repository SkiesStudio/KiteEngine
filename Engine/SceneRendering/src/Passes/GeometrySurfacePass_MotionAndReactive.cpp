#include "GeometrySurfacePassInternal.hpp"

namespace Kite::Passes {
    using namespace RHI;
    using namespace Kite::Passes::Detail;


    bool GeometrySurfacePass::PrepareMotionVectors(RenderGraph& graph,
                                                   const RHIDevice& device,
                                                   ViewContext& viewCtx,
                                                   const SceneDrawList& drawList,
                                                   const SceneDrawListBuilder& builder,
                                                   nri::DescriptorSet* defaultDescriptorSet,
                                                   RHIBuffer*& outPassUniform,
                                                   nri::DescriptorSet* skinningPaletteSet,
                                                   nri::Descriptor* skinDrawConstantsCBV,
                                                   bool skipVisibilityBufferItems) const {
        outPassUniform = viewCtx.PreparePassUniform("MotionVectors", sizeof(RHIVelocitySceneConstants));
        if (!outPassUniform || !graph.DeclareRead("MotionVectors", outPassUniform->GetCBV())) return false;
        if (defaultDescriptorSet &&
            (!graph.DeclareRead("MotionVectors", defaultDescriptorSet) ||
             !graph.DeclareRead("MotionVectors", m_DefaultVelocityMaterialBuffer.GetCBV()))) {
            return false;
        }
        if ((skinningPaletteSet && !graph.DeclareRead("MotionVectors", skinningPaletteSet)) ||
            (skinDrawConstantsCBV && !graph.DeclareRead("MotionVectors", skinDrawConstantsCBV))) {
            return false;
        }
        for (const auto& item : drawList.OpaqueQueue) {
            if (!item.DepthWrite || (skipVisibilityBufferItems && item.HandledByVisibilityBuffer)) continue;
            if (item.IsSkinned) {
                if (!item.SkinnedMesh || !item.SkinnedMesh->IsValid()) continue;
                if (!SceneDrawListBuilder::DeclareSkinnedMesh(graph, device, "MotionVectors", *item.SkinnedMesh)) return false;
            } else {
                if (!item.Mesh || !item.Mesh->IsValid()) continue;
                if (!SceneDrawListBuilder::DeclareMesh(graph, device, "MotionVectors", *item.Mesh)) return false;
            }
            if (!item.UseCustomShader) {
                if (const auto* matRes = builder.GetMaterialDraw(item.DrawResourceIndex)) {
                    if (!graph.DeclareRead("MotionVectors", matRes->Constants.GetCBV()) ||
                        !graph.DeclareRead("MotionVectors", matRes->Set)) {
                        return false;
                    }
                }
            }
        }
        return true;
    }

    bool GeometrySurfacePass::RecordMotionVectors(RHICommandBuffer& commands,
                                                  const ViewContext& viewCtx,
                                                  const MotionVectorsRecordInputs& i,
                                                  PassRecorder& recorder) {
        if (!i.DrawList || !i.Builder || !i.VelocityTexture || !i.MotionPreviousDepth ||
            !i.SceneDepthDSV) {
            return false;
        }
        if (!recorder.BeginPass("MotionVectors")) return false;

        RHIVelocitySceneConstants velScene{};
        velScene.CurrJitteredVP = i.ViewProjectionZO;
        velScene.CurrUnjitteredVP = i.UnjitteredViewProjectionZO;
        velScene.PrevUnjitteredVP = i.TemporalSelection.HistoryValid
            ? viewCtx.Temporal().GetRebasedPreviousUnjitteredViewProjection(viewCtx.GetInput().ViewOriginD)
            : i.UnjitteredViewProjectionZO;
        velScene.InvCurrUnjitteredVP = glm::inverse(i.UnjitteredViewProjectionZO);
        velScene.VelocityParams = glm::vec4(
            i.TemporalSelection.HistoryValid ? 1.0f : 0.0f,
            static_cast<float>(i.Width),
            static_cast<float>(i.Height),
            i.EnableDecalCorrespondenceCheck ? 1.0f : 0.0f);
        auto& ubo = recorder.Uniform();
        if (!ubo.UpdateData(&velScene, sizeof(velScene))) return false;

        nri::AttachmentDesc velBgColorAttachment{};
        velBgColorAttachment.descriptor = i.VelocityTexture->GetRTV();
        velBgColorAttachment.loadOp = nri::LoadOp::CLEAR;
        velBgColorAttachment.storeOp = nri::StoreOp::STORE;
        velBgColorAttachment.clearValue.color.f = { 0.0f, 0.0f, 0.0f, 0.0f };

        nri::AttachmentDesc velBgAttachments[2]{ velBgColorAttachment, velBgColorAttachment };
        velBgAttachments[1].descriptor = i.MotionPreviousDepth->GetRTV();
        velBgAttachments[1].clearValue.color.f = { 0.0f, 0.0f, 0.0f, 0.0f };
        nri::RenderingDesc velBgRendering{};
        velBgRendering.colors = velBgAttachments;
        velBgRendering.colorNum = 2;

        const nri::Viewport vp = { 0.0f, 0.0f, static_cast<float>(i.Width), static_cast<float>(i.Height), 0.0f, 1.0f };
        const nri::Rect scissor = { 0, 0, static_cast<nri::Dim_t>(i.Width), static_cast<nri::Dim_t>(i.Height) };

        recorder.BeginRendering(velBgRendering);
        commands.SetViewport(vp);
        commands.SetScissor(scissor);
        commands.SetPipeline(m_VelocityBgPipeline);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_VelocityBgPipelineLayout);
        commands.SetRootDescriptor(0, ubo.GetCBV());
        commands.Draw(3, 1, 0, 0);
        ++i.DrawCallCount;
        recorder.EndRendering();

        const bool hasOpaqueVFXMeshes = i.RenderParticles && i.VFXPass && i.FrameState && i.VFXPass->HasOpaqueMeshDraws();
        const bool anyMesh = hasOpaqueVFXMeshes || std::any_of(i.DrawList->OpaqueQueue.begin(), i.DrawList->OpaqueQueue.end(),
            [&](const DrawItem& item) {
                return item.DepthWrite &&
                    (!i.SkipVisibilityBufferItems || !item.HandledByVisibilityBuffer) &&
                    (item.IsSkinned ? (item.SkinnedMesh && item.SkinnedMesh->IsValid())
                                    : (item.Mesh && item.Mesh->IsValid()));
            });
        if (anyMesh) {
            nri::AttachmentDesc velMeshAttachments[2]{ velBgAttachments[0], velBgAttachments[1] };
            for (auto& attachment : velMeshAttachments) attachment.loadOp = nri::LoadOp::LOAD;

            nri::AttachmentDesc velDepthAttachment{};
            velDepthAttachment.descriptor = i.SceneDepthDSV;
            velDepthAttachment.loadOp = nri::LoadOp::LOAD;
            velDepthAttachment.storeOp = nri::StoreOp::STORE;

            nri::RenderingDesc velMeshRendering{};
            velMeshRendering.colors = velMeshAttachments;
            velMeshRendering.colorNum = 2;
            velMeshRendering.depth = velDepthAttachment;

            recorder.BeginRendering(velMeshRendering);
            commands.SetViewport(vp);
            commands.SetScissor(scissor);
            commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_VelocityMeshPipelineLayout);
            commands.SetRootDescriptor(0, ubo.GetCBV());
            if (i.ForwardDescriptorPool && i.ForwardDescriptorPool->IsValid()) {
                i.ForwardDescriptorPool->Bind(commands.GetNative());
                if (i.PreparedVelocitySpace2Set) {
                    if (!recorder.BindDescriptor(2, i.PreparedVelocitySpace2Set, nri::BindPoint::GRAPHICS)) {
                        recorder.EndRendering();
                        return false;
                    }
                }
            } else if (m_FallbackVelocitySpace2Set) {
                m_FallbackVelocitySpace2Pool.Bind(commands.GetNative());
                if (!recorder.BindDescriptor(2, m_FallbackVelocitySpace2Set, nri::BindPoint::GRAPHICS)) {
                    recorder.EndRendering();
                    return false;
                }
            }
            nri::Pipeline* boundPipeline = nullptr;
            nri::Descriptor* boundMatCBV = nullptr;
            nri::DescriptorSet* boundMatSet = nullptr;
            bool boundSkinningSet = false;
            nri::Descriptor* boundSkinCBV = nullptr;
            uint32_t boundSkinCBOffset = UINT32_MAX;
            const RHIMeshView* boundMesh = nullptr;
            const RHISkinnedMeshView* boundSkinnedMesh = nullptr;
            for (const auto& item : i.DrawList->OpaqueQueue) {
                if (!item.DepthWrite ||
                    (i.SkipVisibilityBufferItems && item.HandledByVisibilityBuffer) ||
                    (item.IsSkinned ? (!item.SkinnedMesh || !item.SkinnedMesh->IsValid())
                                    : (!item.Mesh || !item.Mesh->IsValid()))) {
                    continue;
                }
                auto* meshPipeline = GetOrCreateVelocityMeshPipeline(i.DepthFormat, item.CullMode, i.ReverseWinding, item.IsSkinned);
                if (!meshPipeline) {
                    recorder.EndRendering();
                    return false;
                }
                if (boundPipeline != meshPipeline) {
                    commands.SetPipeline(meshPipeline);
                    boundPipeline = meshPipeline;
                }
                const MaterialDrawResources* matRes = item.UseCustomShader ? nullptr : i.Builder->GetMaterialDraw(item.DrawResourceIndex);
                if (matRes) {
                    if (boundMatCBV != matRes->Constants.GetCBV()) {
                        commands.SetRootDescriptor(1, matRes->Constants.GetCBV());
                        boundMatCBV = matRes->Constants.GetCBV();
                    }
                    if (boundMatSet != matRes->Set) {
                        if (!recorder.BindDescriptor(0, matRes->Set, nri::BindPoint::GRAPHICS)) {
                            recorder.EndRendering();
                            return false;
                        }
                        boundMatSet = matRes->Set;
                    }
                } else {
                    if (boundMatCBV != m_DefaultVelocityMaterialBuffer.GetCBV()) {
                        commands.SetRootDescriptor(1, m_DefaultVelocityMaterialBuffer.GetCBV());
                        boundMatCBV = m_DefaultVelocityMaterialBuffer.GetCBV();
                    }
                    if (i.DefaultDescriptorSet && boundMatSet != i.DefaultDescriptorSet) {
                        if (!recorder.BindDescriptor(0, i.DefaultDescriptorSet, nri::BindPoint::GRAPHICS)) {
                            recorder.EndRendering();
                            return false;
                        }
                        boundMatSet = i.DefaultDescriptorSet;
                    }
                }
                RHIVelocityObjectConstants objConsts{};
                objConsts.CurrModel = item.PushConsts.Model;
                if (i.TemporalSelection.HistoryValid) {
                    if (item.IsSkinned) {
                        objConsts.PrevModel = item.HasSkinMotionHistory ? item.PrevWorldTransform : glm::mat4(0.0f);
                    } else if (item.ResetStaticMotion) {
                        // A recycled UUID must not resurrect the former representation's transform.
                        objConsts.PrevModel = glm::mat4(0.0f);
                    } else {
                        objConsts.PrevModel = viewCtx.FindPreviousObjectTransform(
                            static_cast<uint32_t>(item.DiagnosticEntity), item.StableUUID)
                            .value_or(glm::mat4(0.0f));
                    }
                } else {
                    objConsts.PrevModel = glm::mat4(0.0f);
                }
                commands.SetRootConstants(0, &objConsts, sizeof(objConsts));
                if (item.IsSkinned) {
                    if (!i.SkinningPaletteSet || !i.SkinDrawConstantsCBV) {
                        recorder.EndRendering();
                        return false;
                    }
                    if (!boundSkinningSet) {
                        if (!recorder.BindDescriptor(1, i.SkinningPaletteSet, nri::BindPoint::GRAPHICS)) {
                            recorder.EndRendering();
                            return false;
                        }
                        boundSkinningSet = true;
                    }
                    if (boundSkinCBV != i.SkinDrawConstantsCBV || boundSkinCBOffset != item.SkinDrawCBOffset) {
                        commands.SetRootDescriptor(2, i.SkinDrawConstantsCBV, item.SkinDrawCBOffset);
                        boundSkinCBV = i.SkinDrawConstantsCBV;
                        boundSkinCBOffset = item.SkinDrawCBOffset;
                    }
                    if (boundSkinnedMesh != item.SkinnedMesh.get()) {
                        item.SkinnedMesh->Bind(commands);
                        boundSkinnedMesh = item.SkinnedMesh.get();
                        boundMesh = nullptr;
                    }
                    item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                    i.DrawCallCount += 1u;
                } else {
                    if (boundMesh != item.Mesh.get()) {
                        item.Mesh->Bind(commands);
                        boundMesh = item.Mesh.get();
                        boundSkinnedMesh = nullptr;
                    }
                    item.Mesh->DrawLOD(commands, item.LODIndex);
                    i.DrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
                }
            }
            if (hasOpaqueVFXMeshes) {
                if (!i.VFXPass->RecordOpaqueMeshVelocityDraws(
                        commands, recorder, *i.FrameState,
                        ubo.GetCBV(), i.DepthFormat, i.ReverseWinding, i.DrawCallCount)) {
                    recorder.EndRendering();
                    return false;
                }
            }
            recorder.EndRendering();
        }
        return true;
    }

    void GeometrySurfacePass::DeclareReactiveMask(RenderGraph& graph,
                                                  RenderGraph::Resource sceneDepth,
                                                  RenderGraph::Resource reactiveTarget) {
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;
        graph.AddPass("ReactiveMask", {
            { sceneDepth, Layout::DepthStencilWrite, Access::Write, Load::Load },
            { reactiveTarget, Layout::ColorAttachment, Access::Write, Load::Clear } });
    }

    bool GeometrySurfacePass::PrepareReactiveMask(RenderGraph& graph,
                                                  const RHIDevice& device,
                                                  ViewContext& viewCtx,
                                                  const SceneDrawList& drawList,
                                                  const SceneDrawListBuilder& builder,
                                                  nri::DescriptorSet* defaultDescriptorSet,
                                                  RHIBuffer*& outPassUniform,
                                                  nri::DescriptorSet* skinningPaletteSet,
                                                  nri::Descriptor* skinDrawConstantsCBV) const {
        outPassUniform = viewCtx.PreparePassUniform("ReactiveMask", sizeof(RHIVelocitySceneConstants));
        if (!outPassUniform || !graph.DeclareRead("ReactiveMask", outPassUniform->GetCBV())) return false;
        if ((skinningPaletteSet && !graph.DeclareRead("ReactiveMask", skinningPaletteSet)) ||
            (skinDrawConstantsCBV && !graph.DeclareRead("ReactiveMask", skinDrawConstantsCBV))) {
            return false;
        }
        auto declareReactiveQueue = [&](const std::vector<DrawItem>& queue, bool onlyReactiveFlagged) {
            for (const auto& item : queue) {
                if (item.IsSkinned) {
                    if (!item.SkinnedMesh || !item.SkinnedMesh->IsValid()) continue;
                } else if (!item.Mesh || !item.Mesh->IsValid()) {
                    continue;
                }
                const MaterialDrawResources* matRes = item.UseCustomShader ? nullptr : builder.GetMaterialDraw(item.DrawResourceIndex);
                if (matRes) {
                    if (onlyReactiveFlagged && !matRes->IsReactive) continue;
                    if (!graph.DeclareRead("ReactiveMask", matRes->Constants.GetCBV()) ||
                        !graph.DeclareRead("ReactiveMask", matRes->Set)) {
                        return false;
                    }
                } else if (!onlyReactiveFlagged) {
                    if (!graph.DeclareRead("ReactiveMask", m_DefaultReactiveMaterialBuffer.GetCBV()) ||
                        (defaultDescriptorSet && !graph.DeclareRead("ReactiveMask", defaultDescriptorSet))) {
                        return false;
                    }
                }
                if (item.IsSkinned) {
                    if (!SceneDrawListBuilder::DeclareSkinnedMesh(graph, device, "ReactiveMask", *item.SkinnedMesh)) return false;
                } else {
                    if (!SceneDrawListBuilder::DeclareMesh(graph, device, "ReactiveMask", *item.Mesh)) return false;
                }
            }
            return true;
        };
        return declareReactiveQueue(drawList.OpaqueQueue, true) &&
               declareReactiveQueue(drawList.TransparentQueue, false);
    }

    bool GeometrySurfacePass::RecordReactiveMask(RHICommandBuffer& commands,
                                                 const ReactiveMaskRecordInputs& i,
                                                 PassRecorder& recorder) {
        if (!i.DrawList || !i.Builder || !i.ReactiveTexture || !i.SceneDepthDSV) {
            return false;
        }
        if (!recorder.BeginPass("ReactiveMask")) return false;

        RHIVelocitySceneConstants velScene{};
        velScene.CurrJitteredVP = i.ViewProjectionZO;
        velScene.CurrUnjitteredVP = i.UnjitteredViewProjectionZO;
        velScene.PrevUnjitteredVP = i.UnjitteredViewProjectionZO;
        velScene.InvCurrUnjitteredVP = glm::inverse(i.UnjitteredViewProjectionZO);
        velScene.VelocityParams = glm::vec4(1.0f, static_cast<float>(i.Width), static_cast<float>(i.Height), 0.0f);
        auto& ubo = recorder.Uniform();
        if (!ubo.UpdateData(&velScene, sizeof(velScene))) return false;

        nri::AttachmentDesc reactColorAttachment{};
        reactColorAttachment.descriptor = i.ReactiveTexture->GetRTV();
        reactColorAttachment.loadOp = nri::LoadOp::CLEAR;
        reactColorAttachment.storeOp = nri::StoreOp::STORE;
        reactColorAttachment.clearValue.color.f = { 0.0f, 0.0f, 0.0f, 0.0f };

        nri::AttachmentDesc reactDepthAttachment{};
        reactDepthAttachment.descriptor = i.SceneDepthDSV;
        reactDepthAttachment.loadOp = nri::LoadOp::LOAD;
        reactDepthAttachment.storeOp = nri::StoreOp::STORE;

        nri::RenderingDesc reactRendering{};
        reactRendering.colors = &reactColorAttachment;
        reactRendering.colorNum = 1;
        reactRendering.depth = reactDepthAttachment;

        const nri::Viewport vp = { 0.0f, 0.0f, static_cast<float>(i.Width), static_cast<float>(i.Height), 0.0f, 1.0f };
        const nri::Rect scissor = { 0, 0, static_cast<nri::Dim_t>(i.Width), static_cast<nri::Dim_t>(i.Height) };

        recorder.BeginRendering(reactRendering);
        commands.SetViewport(vp);
        commands.SetScissor(scissor);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_VelocityMeshPipelineLayout);
        commands.SetRootDescriptor(0, ubo.GetCBV());
        if (i.ForwardDescriptorPool && i.ForwardDescriptorPool->IsValid()) {
            i.ForwardDescriptorPool->Bind(commands.GetNative());
            if (i.PreparedVelocitySpace2Set &&
                !recorder.BindDescriptor(2, i.PreparedVelocitySpace2Set, nri::BindPoint::GRAPHICS)) {
                recorder.EndRendering();
                return false;
            }
        } else if (m_FallbackVelocitySpace2Set) {
            m_FallbackVelocitySpace2Pool.Bind(commands.GetNative());
            if (!recorder.BindDescriptor(2, m_FallbackVelocitySpace2Set, nri::BindPoint::GRAPHICS)) {
                recorder.EndRendering();
                return false;
            }
        }

        nri::Pipeline* boundPipeline = nullptr;
        nri::Descriptor* boundMatCBV = nullptr;
        nri::DescriptorSet* boundMatSet = nullptr;
        bool boundSkinningSet = false;
        nri::Descriptor* boundSkinCBV = nullptr;
        uint32_t boundSkinCBOffset = UINT32_MAX;
        const RHIMeshView* boundMesh = nullptr;
        const RHISkinnedMeshView* boundSkinnedMesh = nullptr;
        auto drawReactiveItem = [&](const DrawItem& item, bool defaultToTransparent) -> bool {
            if (item.IsSkinned ? (!item.SkinnedMesh || !item.SkinnedMesh->IsValid())
                               : (!item.Mesh || !item.Mesh->IsValid())) {
                return true;
            }
            auto* meshPipeline = GetOrCreateReactiveMeshPipeline(i.DepthFormat, item.CullMode, i.ReverseWinding, item.IsSkinned);
            if (!meshPipeline) return false;
            if (boundPipeline != meshPipeline) {
                commands.SetPipeline(meshPipeline);
                boundPipeline = meshPipeline;
            }
            const MaterialDrawResources* matRes = item.UseCustomShader ? nullptr : i.Builder->GetMaterialDraw(item.DrawResourceIndex);
            if (matRes) {
                if (boundMatCBV != matRes->Constants.GetCBV()) {
                    commands.SetRootDescriptor(1, matRes->Constants.GetCBV());
                    boundMatCBV = matRes->Constants.GetCBV();
                }
                if (boundMatSet != matRes->Set) {
                    if (!recorder.BindDescriptor(0, matRes->Set, nri::BindPoint::GRAPHICS)) return false;
                    boundMatSet = matRes->Set;
                }
            } else {
                nri::Descriptor* fallbackCBV = defaultToTransparent ? m_DefaultReactiveMaterialBuffer.GetCBV() : m_DefaultVelocityMaterialBuffer.GetCBV();
                if (boundMatCBV != fallbackCBV) {
                    commands.SetRootDescriptor(1, fallbackCBV);
                    boundMatCBV = fallbackCBV;
                }
                if (i.DefaultDescriptorSet && boundMatSet != i.DefaultDescriptorSet) {
                    if (!recorder.BindDescriptor(0, i.DefaultDescriptorSet, nri::BindPoint::GRAPHICS)) return false;
                    boundMatSet = i.DefaultDescriptorSet;
                }
            }
            RHIVelocityObjectConstants objConsts{};
            objConsts.CurrModel = item.PushConsts.Model;
            objConsts.PrevModel = item.PushConsts.Model;
            commands.SetRootConstants(0, &objConsts, sizeof(objConsts));
            if (item.IsSkinned) {
                if (!i.SkinningPaletteSet || !i.SkinDrawConstantsCBV) return false;
                if (!boundSkinningSet) {
                    if (!recorder.BindDescriptor(1, i.SkinningPaletteSet, nri::BindPoint::GRAPHICS)) return false;
                    boundSkinningSet = true;
                }
                if (boundSkinCBV != i.SkinDrawConstantsCBV || boundSkinCBOffset != item.SkinDrawCBOffset) {
                    commands.SetRootDescriptor(2, i.SkinDrawConstantsCBV, item.SkinDrawCBOffset);
                    boundSkinCBV = i.SkinDrawConstantsCBV;
                    boundSkinCBOffset = item.SkinDrawCBOffset;
                }
                if (boundSkinnedMesh != item.SkinnedMesh.get()) {
                    item.SkinnedMesh->Bind(commands);
                    boundSkinnedMesh = item.SkinnedMesh.get();
                    boundMesh = nullptr;
                }
                item.SkinnedMesh->DrawSubmesh(commands, item.SubmeshIndex, 1u);
                i.DrawCallCount += 1u;
            } else {
                if (boundMesh != item.Mesh.get()) {
                    item.Mesh->Bind(commands);
                    boundMesh = item.Mesh.get();
                    boundSkinnedMesh = nullptr;
                }
                item.Mesh->DrawLOD(commands, item.LODIndex);
                i.DrawCallCount += static_cast<uint32_t>(item.Mesh->GetSubmeshCount());
            }
            return true;
        };

        for (const auto& item : i.DrawList->OpaqueQueue) {
            const MaterialDrawResources* matRes = item.UseCustomShader ? nullptr : i.Builder->GetMaterialDraw(item.DrawResourceIndex);
            if (matRes && matRes->IsReactive) {
                if (!drawReactiveItem(item, false)) {
                    recorder.EndRendering();
                    return false;
                }
            }
        }
        for (const auto& item : i.DrawList->TransparentQueue) {
            if (!drawReactiveItem(item, true)) {
                recorder.EndRendering();
                return false;
            }
        }
        if (i.RenderParticles && i.VFXPass && i.FrameState) {
            if (!i.VFXPass->RecordReactiveDraws(commands, recorder, *i.FrameState, i.DepthFormat, i.SampleCount, i.DrawCallCount)) {
                recorder.EndRendering();
                return false;
            }
        }
        recorder.EndRendering();
        return true;
    }

    RenderPassResult GeometrySurfacePass::ConfigureBinding(const RenderPassContext& context,
                                                           const std::optional<GeometrySurfaceFrameBinding>& binding) const {
        if (!IsInitialized()) {
            return RenderPassResult::Failed("GeometrySurfacePass: GPU resources not initialized");
        }
        if (!binding.has_value() || !binding->Enabled) {
            return { RenderPassStatus::Disabled, "GeometrySurfacePass: disabled" };
        }
        if (binding->Mode == GeometrySurfaceMode::MotionVectorsVisComposite &&
            (!m_VelVisCompositePipeline || !m_VelVisCompositeLayout.IsValid() ||
             !binding->VisReceiverMotionValidityTex || !binding->VisReceiverMotionValidityTex->IsValid() ||
             binding->VisReceiverMotionValidity == UINT32_MAX ||
             !binding->VelocityTexture || !binding->MotionPreviousDepthTexture)) {
            return { RenderPassStatus::Disabled, "MotionVectorsVisComposite: missing VisReceiverMotionValidity or outputs" };
        }
        if (!context.Graph || !context.Commands || !context.Commands->IsRecording() || !context.View) {
            return RenderPassResult::Failed("GeometrySurfacePass: incomplete active frame context");
        }
        return {};
    }

    void GeometrySurfacePass::DeclareBinding(RenderGraph& graph,
                                             const std::optional<GeometrySurfaceFrameBinding>& binding) const {
        if (!binding.has_value() || !binding->Enabled) return;
        const auto& f = *binding;
        switch (f.Mode) {
            case GeometrySurfaceMode::SurfaceNormals: {
                if (f.CopyReceiverNormal && f.VisReceiverNormal != UINT32_MAX) {
                    graph.AddPass("SurfaceNormalVisCopy", {
                        { f.VisReceiverNormal, RHIResourceLayout::CopySource, RenderGraph::Access::Read, RenderGraph::Load::None },
                        { f.SurfaceNormal, RHIResourceLayout::CopyDest, RenderGraph::Access::Write, RenderGraph::Load::None }
                    });
                }
                const bool sampleDecals = !f.ClearDepth && f.FrameState && f.FrameState->UseDecals;
                DeclareSurfaceNormal(graph, f.SurfaceNormalPassName,
                                     f.ClearDepth ? f.TargetDepth : f.SceneDepth,
                                     f.SurfaceNormal, f.ClearDepth,
                                     f.PreserveExistingNormal || f.CopyReceiverNormal,
                                     sampleDecals ? f.FrameState->DecalDBufferBaseColorRes : UINT32_MAX,
                                     sampleDecals ? f.FrameState->DecalDBufferNormalRes : UINT32_MAX,
                                     sampleDecals ? f.FrameState->DecalDBufferRoughMetalRes : UINT32_MAX);
                break;
            }
            case GeometrySurfaceMode::MotionVectors:
                DeclareMotionVectors(graph, f.SceneDepth, f.Velocity, f.MotionPreviousDepth,
                                     f.CurrDecalHashRes, f.PrevDecalHashRes);
                break;
            case GeometrySurfaceMode::MotionVectorsVisComposite:
                if (f.VisReceiverMotionValidity != UINT32_MAX) {
                    graph.AddPass("MotionVectorsVisComposite", {
                        { f.VisReceiverMotionValidity, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
                        { f.Velocity, RHIResourceLayout::ColorAttachment, RenderGraph::Access::ReadWrite, RenderGraph::Load::Load },
                        { f.MotionPreviousDepth, RHIResourceLayout::ColorAttachment, RenderGraph::Access::ReadWrite, RenderGraph::Load::Load }
                    });
                }
                break;
            case GeometrySurfaceMode::ReactiveMask:
                DeclareReactiveMask(graph, f.SceneDepth, f.Reactive);
                break;
        }
    }

    RenderPassResult GeometrySurfacePass::PrepareBinding(const RenderPassContext& context,
                                                         std::optional<GeometrySurfaceFrameBinding>& binding,
                                                         PassRecorder& recorder) const {
        if (!binding.has_value() || !binding->Enabled) {
            return RenderPassResult::Failed("GeometrySurfacePass: missing frame inputs");
        }
        auto& f = *binding;
        if (f.FrameState && f.FrameState->ForwardPass) {
            f.ForwardDescriptorPool = &f.FrameState->ForwardPass->GetDescriptorPool();
            f.DefaultDescriptorSet = f.FrameState->ForwardPass->GetDefaultDescriptorSet();
            f.ForwardOcclusionSet = f.ClearDepth
                ? f.FrameState->ForwardPass->GetDDGICaptureOcclusionSet()
                : f.FrameState->ForwardPass->GetForwardOcclusionDescriptorSet();
            if (f.Mode == GeometrySurfaceMode::SurfaceNormals) {
                f.SceneConstantCBV = f.FrameState->ForwardPass->GetSceneConstantBuffer().GetCBV();
            }
            f.SkinningPaletteSet = f.FrameState->Skinning.ForwardSkinningSet;
            f.SkinDrawConstantsCBV = f.FrameState->Skinning.DrawConstantsCBV;
        }
        if (f.FrameState && !f.FrameState->PrepareSceneQueues(*context.Graph)) {
            return RenderPassResult::Failed(f.FrameState->QueuesPrepareError.empty()
                ? "GeometrySurfacePass: scene queue preparation failed"
                : f.FrameState->QueuesPrepareError);
        }
        if (f.Mode == GeometrySurfaceMode::ReactiveMask && f.RenderParticles && f.VFXPass && f.FrameState) {
            if (!f.VFXPass->DeclareReactiveReads(*context.Graph, "ReactiveMask", *f.FrameState)) {
                return RenderPassResult::Failed("GeometrySurfacePass: ReactiveMask VFX read declaration failed");
            }
        }
        if (!f.DrawList || !f.Builder || !context.Graph || !context.View) {
            return RenderPassResult::Failed("GeometrySurfacePass: missing frame inputs");
        }
        const auto& device = RHIDevice::Get();
        recorder.Reset(&context);
        switch (f.Mode) {
            case GeometrySurfaceMode::SurfaceNormals:
                if (f.RenderParticles && f.VFXPass && f.FrameState &&
                    context.World && context.World->VFX.HasOpaqueMeshes()) {
                    std::string vfxErr;
                    if (!f.VFXPass->PrepareSharedGeometryAndDraws(
                            *f.FrameState, false, false, nullptr, f.Width, f.Height, *context.View, vfxErr) ||
                        !f.VFXPass->DeclareOpaqueMeshReads(*context.Graph, f.SurfaceNormalPassName, *f.FrameState, true, false)) {
                        return RenderPassResult::Failed(vfxErr.empty()
                            ? "GeometrySurfacePass: SurfaceNormal VFX prepare failed"
                            : vfxErr);
                    }
                }
                return PrepareSurfaceNormal(*context.Graph, device, f.SurfaceNormalPassName,
                                            *f.DrawList, *f.Builder, f.DefaultDescriptorSet,
                                            f.SceneConstantCBV, f.DefaultInstanceCBV,
                                            f.SkinningPaletteSet, f.SkinDrawConstantsCBV,
                                            f.SkipVisibilityBufferItems,
                                            f.ForwardOcclusionSet, f.ClearDepth)
                    ? RenderPassResult{}
                    : RenderPassResult::Failed("GeometrySurfacePass: SurfaceNormal prepare failed");
            case GeometrySurfaceMode::MotionVectors: {
                auto& passGraph = *context.Graph;
                nri::Descriptor* currSRV = (f.CurrDecalCorrespondenceHash && f.CurrDecalCorrespondenceHash->IsValid())
                    ? f.CurrDecalCorrespondenceHash->GetSRV() : m_FallbackDecalHashTexture.GetSRV();
                nri::Descriptor* prevSRV = (f.PrevDecalCorrespondenceHash && f.PrevDecalCorrespondenceHash->IsValid())
                    ? f.PrevDecalCorrespondenceHash->GetSRV() : m_FallbackDecalHashTexture.GetSRV();
                if (f.ForwardDescriptorPool && f.ForwardDescriptorPool->IsValid()) {
                    f.PreparedVelocitySpace2Set = AcquireReusableDescriptorSet(
                        m_MotionVectorsSpace2Sets, *f.ForwardDescriptorPool, m_VelocityMeshPipelineLayout, 2u);
                    if (!f.PreparedVelocitySpace2Set ||
                        !f.ForwardDescriptorPool->UpdateTextureRange(f.PreparedVelocitySpace2Set, 0u, 0u, { currSRV, prevSRV }) ||
                        !passGraph.DeclareRead("MotionVectors", f.PreparedVelocitySpace2Set) ||
                        !passGraph.DeclareRead("MotionVectors", currSRV) ||
                        !passGraph.DeclareRead("MotionVectors", prevSRV)) {
                        return RenderPassResult::Failed("GeometrySurfacePass: MotionVectors space2 decal hash prepare failed");
                    }
                } else {
                    f.PreparedVelocitySpace2Set = m_FallbackVelocitySpace2Set;
                    if ((m_FallbackVelocitySpace2Set && !passGraph.DeclareRead("MotionVectors", m_FallbackVelocitySpace2Set)) ||
                        (m_FallbackDecalHashTexture.IsValid() && !passGraph.DeclareRead("MotionVectors", m_FallbackDecalHashTexture.GetSRV()))) {
                        return RenderPassResult::Failed("GeometrySurfacePass: MotionVectors fallback space2 prepare failed");
                    }
                }
                RHIBuffer* passUniform = nullptr;
                if (!PrepareMotionVectors(*context.Graph, device, *context.View, *f.DrawList, *f.Builder,
                                          f.DefaultDescriptorSet, passUniform,
                                          f.SkinningPaletteSet, f.SkinDrawConstantsCBV,
                                          f.SkipVisibilityBufferItems) ||
                    !passUniform) {
                    return RenderPassResult::Failed("GeometrySurfacePass: MotionVectors prepare failed");
                }
                if (f.RenderParticles && f.VFXPass && f.FrameState &&
                    context.World && context.World->VFX.HasOpaqueMeshes()) {
                    std::string vfxErr;
                    if (!f.VFXPass->PrepareSharedGeometryAndDraws(
                            *f.FrameState, false, false, nullptr, f.Width, f.Height, *context.View, vfxErr) ||
                        !f.VFXPass->DeclareOpaqueMeshReads(*context.Graph, "MotionVectors", *f.FrameState, false, true)) {
                        return RenderPassResult::Failed(vfxErr.empty()
                            ? "GeometrySurfacePass: MotionVectors VFX prepare failed"
                            : vfxErr);
                    }
                }
                return recorder.RegisterUniform("MotionVectors", passUniform)
                    ? RenderPassResult{}
                    : RenderPassResult::Failed("GeometrySurfacePass: MotionVectors register uniform failed");
            }
            case GeometrySurfaceMode::MotionVectorsVisComposite: {
                if (!f.ForwardDescriptorPool || !f.ForwardDescriptorPool->IsValid() ||
                    !f.VisReceiverMotionValidityTex || !f.VisReceiverMotionValidityTex->IsValid()) {
                    return RenderPassResult::Failed("GeometrySurfacePass: MotionVectorsVisComposite missing pool or ReceiverMotionValidity");
                }
                f.PreparedVisMotionCompositeSet = AcquireReusableDescriptorSet(
                    m_VisCompositeSets, *f.ForwardDescriptorPool, m_VelVisCompositeLayout, 0u);
                if (!f.PreparedVisMotionCompositeSet ||
                    !f.ForwardDescriptorPool->UpdateTextureRange(f.PreparedVisMotionCompositeSet, 0u, 0u,
                        { f.VisReceiverMotionValidityTex->GetSRV() }) ||
                    !context.Graph->DeclareRead("MotionVectorsVisComposite", f.PreparedVisMotionCompositeSet) ||
                    !context.Graph->DeclareRead("MotionVectorsVisComposite", f.VisReceiverMotionValidityTex->GetSRV())) {
                    return RenderPassResult::Failed("GeometrySurfacePass: MotionVectorsVisComposite prepare failed");
                }
                return {};
            }
            case GeometrySurfaceMode::ReactiveMask: {
                auto& passGraph = *context.Graph;
                nri::Descriptor* currSRV = m_FallbackDecalHashTexture.GetSRV();
                nri::Descriptor* prevSRV = m_FallbackDecalHashTexture.GetSRV();
                if (f.ForwardDescriptorPool && f.ForwardDescriptorPool->IsValid()) {
                    f.PreparedVelocitySpace2Set = AcquireReusableDescriptorSet(
                        m_ReactiveMaskSpace2Sets, *f.ForwardDescriptorPool, m_VelocityMeshPipelineLayout, 2u);
                    if (!f.PreparedVelocitySpace2Set ||
                        !f.ForwardDescriptorPool->UpdateTextureRange(f.PreparedVelocitySpace2Set, 0u, 0u, { currSRV, prevSRV }) ||
                        !passGraph.DeclareRead("ReactiveMask", f.PreparedVelocitySpace2Set) ||
                        !passGraph.DeclareRead("ReactiveMask", currSRV)) {
                        return RenderPassResult::Failed("GeometrySurfacePass: ReactiveMask space2 decal hash prepare failed");
                    }
                } else {
                    f.PreparedVelocitySpace2Set = m_FallbackVelocitySpace2Set;
                    if ((m_FallbackVelocitySpace2Set && !passGraph.DeclareRead("ReactiveMask", m_FallbackVelocitySpace2Set)) ||
                        (m_FallbackDecalHashTexture.IsValid() && !passGraph.DeclareRead("ReactiveMask", m_FallbackDecalHashTexture.GetSRV()))) {
                        return RenderPassResult::Failed("GeometrySurfacePass: ReactiveMask fallback space2 prepare failed");
                    }
                }
                RHIBuffer* passUniform = nullptr;
                if (!PrepareReactiveMask(*context.Graph, device, *context.View, *f.DrawList, *f.Builder,
                                         f.DefaultDescriptorSet, passUniform,
                                         f.SkinningPaletteSet, f.SkinDrawConstantsCBV) ||
                    !passUniform) {
                    return RenderPassResult::Failed("GeometrySurfacePass: ReactiveMask prepare failed");
                }
                return recorder.RegisterUniform("ReactiveMask", passUniform)
                    ? RenderPassResult{}
                    : RenderPassResult::Failed("GeometrySurfacePass: ReactiveMask register uniform failed");
            }
        }
        return RenderPassResult::Failed("GeometrySurfacePass: unknown mode");
    }

    RenderPassResult GeometrySurfacePass::RecordBinding(const RenderPassContext& context,
                                                        const std::optional<GeometrySurfaceFrameBinding>& binding,
                                                        PassRecorder& recorder) {
        if (!context.Commands || !context.View || !binding.has_value() || !binding->DrawList || !binding->Builder) {
            return RenderPassResult::Failed("GeometrySurfacePass: missing record inputs");
        }
        recorder.SetContext(&context);
        const auto& f = *binding;
        uint32_t localDraws = 0;
        uint32_t& drawRef = f.DrawCallCount ? *f.DrawCallCount : localDraws;
        bool ok = false;
        switch (f.Mode) {
            case GeometrySurfaceMode::SurfaceNormals:
                if (f.CopyReceiverNormal && f.VisReceiverNormal != UINT32_MAX) {
                    if (!f.VisReceiverNormalTex || !f.VisReceiverNormalTex->IsValid() ||
                        !f.OpaqueSceneNormal || !f.OpaqueSceneNormal->IsValid() ||
                        f.VisReceiverNormalTex->GetWidth() != f.OpaqueSceneNormal->GetWidth() ||
                        f.VisReceiverNormalTex->GetHeight() != f.OpaqueSceneNormal->GetHeight() ||
                        !recorder.BeginPass("SurfaceNormalVisCopy")) {
                        return RenderPassResult::Failed("SurfaceNormalVisCopy: invalid normal copy state");
                    }
                    context.Commands->CopyTexture(*f.OpaqueSceneNormal->GetNative(), nullptr,
                                                  *f.VisReceiverNormalTex->GetNative(), nullptr);
                }
                ok = RecordSurfaceNormal(*context.Commands, *context.View,
                    { f.DrawList, f.Builder, f.OpaqueSceneNormal, f.OpaqueSceneDepth,
                      f.SceneDepthDSV, f.DepthFormat, f.SampleCount, f.Width, f.Height,
                      f.UseGTAO, f.ReverseWinding, f.SurfaceNormalPassName,
                      f.RenderParticles, f.VFXPass, f.FrameState,
                      f.ForwardDescriptorPool, f.DefaultDescriptorSet, f.SceneConstantCBV,
                      f.DefaultInstanceCBV, f.SkinningPaletteSet, f.SkinDrawConstantsCBV, drawRef,
                      f.SkipVisibilityBufferItems, f.PreserveExistingNormal, f.ForwardOcclusionSet },
                    recorder);
                break;
            case GeometrySurfaceMode::MotionVectors:
                ok = RecordMotionVectors(*context.Commands, *context.View,
                    { f.DrawList, f.Builder, f.VelocityTexture, f.MotionPreviousDepthTexture,
                      f.SceneDepthDSV, f.DepthFormat, f.Width, f.Height, f.ReverseWinding,
                      f.RenderParticles, f.VFXPass, f.FrameState,
                      f.ViewProjectionZO, f.UnjitteredViewProjectionZO, f.TemporalSelection,
                      f.ForwardDescriptorPool, f.DefaultDescriptorSet, f.SkinningPaletteSet, f.SkinDrawConstantsCBV,
                      drawRef, f.PreparedVelocitySpace2Set, f.EnableDecalCorrespondenceCheck,
                      f.SkipVisibilityBufferItems },
                    recorder);
                break;
            case GeometrySurfaceMode::MotionVectorsVisComposite: {
                if (!m_VelVisCompositePipeline || !f.VelocityTexture || !f.MotionPreviousDepthTexture ||
                    !f.ForwardDescriptorPool || !f.PreparedVisMotionCompositeSet ||
                    !recorder.BeginPass("MotionVectorsVisComposite")) {
                    ok = false;
                    break;
                }
                nri::AttachmentDesc compAttachments[2]{};
                compAttachments[0].descriptor = f.VelocityTexture->GetRTV();
                compAttachments[0].loadOp = nri::LoadOp::LOAD;
                compAttachments[0].storeOp = nri::StoreOp::STORE;
                compAttachments[1].descriptor = f.MotionPreviousDepthTexture->GetRTV();
                compAttachments[1].loadOp = nri::LoadOp::LOAD;
                compAttachments[1].storeOp = nri::StoreOp::STORE;

                nri::RenderingDesc compDesc{};
                compDesc.colors = compAttachments;
                compDesc.colorNum = 2;

                const nri::Viewport vp = { 0.0f, 0.0f, static_cast<float>(f.Width), static_cast<float>(f.Height), 0.0f, 1.0f };
                const nri::Rect scissor = { 0, 0, static_cast<nri::Dim_t>(f.Width), static_cast<nri::Dim_t>(f.Height) };

                recorder.BeginRendering(compDesc);
                context.Commands->SetViewport(vp);
                context.Commands->SetScissor(scissor);
                context.Commands->SetPipelineLayout(nri::BindPoint::GRAPHICS, m_VelVisCompositeLayout);
                f.ForwardDescriptorPool->Bind(context.Commands->GetNative());
                ok = recorder.BindDescriptor(0, f.PreparedVisMotionCompositeSet, nri::BindPoint::GRAPHICS);
                if (ok) {
                    context.Commands->SetPipeline(m_VelVisCompositePipeline);
                    context.Commands->Draw(3, 1, 0, 0);
                    ++drawRef;
                }
                recorder.EndRendering();
                break;
            }
            case GeometrySurfaceMode::ReactiveMask:
                ok = RecordReactiveMask(*context.Commands,
                    { f.DrawList, f.Builder, f.ReactiveTexture, f.SceneDepthDSV, f.DepthFormat,
                      f.SampleCount, f.Width, f.Height, f.ReverseWinding, f.RenderParticles,
                      f.VFXPass, f.FrameState, f.ViewProjectionZO,
                      f.UnjitteredViewProjectionZO, f.ForwardDescriptorPool, f.DefaultDescriptorSet,
                      f.SkinningPaletteSet, f.SkinDrawConstantsCBV, drawRef, f.PreparedVelocitySpace2Set },
                    recorder);
                break;
        }
        return ok ? RenderPassResult{} : RenderPassResult::Failed("GeometrySurfacePass: recording failed");
    }

    RenderPassResult GeometrySurfacePass::Configure(const RenderPassContext& context) {
        return ConfigureBinding(context, m_Frame);
    }

    void GeometrySurfacePass::Declare(RenderGraph& graph) {
        DeclareBinding(graph, m_Frame);
    }

    RenderPassResult GeometrySurfacePass::Prepare(const RenderPassContext& context) {
        return PrepareBinding(context, m_Frame, m_Recorder);
    }

    RenderPassResult GeometrySurfacePass::Record(const RenderPassContext& context) {
        return RecordBinding(context, m_Frame, m_Recorder);
    }

    void GeometrySurfacePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Frame.reset();
    }

    RenderPassResult GeometrySurfacePass::StagePass::Configure(const RenderPassContext& context) {
        return m_Owner->ConfigureBinding(context, m_Binding);
    }

    void GeometrySurfacePass::StagePass::Declare(RenderGraph& graph) {
        m_Owner->DeclareBinding(graph, m_Binding);
    }

    RenderPassResult GeometrySurfacePass::StagePass::Prepare(const RenderPassContext& context) {
        return m_Owner->PrepareBinding(context, m_Binding, m_Recorder);
    }

    RenderPassResult GeometrySurfacePass::StagePass::Record(const RenderPassContext& context) {
        return m_Owner->RecordBinding(context, m_Binding, m_Recorder);
    }

    void GeometrySurfacePass::StagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Binding.reset();
    }

} // namespace Kite::Passes
