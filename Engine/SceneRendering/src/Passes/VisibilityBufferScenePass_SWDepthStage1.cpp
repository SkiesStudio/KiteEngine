#include "VisibilityBufferScenePassInternal.hpp"

namespace Kite::Passes {
    using namespace Kite::RHI;
    using namespace Kite::Passes::Detail;


    // -------------------------------------------------------------------------
    // SWRasterStagePass ("VisBufferSWRaster" - M26-D1.1/D1.2)
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::SWRasterStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            !m_Owner->m_Binding->EnableSWRasterAndDepthExport) {
            return { RenderPassStatus::Disabled, "VisBufferSWRaster: disabled" };
        }
        if (!m_Owner->IsSWRasterAvailable() || !m_Owner->m_ActiveViewRes || !m_Owner->m_Binding->FrameState) {
            return { RenderPassStatus::Disabled, "VisBufferSWRaster: unavailable or missing binding" };
        }
        return {};
    }

    void VisibilityBufferScenePass::SWRasterStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            !m_Owner->m_Binding->EnableSWRasterAndDepthExport || !m_Owner->IsSWRasterAvailable()) {
            return;
        }
        const auto& b = *m_Owner->m_Binding;
        if (!b.VisBuffer64UsesBufferFallback && b.VisBuffer64ImageRes != UINT32_MAX) {
            graph.AddPass(GetName(), {
                { b.VisBuffer64ImageRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None }
            });
        } else {
            graph.AddPass(GetName(), {});
        }
    }

    RenderPassResult VisibilityBufferScenePass::SWRasterStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("VisBufferSWRaster: frame not prepared");
        }
        m_Recorder.Reset(&context);
        const auto& b = *m_Owner->m_Binding;
        const auto& fs = *b.FrameState;
        const bool runIndirect = m_Owner->m_HasEligibleDraws && m_Owner->m_SWRasterActiveForFrame &&
                                 fs.GeometryArena && fs.GeometryArena->GetBuffer() && fs.InstanceSlice.Buffer;

        VisBufferSWDispatchInputs swIn{};
        swIn.Target.Width = b.Width;
        swIn.Target.Height = b.Height;
        swIn.Target.UseBufferFallback = b.VisBuffer64UsesBufferFallback;
        swIn.Target.ImageTarget = b.VisBuffer64UsesBufferFallback ? nullptr : b.VisBuffer64ImageTex;
        swIn.Target.BufferTarget = b.VisBuffer64UsesBufferFallback ? b.VisBuffer64Buffer : nullptr;
        swIn.ViewProjection = b.ViewProjectionZO;
        swIn.CameraPosition = context.Camera->GetPosition();
        swIn.NearClip = std::max(0.001f, context.Camera->GetNearClip());
        swIn.Instances = (fs.InstanceSlice.Buffer && fs.InstanceSlice.Buffer->IsValid())
            ? fs.InstanceSlice.Buffer : &m_Owner->m_SWRasterDummyBuffer;
        swIn.SelectedClusters = m_Owner->m_DAGSelector.GetSelectedClustersBuffer();
        swIn.GeometryArena = (fs.GeometryArena && fs.GeometryArena->GetBuffer() && fs.GeometryArena->GetBuffer()->IsValid())
            ? fs.GeometryArena->GetBuffer() : &m_Owner->m_SWRasterDummyBuffer;
        swIn.DeformedArena = fs.DeformedSkinSlice.DeformedArenaBuffer;
        swIn.VGPagePool = b.VGBindings.Active ? b.VGBindings.PagePool : nullptr;
        if (runIndirect) {
            swIn.SWClusterQueue = m_Owner->m_DAGSelector.GetSWClusterQueueBuffer();
            swIn.QueueDispatchArgs = m_Owner->m_DAGSelector.GetQueueDispatchArgsBuffer();
            swIn.QueueDispatchArgsOffsetBytes = 3ull * sizeof(GPUBVHDispatchArg);
            swIn.UseIndirectQueue = true;
            swIn.ClusterCount = m_Owner->m_DAGSelector.GetMaxOutputClusters();
        } else {
            swIn.UseIndirectQueue = false;
            swIn.ClusterCount = 0u;
        }
        if (!m_Owner->m_SWRasterizer.Prepare(swIn) ||
            !m_Owner->m_SWRasterizer.DeclareClearAndRasterReads(*context.Graph, GetName(), swIn)) {
            return RenderPassResult::Failed("VisBufferSWRaster: Prepare failed: " + m_Owner->m_SWRasterizer.GetDiagnostic());
        }
        if (runIndirect && m_Owner->m_ProgSWRasterActiveForFrame) {
            VisBufferSWDispatchInputs progIn = swIn;
            progIn.SWClusterQueue = m_Owner->m_DAGSelector.GetProgrammableQueueBuffer();
            progIn.QueueDispatchArgs = m_Owner->m_DAGSelector.GetQueueDispatchArgsBuffer();
            progIn.QueueDispatchArgsOffsetBytes = 5ull * sizeof(GPUBVHDispatchArg);
            const float windSpeed = (fs.World && fs.World->Wind.Enabled != 0u)
                ? std::max(0.0f, fs.World->Wind.GlobalDirAndSpeed.w)
                : 0.0f;
            const float windFreq = fs.World ? std::max(0.1f, fs.World->Wind.GlobalGustAndTurb.y * 4.0f) : 1.5f;
            if (!m_Owner->m_SWRasterizer.PrepareProgrammable(progIn, b.TimeParams.x, windSpeed, windFreq) ||
                !m_Owner->m_SWRasterizer.DeclareProgrammableRasterReads(*context.Graph, GetName(), progIn)) {
                return RenderPassResult::Failed("VisBufferSWRaster: PrepareProgrammable failed: " + m_Owner->m_SWRasterizer.GetDiagnostic());
            }
        }
        if (runIndirect && m_Owner->m_TessDiceActiveForFrame) {
            VisBufferTessDispatchInputs tessIn{};
            tessIn.Base = swIn;
            tessIn.Base.SWClusterQueue = m_Owner->m_DAGSelector.GetProgrammableQueueBuffer();
            tessIn.Base.QueueDispatchArgs = m_Owner->m_DAGSelector.GetQueueDispatchArgsBuffer();
            tessIn.Base.QueueDispatchArgsOffsetBytes = 5ull * sizeof(GPUBVHDispatchArg);
            tessIn.DisplacementMagnitude = m_Owner->m_TessMaxDisplacementMagnitude;
            tessIn.DisplacementCenter = m_Owner->m_TessDisplacementCenter;
            tessIn.TargetEdgePixels = context.Settings ? context.Settings->NaniteTessellationTargetEdgePx : 2.0f;
            tessIn.MaxSubdiv = context.Settings ? context.Settings->NaniteTessellationMaxSubdiv : 4u;
            tessIn.FadeStart = context.Settings ? context.Settings->NaniteTessellationFadeStart : 12.0f;
            tessIn.FadeEnd = context.Settings ? context.Settings->NaniteTessellationFadeEnd : 24.0f;
            if (!m_Owner->m_SWRasterizer.PrepareTessellation(tessIn) ||
                !m_Owner->m_SWRasterizer.DeclareTessellationReads(*context.Graph, GetName(), tessIn)) {
                return RenderPassResult::Failed("VisBufferSWRaster: PrepareTessellation failed: " + m_Owner->m_SWRasterizer.GetDiagnostic());
            }
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::SWRasterStagePass::Record(const RenderPassContext& context) {
        KITE_PROFILE_SCOPE("VisBufferSWRaster::Record");
        if (!m_Owner->m_Binding.has_value() || !context.Commands) {
            return RenderPassResult::Failed("VisBufferSWRaster: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisBufferSWRaster: BeginPass failed: " + context.Graph->GetError());
        }
        if (!m_Owner->m_SWRasterizer.RecordClearAndRaster(*context.Commands)) {
            return RenderPassResult::Failed("VisBufferSWRaster: RecordClearAndRaster failed");
        }
        if (m_Owner->m_Binding->FrameState && m_Owner->m_Binding->FrameState->DispatchCount) {
            m_Owner->m_Binding->FrameState->DispatchCount += 2u;
        }
        if (m_Owner->m_ProgSWRasterActiveForFrame && m_Owner->m_SWRasterizer.IsProgrammablePrepared()) {
            if (!m_Owner->m_SWRasterizer.RecordProgrammableRaster(*context.Commands)) {
                return RenderPassResult::Failed("VisBufferSWRaster: RecordProgrammableRaster failed");
            }
            if (m_Owner->m_Binding->FrameState && m_Owner->m_Binding->FrameState->DispatchCount) {
                m_Owner->m_Binding->FrameState->DispatchCount += 1u;
            }
        }
        if (m_Owner->m_TessDiceActiveForFrame && m_Owner->m_SWRasterizer.IsTessellationPrepared()) {
            if (!m_Owner->m_SWRasterizer.RecordTessellationDice(*context.Commands)) {
                return RenderPassResult::Failed("VisBufferSWRaster: RecordTessellationDice failed");
            }
            if (m_Owner->m_Binding->FrameState && m_Owner->m_Binding->FrameState->DispatchCount) {
                m_Owner->m_Binding->FrameState->DispatchCount += 2u;
            }
        }
        return {};
    }

    void VisibilityBufferScenePass::SWRasterStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // DepthExportStagePass ("VisBufferDepthExport" - M26-D1.2, strict pre-M28 ordering)
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::DepthExportStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            !m_Owner->m_Binding->EnableSWRasterAndDepthExport) {
            return { RenderPassStatus::Disabled, "VisBufferDepthExport: disabled" };
        }
        if (!m_Owner->IsSWRasterAvailable() || !m_Owner->m_ActiveViewRes ||
            !m_Owner->m_Binding->SceneDepthDSV) {
            return { RenderPassStatus::Disabled, "VisBufferDepthExport: unavailable or missing targets" };
        }
        return {};
    }

    void VisibilityBufferScenePass::DepthExportStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            !m_Owner->m_Binding->EnableSWRasterAndDepthExport || !m_Owner->IsSWRasterAvailable()) {
            return;
        }
        const auto& b = *m_Owner->m_Binding;
        std::vector<RenderGraph::Use> uses = {
            { b.VisBufferTarget, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Load },
            { b.SceneDepth, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Load }
        };
        if (!b.VisBuffer64UsesBufferFallback && b.VisBuffer64ImageRes != UINT32_MAX) {
            uses.push_back({ b.VisBuffer64ImageRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None });
        }
        graph.AddPass(GetName(), std::move(uses));
    }

    RenderPassResult VisibilityBufferScenePass::DepthExportStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            !m_Owner->m_ActiveViewRes || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("VisBufferDepthExport: frame not prepared");
        }
        m_Recorder.Reset(&context);
        const auto& b = *m_Owner->m_Binding;
        const auto& viewRes = *m_Owner->m_ActiveViewRes;

        VisBufferDepthExportInputs expIn{};
        expIn.Source64.Width = b.Width;
        expIn.Source64.Height = b.Height;
        expIn.Source64.UseBufferFallback = b.VisBuffer64UsesBufferFallback;
        expIn.Source64.ImageTarget = b.VisBuffer64UsesBufferFallback ? nullptr : b.VisBuffer64ImageTex;
        expIn.Source64.BufferTarget = b.VisBuffer64UsesBufferFallback ? b.VisBuffer64Buffer : nullptr;
        expIn.VisBuffer = &viewRes.VisBuffer;
        expIn.SceneDepth = b.DepthTextureWrapper;
        expIn.SceneDepthDSVOverride = b.SceneDepthDSV;
        expIn.DepthFormat = b.DepthFormat;

        if (!m_Owner->m_SWRasterizer.PrepareDepthExport(expIn, false) ||
            !m_Owner->m_SWRasterizer.DeclareDepthExportReads(*context.Graph, GetName(), expIn)) {
            return RenderPassResult::Failed("VisBufferDepthExport: PrepareDepthExport failed: " + m_Owner->m_SWRasterizer.GetDiagnostic());
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::DepthExportStagePass::Record(const RenderPassContext& context) {
        KITE_PROFILE_SCOPE("VisBufferDepthExport::Record");
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_ActiveViewRes || !context.Commands) {
            return RenderPassResult::Failed("VisBufferDepthExport: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisBufferDepthExport: BeginPass failed: " + context.Graph->GetError());
        }
        const auto& b = *m_Owner->m_Binding;
        const auto& viewRes = *m_Owner->m_ActiveViewRes;

        nri::AttachmentDesc vc{};
        vc.descriptor = viewRes.VisBuffer.GetRTV();
        vc.loadOp = nri::LoadOp::LOAD;
        vc.storeOp = nri::StoreOp::STORE;

        nri::AttachmentDesc vd{};
        vd.descriptor = b.SceneDepthDSV;
        vd.loadOp = nri::LoadOp::LOAD;
        vd.storeOp = nri::StoreOp::STORE;

        nri::RenderingDesc rd{};
        rd.colors = &vc;
        rd.colorNum = 1u;
        rd.depth = vd;
        m_Recorder.BeginRendering(rd);

        VisBufferDepthExportInputs expIn{};
        expIn.Source64.Width = b.Width;
        expIn.Source64.Height = b.Height;
        expIn.Source64.UseBufferFallback = b.VisBuffer64UsesBufferFallback;
        expIn.Source64.ImageTarget = b.VisBuffer64UsesBufferFallback ? nullptr : b.VisBuffer64ImageTex;
        expIn.Source64.BufferTarget = b.VisBuffer64UsesBufferFallback ? b.VisBuffer64Buffer : nullptr;
        expIn.VisBuffer = &viewRes.VisBuffer;
        expIn.SceneDepth = b.DepthTextureWrapper;
        expIn.SceneDepthDSVOverride = b.SceneDepthDSV;
        expIn.DepthFormat = b.DepthFormat;

        if (!m_Owner->m_SWRasterizer.RecordDepthExport(*context.Commands, expIn, false)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("VisBufferDepthExport: RecordDepthExport failed");
        }
        m_Recorder.EndRendering();
        if (b.FrameState && b.FrameState->DrawCallCount) {
            *b.FrameState->DrawCallCount += 1u;
        }
        return {};
    }

    void VisibilityBufferScenePass::DepthExportStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // Stage1ExtractStagePass ("VisBufferStage1Extract")
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::Stage1ExtractStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_Binding->RunStage1Extract) {
            return { RenderPassStatus::Disabled, "VisBufferStage1Extract: disabled" };
        }
        if (!m_Owner->IsValid() || !m_Owner->m_Pass.IsStage1ExtractAvailable() ||
            !m_Owner->m_ActiveViewRes || !m_Owner->m_Binding->FrameState ||
            !m_Owner->m_Binding->Stage1GeomNormalTex || !m_Owner->m_Binding->Stage1GeomNormalTex->IsValid() ||
            !m_Owner->m_Binding->Stage1LayerMaskTex || !m_Owner->m_Binding->Stage1LayerMaskTex->IsValid()) {
            return RenderPassResult::Failed("VisBufferStage1Extract: missing Stage 1 targets or extract pipeline");
        }
        return {};
    }

    void VisibilityBufferScenePass::Stage1ExtractStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_Binding->RunStage1Extract ||
            !m_Owner->m_ActiveViewRes) {
            return;
        }
        const auto& b = *m_Owner->m_Binding;
        graph.AddPass(GetName(), {
            { b.VisBufferTarget, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.Stage1GeomNormalRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
            { b.Stage1LayerMaskRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None }
        });
    }

    RenderPassResult VisibilityBufferScenePass::Stage1ExtractStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_Binding->RunStage1Extract ||
            !m_Owner->m_ActiveViewRes || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("VisBufferStage1Extract: frame not prepared");
        }
        m_Recorder.Reset(&context);
        const auto& b = *m_Owner->m_Binding;
        const auto& fs = *b.FrameState;
        const auto& viewRes = *m_Owner->m_ActiveViewRes;
        VisStage1ExtractDispatchInputs in{};
        in.ViewProjection = b.ViewProjectionZO;
        in.Width = b.Width;
        in.Height = b.Height;
        in.DrawRecordCount = m_Owner->m_HasEligibleDraws ? m_Owner->m_DAGSelector.GetMaxOutputClusters() : 0u;
        in.TimeSeconds = b.TimeParams.x;
        in.VisBuffer = &viewRes.VisBuffer;
        in.GeometryArena = fs.GeometryArena ? fs.GeometryArena->GetBuffer() : nullptr;
        in.DeformedArena = fs.DeformedSkinSlice.DeformedArenaBuffer;
        in.VGPagePool = b.VGBindings.Active ? b.VGBindings.PagePool : nullptr;
        in.Instances = fs.InstanceSlice.Buffer;
        in.DrawRecords = m_Owner->m_HasEligibleDraws ? m_Owner->m_DAGSelector.GetVisDrawRecordsBuffer() : nullptr;
        in.WindCBV = nullptr;
        in.Bindless = &RHIBindlessRegistry::Get();
        in.OutReceiverGeometricNormal = b.Stage1GeomNormalTex;
        in.OutReceiverLayerMask = b.Stage1LayerMaskTex;
        if (!m_Owner->m_ActiveGraphEvaluators.empty() && m_Owner->m_Pass.IsStage1ExtractWPOAvailable()) {
            auto& resources = RHIDevice::Get().GetResources();
            for (const auto& ev : m_Owner->m_ActiveGraphEvaluators) {
                if (!ev.Stage1ExtractWPOBytecode.IsValid()) continue;
                nri::Pipeline* pso = m_Owner->m_Pass.GetOrCreateStage1ExtractWPOPipeline(
                    ev.LayoutHash, ev.Stage1ExtractWPOBytecode);
                if (!pso) continue;
                RHIResourceLease lease = resources.AcquireNative(pso);
                if (!lease.IsLive()) continue;
                in.WPOExtractDispatches.push_back({ ev.LayoutHash32, pso, std::move(lease) });
            }
        }
        if (!m_Owner->m_Pass.DeclareStage1ExtractReads(*context.Graph, GetName(), in)) {
            return RenderPassResult::Failed("VisBufferStage1Extract: DeclareStage1ExtractReads failed");
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::Stage1ExtractStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_Binding->RunStage1Extract ||
            !m_Owner->m_ActiveViewRes || !context.Commands) {
            return RenderPassResult::Failed("VisBufferStage1Extract: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisBufferStage1Extract: BeginPass failed");
        }
        const auto& b = *m_Owner->m_Binding;
        const auto& fs = *b.FrameState;
        const auto& viewRes = *m_Owner->m_ActiveViewRes;
        VisStage1ExtractDispatchInputs in{};
        in.ViewProjection = b.ViewProjectionZO;
        in.Width = b.Width;
        in.Height = b.Height;
        in.DrawRecordCount = m_Owner->m_HasEligibleDraws ? m_Owner->m_DAGSelector.GetMaxOutputClusters() : 0u;
        in.TimeSeconds = b.TimeParams.x;
        in.VisBuffer = &viewRes.VisBuffer;
        in.GeometryArena = fs.GeometryArena ? fs.GeometryArena->GetBuffer() : nullptr;
        in.DeformedArena = fs.DeformedSkinSlice.DeformedArenaBuffer;
        in.VGPagePool = b.VGBindings.Active ? b.VGBindings.PagePool : nullptr;
        in.Instances = fs.InstanceSlice.Buffer;
        in.DrawRecords = m_Owner->m_HasEligibleDraws ? m_Owner->m_DAGSelector.GetVisDrawRecordsBuffer() : nullptr;
        in.WindCBV = nullptr;
        in.Bindless = &RHIBindlessRegistry::Get();
        in.OutReceiverGeometricNormal = b.Stage1GeomNormalTex;
        in.OutReceiverLayerMask = b.Stage1LayerMaskTex;
        if (!m_Owner->m_ActiveGraphEvaluators.empty() && m_Owner->m_Pass.IsStage1ExtractWPOAvailable()) {
            auto& resources = RHIDevice::Get().GetResources();
            for (const auto& ev : m_Owner->m_ActiveGraphEvaluators) {
                if (!ev.Stage1ExtractWPOBytecode.IsValid()) continue;
                nri::Pipeline* pso = m_Owner->m_Pass.GetOrCreateStage1ExtractWPOPipeline(
                    ev.LayoutHash, ev.Stage1ExtractWPOBytecode);
                if (!pso) continue;
                RHIResourceLease lease = resources.AcquireNative(pso);
                if (!lease.IsLive()) continue;
                in.WPOExtractDispatches.push_back({ ev.LayoutHash32, pso, std::move(lease) });
            }
        }
        if (!m_Owner->m_Pass.RecordStage1Extract(*context.Commands, in)) {
            return RenderPassResult::Failed("VisBufferStage1Extract: RecordStage1Extract failed");
        }
        if (m_Owner->m_Binding->FrameState) {
            m_Owner->m_Binding->FrameState->DispatchCount += 1u + static_cast<uint32_t>(in.WPOExtractDispatches.size());
        }
        return {};
    }

    void VisibilityBufferScenePass::Stage1ExtractStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

} // namespace Kite::Passes
