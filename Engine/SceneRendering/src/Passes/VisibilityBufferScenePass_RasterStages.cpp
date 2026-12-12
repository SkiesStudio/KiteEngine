#include "VisibilityBufferScenePassInternal.hpp"

namespace Kite::Passes {
    using namespace Kite::RHI;
    using namespace Kite::Passes::Detail;


    // -------------------------------------------------------------------------
    // Phase1CullStagePass ("VisBufferPhase1Cull")
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::Phase1CullStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled) {
            return { RenderPassStatus::Disabled, "VisBufferPhase1Cull: disabled" };
        }
        if ((m_Owner->m_DeclaredCullMask == 0u && m_Owner->m_DeclaredWPOMask == 0u && m_Owner->m_DeclaredDeformedCullMask == 0u) ||
            m_Owner->m_Binding->HistoryHiZResources.empty() ||
            m_Owner->m_Binding->FailOpenHiZResource == UINT32_MAX) {
            return { RenderPassStatus::Disabled, "VisBufferPhase1Cull: no cluster candidates" };
        }
        return {};
    }

    void VisibilityBufferScenePass::Phase1CullStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            !m_Owner->m_ActiveViewRes ||
            (m_Owner->m_DeclaredCullMask == 0u && m_Owner->m_DeclaredWPOMask == 0u && m_Owner->m_DeclaredDeformedCullMask == 0u)) {
            return;
        }
        const auto& b = *m_Owner->m_Binding;
        const auto& viewRes = *m_Owner->m_ActiveViewRes;
        const bool histValid = viewRes.OcclusionHiZ.IsHistoryValid(
            viewRes.OcclusionHiZ.GetWidth(), viewRes.OcclusionHiZ.GetHeight(), b.ViewKey, viewRes.HiZTargetGeneration);
        for (uint32_t c = 0u; c < 6u; ++c) {
            if ((m_Owner->m_DeclaredCullMask & (1u << c)) == 0u) continue;
            const std::string passName = "VisBufferPhase1Cull_" + std::to_string(c);
            m_Owner->m_Cullers[c].DeclarePhase1CullTextures(
                graph, passName, b.HistoryHiZResources, b.FailOpenHiZResource, histValid);
        }
        for (uint32_t w = 0u; w < kMaxActiveWPOPassSlots; ++w) {
            if ((m_Owner->m_DeclaredWPOMask & (1u << w)) == 0u) continue;
            const std::string passName = "VisBufferPhase1Cull_WPO_" + std::to_string(w);
            m_Owner->m_WPOCullers[w].DeclarePhase1CullTextures(
                graph, passName, b.HistoryHiZResources, b.FailOpenHiZResource, histValid);
        }
        for (uint32_t d = 0u; d < 6u; ++d) {
            if ((m_Owner->m_DeclaredDeformedCullMask & (1u << d)) == 0u) continue;
            const std::string passName = "VisBufferPhase1Cull_Deform_" + std::to_string(d);
            m_Owner->m_DeformedCullers[d].DeclarePhase1CullTextures(
                graph, passName, b.HistoryHiZResources, b.FailOpenHiZResource, histValid);
        }
    }

    RenderPassResult VisibilityBufferScenePass::Phase1CullStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled) {
            return RenderPassResult::Failed("VisBufferPhase1Cull: missing binding");
        }
        m_Recorder.Reset(&context);
        for (uint32_t c = 0u; c < 6u; ++c) {
            if ((m_Owner->m_DeclaredCullMask & (1u << c)) == 0u) continue;
            if ((m_Owner->m_ActiveCullMask & (1u << c)) == 0u || !m_Owner->m_Cullers[c].IsPrepared()) continue;
            const std::string passName = "VisBufferPhase1Cull_" + std::to_string(c);
            if (!m_Owner->m_Cullers[c].DeclarePhase1CullReads(*context.Graph, passName)) {
                return RenderPassResult::Failed("VisBufferPhase1Cull: DeclarePhase1CullReads failed");
            }
        }
        for (uint32_t w = 0u; w < kMaxActiveWPOPassSlots; ++w) {
            if ((m_Owner->m_DeclaredWPOMask & (1u << w)) == 0u) continue;
            if ((m_Owner->m_ActiveWPOMask & (1u << w)) == 0u || !m_Owner->m_WPOCullers[w].IsPrepared()) continue;
            const std::string passName = "VisBufferPhase1Cull_WPO_" + std::to_string(w);
            if (!m_Owner->m_WPOCullers[w].DeclarePhase1CullReads(*context.Graph, passName)) {
                return RenderPassResult::Failed("VisBufferPhase1Cull: WPO DeclarePhase1CullReads failed");
            }
        }
        for (uint32_t d = 0u; d < 6u; ++d) {
            if ((m_Owner->m_DeclaredDeformedCullMask & (1u << d)) == 0u) continue;
            if ((m_Owner->m_ActiveDeformedCullMask & (1u << d)) == 0u || !m_Owner->m_DeformedCullers[d].IsPrepared()) continue;
            const std::string passName = "VisBufferPhase1Cull_Deform_" + std::to_string(d);
            if (!m_Owner->m_DeformedCullers[d].DeclarePhase1CullReads(*context.Graph, passName)) {
                return RenderPassResult::Failed("VisBufferPhase1Cull: Deform DeclarePhase1CullReads failed");
            }
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::Phase1CullStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !context.Commands || !context.Graph) {
            return RenderPassResult::Failed("VisBufferPhase1Cull: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        for (uint32_t c = 0u; c < 6u; ++c) {
            if ((m_Owner->m_DeclaredCullMask & (1u << c)) == 0u) continue;
            const std::string passName = "VisBufferPhase1Cull_" + std::to_string(c);
            if (!m_Recorder.BeginPass(passName)) {
                return RenderPassResult::Failed("VisBufferPhase1Cull: BeginPass failed: " + context.Graph->GetError());
            }
            if ((m_Owner->m_ActiveCullMask & (1u << c)) == 0u || !m_Owner->m_Cullers[c].IsPrepared()) continue;
            if (!m_Owner->m_Cullers[c].RecordPhase1Cull(*context.Commands)) {
                return RenderPassResult::Failed("VisBufferPhase1Cull: RecordPhase1Cull failed");
            }
            if (m_Owner->m_Binding->FrameState) {
                m_Owner->m_Binding->FrameState->DispatchCount += 4u;
            }
        }
        for (uint32_t w = 0u; w < kMaxActiveWPOPassSlots; ++w) {
            if ((m_Owner->m_DeclaredWPOMask & (1u << w)) == 0u) continue;
            const std::string passName = "VisBufferPhase1Cull_WPO_" + std::to_string(w);
            if (!m_Recorder.BeginPass(passName)) {
                return RenderPassResult::Failed("VisBufferPhase1Cull: BeginPass failed: " + context.Graph->GetError());
            }
            if ((m_Owner->m_ActiveWPOMask & (1u << w)) == 0u || !m_Owner->m_WPOCullers[w].IsPrepared()) continue;
            if (!m_Owner->m_WPOCullers[w].RecordPhase1Cull(*context.Commands)) {
                return RenderPassResult::Failed("VisBufferPhase1Cull: WPO RecordPhase1Cull failed");
            }
            if (m_Owner->m_Binding->FrameState) {
                m_Owner->m_Binding->FrameState->DispatchCount += 4u;
            }
        }
        for (uint32_t d = 0u; d < 6u; ++d) {
            if ((m_Owner->m_DeclaredDeformedCullMask & (1u << d)) == 0u) continue;
            const std::string passName = "VisBufferPhase1Cull_Deform_" + std::to_string(d);
            if (!m_Recorder.BeginPass(passName)) {
                return RenderPassResult::Failed("VisBufferPhase1Cull: BeginPass failed: " + context.Graph->GetError());
            }
            if ((m_Owner->m_ActiveDeformedCullMask & (1u << d)) == 0u || !m_Owner->m_DeformedCullers[d].IsPrepared()) continue;
            if (!m_Owner->m_DeformedCullers[d].RecordPhase1Cull(*context.Commands)) {
                return RenderPassResult::Failed("VisBufferPhase1Cull: Deform RecordPhase1Cull failed");
            }
            if (m_Owner->m_Binding->FrameState) {
                m_Owner->m_Binding->FrameState->DispatchCount += 4u;
            }
        }
        return {};
    }

    void VisibilityBufferScenePass::Phase1CullStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // RasterStagePass ("VisBufferRaster" - Phase 1)
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::RasterStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled) {
            return { RenderPassStatus::Disabled, "VisBufferRaster: disabled" };
        }
        if (!m_Owner->IsValid() || !m_Owner->m_ActiveViewRes || !m_Owner->m_Binding->FrameState) {
            return RenderPassResult::Failed("VisBufferRaster: invalid pass or view resources");
        }
        return {};
    }

    void VisibilityBufferScenePass::RasterStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes) return;
        const auto& b = *m_Owner->m_Binding;
        const auto loadDepth = b.PreserveDepth ? RenderGraph::Load::Load : RenderGraph::Load::Clear;
        graph.AddPass(GetName(), {
            { b.VisBufferTarget, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear },
            { b.SceneDepth, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, loadDepth }
        });
    }

    RenderPassResult VisibilityBufferScenePass::RasterStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("VisBufferRaster: frame not prepared");
        }
        m_Recorder.Reset(&context);
        const auto& b = *m_Owner->m_Binding;
        const auto& fs = *b.FrameState;
        if (!m_Owner->m_HasEligibleDraws ||
            (m_Owner->m_ActiveCullMask == 0u && m_Owner->m_ActiveWPOMask == 0u && m_Owner->m_ActiveDeformedCullMask == 0u)) {
            return {};
        }

        for (uint32_t c = 0u; c < 6u; ++c) {
            if ((m_Owner->m_ActiveCullMask & (1u << c)) == 0u || !m_Owner->m_Cullers[c].IsPrepared()) continue;
            if (m_Owner->m_UseMeshShaderForFrame) {
                if (!m_Owner->m_Pass.DeclareMeshRasterReads(
                        *context.Graph, GetName(), *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer,
                        m_Owner->m_DAGSelector.GetSelectedClustersBuffer(),
                        m_Owner->m_Cullers[c].GetActivePhase1MeshTaskArgBuffer(),
                        m_Owner->m_Cullers[c].GetActivePhase1LookupBuffer(),
                        nullptr,
                        b.VGBindings.Active ? b.VGBindings.PagePool : nullptr)) {
                    return RenderPassResult::Failed("VisBufferRaster: Phase 1 mesh read declaration failed");
                }
            } else {
                if (!m_Owner->m_Pass.DeclareIndirectRasterReads(
                        *context.Graph, GetName(), *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer,
                        *m_Owner->m_DAGSelector.GetVisDrawRecordsBuffer(),
                        m_Owner->m_Cullers[c].GetPhase1Batch(), m_Owner->m_Cullers[c].GetActiveSlot())) {
                    return RenderPassResult::Failed("VisBufferRaster: Phase 1 indirect read declaration failed");
                }
            }
        }
        for (uint32_t w = 0u; w < kMaxActiveWPOPassSlots; ++w) {
            if ((m_Owner->m_ActiveWPOMask & (1u << w)) == 0u || !m_Owner->m_WPOCullers[w].IsPrepared()) continue;
            if (m_Owner->m_UseMeshShaderForFrame) {
                if (!m_Owner->m_Pass.DeclareMeshRasterReads(
                        *context.Graph, GetName(), *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer,
                        m_Owner->m_DAGSelector.GetSelectedClustersBuffer(),
                        m_Owner->m_WPOCullers[w].GetActivePhase1MeshTaskArgBuffer(),
                        m_Owner->m_WPOCullers[w].GetActivePhase1LookupBuffer(),
                        nullptr,
                        b.VGBindings.Active ? b.VGBindings.PagePool : nullptr)) {
                    return RenderPassResult::Failed("VisBufferRaster: Phase 1 WPO mesh read declaration failed");
                }
            } else {
                if (!m_Owner->m_Pass.DeclareIndirectRasterReads(
                        *context.Graph, GetName(), *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer,
                        *m_Owner->m_DAGSelector.GetVisDrawRecordsBuffer(),
                        m_Owner->m_WPOCullers[w].GetPhase1Batch(), m_Owner->m_WPOCullers[w].GetActiveSlot())) {
                    return RenderPassResult::Failed("VisBufferRaster: Phase 1 WPO indirect read declaration failed");
                }
            }
        }
        for (uint32_t d = 0u; d < 6u; ++d) {
            if ((m_Owner->m_ActiveDeformedCullMask & (1u << d)) == 0u || !m_Owner->m_DeformedCullers[d].IsPrepared()) continue;
            if (m_Owner->m_UseMeshShaderForFrame) {
                if (!m_Owner->m_Pass.DeclareMeshRasterReads(
                        *context.Graph, GetName(), *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer,
                        m_Owner->m_DAGSelector.GetSelectedClustersBuffer(),
                        m_Owner->m_DeformedCullers[d].GetActivePhase1MeshTaskArgBuffer(),
                        m_Owner->m_DeformedCullers[d].GetActivePhase1LookupBuffer(),
                        fs.DeformedSkinSlice.DeformedArenaBuffer,
                        b.VGBindings.Active ? b.VGBindings.PagePool : nullptr)) {
                    return RenderPassResult::Failed("VisBufferRaster: Phase 1 Deformed mesh read declaration failed");
                }
            } else {
                if (!fs.DeformedSkinSlice.DeformedArenaBuffer || !fs.DeformedSkinSlice.DeformedArenaBuffer->IsValid() ||
                    !m_Owner->m_Pass.DeclareIndirectRasterReads(
                        *context.Graph, GetName(), *fs.DeformedSkinSlice.DeformedArenaBuffer, *fs.InstanceSlice.Buffer,
                        *m_Owner->m_DAGSelector.GetVisDrawRecordsBuffer(),
                        m_Owner->m_DeformedCullers[d].GetPhase1Batch(), m_Owner->m_DeformedCullers[d].GetActiveSlot())) {
                    return RenderPassResult::Failed("VisBufferRaster: Phase 1 Deformed indirect read declaration failed");
                }
            }
        }
        if (((m_Owner->m_ActiveCullMask & 0x38u) != 0u || m_Owner->m_ActiveWPOMask != 0u ||
             (m_Owner->m_ActiveDeformedCullMask & 0x38u) != 0u) &&
            !m_Owner->m_Pass.DeclareCutoutRasterBindlessReads(*context.Graph, GetName())) {
            return RenderPassResult::Failed("VisBufferRaster: Phase 1 cutout/WPO bindless read declaration failed");
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::RasterStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_ActiveViewRes || !context.Commands) {
            return RenderPassResult::Failed("VisBufferRaster: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisBufferRaster: BeginPass failed");
        }
        const auto& b = *m_Owner->m_Binding;
        const auto& fs = *b.FrameState;
        auto& viewRes = *m_Owner->m_ActiveViewRes;
        auto& cmd = *context.Commands;

        nri::AttachmentDesc vc{};
        vc.descriptor = viewRes.VisBuffer.GetRTV();
        vc.loadOp = nri::LoadOp::CLEAR;
        vc.storeOp = nri::StoreOp::STORE;
        vc.clearValue.color.ui = { 0u, 0u, 0u, 0u };

        nri::AttachmentDesc vd{};
        vd.descriptor = b.SceneDepthDSV;
        vd.loadOp = b.PreserveDepth ? nri::LoadOp::LOAD : nri::LoadOp::CLEAR;
        vd.storeOp = nri::StoreOp::STORE;
        vd.clearValue.depthStencil.depth = 0.0f;

        nri::RenderingDesc rd{};
        rd.colors = &vc;
        rd.colorNum = 1u;
        rd.depth = vd;
        m_Recorder.BeginRendering(rd);

        if (m_Owner->m_HasEligibleDraws &&
            (m_Owner->m_ActiveCullMask != 0u || m_Owner->m_ActiveWPOMask != 0u || m_Owner->m_ActiveDeformedCullMask != 0u)) {
            if (!m_Owner->m_UseMeshShaderForFrame &&
                (m_Owner->m_ActiveCullMask != 0u || m_Owner->m_ActiveWPOMask != 0u) &&
                !fs.GeometryArena->BindVertexAndIndexBuffers(cmd)) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("VisBufferRaster: GeometryArena bind failed");
            }
            for (uint32_t c = 0u; c < 6u; ++c) {
                if ((m_Owner->m_ActiveCullMask & (1u << c)) == 0u || !m_Owner->m_Cullers[c].IsPrepared()) continue;
                const CullMode cullMode = CullModeForBucketIndex(c);
                const bool isCutout = IsCutoutBucket(c);
                if (m_Owner->m_UseMeshShaderForFrame) {
                    const auto* argBuf = m_Owner->m_Cullers[c].GetActivePhase1MeshTaskArgBuffer();
                    const bool recorded = isCutout
                        ? (argBuf && m_Owner->m_Pass.RecordCutoutMeshShaderIndirect(
                               cmd, b.DepthFormat, *argBuf, 0ull, b.Width, b.Height, RHIBindlessRegistry::Get(), cullMode, fs.ReverseWinding, c - 3u))
                        : (argBuf && m_Owner->m_Pass.RecordMeshShaderIndirect(
                               cmd, b.DepthFormat, *argBuf, 0ull, b.Width, b.Height, cullMode, fs.ReverseWinding, true, c));
                    if (!recorded) {
                        m_Recorder.EndRendering();
                        return RenderPassResult::Failed("VisBufferRaster: RecordMeshShaderIndirect (Phase 1) failed");
                    }
                } else {
                    const bool recorded = isCutout
                        ? m_Owner->m_Pass.RecordCutoutIndirectRaster(
                              cmd, b.DepthFormat, m_Owner->m_Cullers[c].GetPhase1Batch(),
                              m_Owner->m_Cullers[c].GetActiveSlot(), b.Width, b.Height, RHIBindlessRegistry::Get(), cullMode, fs.ReverseWinding)
                        : m_Owner->m_Pass.RecordIndirectRaster(
                              cmd, b.DepthFormat, m_Owner->m_Cullers[c].GetPhase1Batch(),
                              m_Owner->m_Cullers[c].GetActiveSlot(), b.Width, b.Height, cullMode, fs.ReverseWinding);
                    if (!recorded) {
                        m_Recorder.EndRendering();
                        return RenderPassResult::Failed("VisBufferRaster: RecordIndirectRaster (Phase 1) failed");
                    }
                }
                if (fs.DrawCallCount) *fs.DrawCallCount += 1u;
            }
            for (uint32_t w = 0u; w < kMaxActiveWPOPassSlots; ++w) {
                if ((m_Owner->m_ActiveWPOMask & (1u << w)) == 0u || !m_Owner->m_WPOCullers[w].IsPrepared()) continue;
                const auto& slot = m_Owner->m_ActiveWPOSlots[w];
                if (m_Owner->m_UseMeshShaderForFrame) {
                    const auto* argBuf = m_Owner->m_WPOCullers[w].GetActivePhase1MeshTaskArgBuffer();
                    const bool recorded = argBuf && m_Owner->m_Pass.RecordWPOMeshShaderIndirect(
                        slot.LayoutHash32, slot.WPOMS, cmd, b.DepthFormat, *argBuf, 0ull,
                        b.Width, b.Height, RHIBindlessRegistry::Get(), slot.Cull, fs.ReverseWinding, w,
                        slot.CutoutMeshPS);
                    if (!recorded) {
                        m_Recorder.EndRendering();
                        return RenderPassResult::Failed("VisBufferRaster: RecordWPOMeshShaderIndirect (Phase 1) failed");
                    }
                } else {
                    const bool recorded = m_Owner->m_Pass.RecordWPOIndirectRaster(
                        slot.LayoutHash32, slot.WPOVS, cmd, b.DepthFormat, m_Owner->m_WPOCullers[w].GetPhase1Batch(),
                        m_Owner->m_WPOCullers[w].GetActiveSlot(), b.Width, b.Height, RHIBindlessRegistry::Get(),
                        slot.Cull, fs.ReverseWinding, 0u, slot.CutoutPS);
                    if (!recorded) {
                        m_Recorder.EndRendering();
                        return RenderPassResult::Failed("VisBufferRaster: RecordWPOIndirectRaster (Phase 1) failed");
                    }
                }
                if (fs.DrawCallCount) *fs.DrawCallCount += 1u;
            }
            if (m_Owner->m_ActiveDeformedCullMask != 0u) {
                if (!m_Owner->m_UseMeshShaderForFrame) {
                    if (!fs.DeformedSkinSlice.DeformedArenaBuffer || !fs.DeformedSkinSlice.DeformedArenaBuffer->IsValid()) {
                        m_Recorder.EndRendering();
                        return RenderPassResult::Failed("VisBufferRaster: DeformedArena bind failed");
                    }
                    cmd.SetVertexBuffer(0u, fs.DeformedSkinSlice.DeformedArenaBuffer->GetNative(), 0ull,
                                        static_cast<uint32_t>(sizeof(RHI::RHIVertex3D)));
                    cmd.SetIndexBuffer(fs.DeformedSkinSlice.DeformedArenaBuffer->GetNative(), 0ull, nri::IndexType::UINT32);
                    cmd.KeepAlive(fs.DeformedSkinSlice.DeformedArenaLease);
                }
                for (uint32_t d = 0u; d < 6u; ++d) {
                    if ((m_Owner->m_ActiveDeformedCullMask & (1u << d)) == 0u || !m_Owner->m_DeformedCullers[d].IsPrepared()) continue;
                    const CullMode cullMode = CullModeForBucketIndex(d);
                    const bool isCutout = IsCutoutBucket(d);
                    if (m_Owner->m_UseMeshShaderForFrame) {
                        const auto* argBuf = m_Owner->m_DeformedCullers[d].GetActivePhase1MeshTaskArgBuffer();
                        const bool recorded = isCutout
                            ? (argBuf && m_Owner->m_Pass.RecordCutoutMeshShaderIndirect(
                                   cmd, b.DepthFormat, *argBuf, 0ull, b.Width, b.Height, RHIBindlessRegistry::Get(), cullMode, fs.ReverseWinding, 6u + (d - 3u)))
                            : (argBuf && m_Owner->m_Pass.RecordMeshShaderIndirect(
                                   cmd, b.DepthFormat, *argBuf, 0ull, b.Width, b.Height, cullMode, fs.ReverseWinding, true, 6u + d));
                        if (!recorded) {
                            m_Recorder.EndRendering();
                            return RenderPassResult::Failed("VisBufferRaster: RecordMeshShaderIndirect (Phase 1 Deformed) failed");
                        }
                    } else {
                        const bool recorded = isCutout
                            ? m_Owner->m_Pass.RecordCutoutIndirectRaster(
                                  cmd, b.DepthFormat, m_Owner->m_DeformedCullers[d].GetPhase1Batch(),
                                  m_Owner->m_DeformedCullers[d].GetActiveSlot(), b.Width, b.Height, RHIBindlessRegistry::Get(), cullMode, fs.ReverseWinding)
                            : m_Owner->m_Pass.RecordIndirectRaster(
                                  cmd, b.DepthFormat, m_Owner->m_DeformedCullers[d].GetPhase1Batch(),
                                  m_Owner->m_DeformedCullers[d].GetActiveSlot(), b.Width, b.Height, cullMode, fs.ReverseWinding);
                        if (!recorded) {
                            m_Recorder.EndRendering();
                            return RenderPassResult::Failed("VisBufferRaster: RecordIndirectRaster (Phase 1 Deformed) failed");
                        }
                    }
                    if (fs.DrawCallCount) *fs.DrawCallCount += 1u;
                }
            }
            if (fs.RenderedEntityCount) *fs.RenderedEntityCount += m_Owner->m_PreparedEligibleCount;
        }
        m_Recorder.EndRendering();
        return {};
    }

    void VisibilityBufferScenePass::RasterStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // HiZMaxStagePass ("VisBufferHiZMax")
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::HiZMaxStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled) {
            return { RenderPassStatus::Disabled, "VisBufferHiZMax: disabled" };
        }
        if ((m_Owner->m_DeclaredCullMask == 0u && m_Owner->m_DeclaredWPOMask == 0u && m_Owner->m_DeclaredDeformedCullMask == 0u) ||
            m_Owner->m_Binding->CurrentHiZResources.empty()) {
            return { RenderPassStatus::Disabled, "VisBufferHiZMax: no cluster candidates" };
        }
        return {};
    }

    void VisibilityBufferScenePass::HiZMaxStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            (m_Owner->m_DeclaredCullMask == 0u && m_Owner->m_DeclaredWPOMask == 0u && m_Owner->m_DeclaredDeformedCullMask == 0u) ||
            m_Owner->m_Binding->CurrentHiZResources.empty()) {
            return;
        }
        const auto& b = *m_Owner->m_Binding;
        m_Owner->m_Cullers[m_Owner->m_HiZBuilderIdx].DeclareCurrentMaxHiZPasses(
            graph, b.SceneDepth, b.CurrentHiZResources, "VisHiZMax");
    }

    RenderPassResult VisibilityBufferScenePass::HiZMaxStagePass::Prepare(const RenderPassContext& context) {
        m_Recorder.Reset(&context);
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::HiZMaxStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_ActiveViewRes ||
            !m_Owner->m_Binding->DepthTextureWrapper || !context.Commands || !context.Graph) {
            return RenderPassResult::Failed("VisBufferHiZMax: missing record inputs");
        }
        auto& b = *m_Owner->m_Binding;
        auto& viewRes = *m_Owner->m_ActiveViewRes;
        m_Recorder.SetContext(&context);
        uint32_t localDispatch = 0u;
        uint32_t& dispRef = b.FrameState ? b.FrameState->DispatchCount : localDispatch;
        if (!m_Owner->m_Cullers[m_Owner->m_HiZBuilderIdx].RecordCurrentMaxHiZ(
                *context.Commands, *context.Graph, b.DepthTextureWrapper,
                viewRes.OcclusionHiZ, dispRef, "VisHiZMax", &m_Recorder)) {
            return RenderPassResult::Failed("VisBufferHiZMax: RecordCurrentMaxHiZ failed " + context.Graph->GetError());
        }
        m_Owner->m_LastUsedTwoPhaseHiZ = m_Owner->m_HasEligibleDraws;
        return {};
    }

    void VisibilityBufferScenePass::HiZMaxStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // Phase2RetestStagePass ("VisBufferPhase2Retest")
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::Phase2RetestStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled) {
            return { RenderPassStatus::Disabled, "VisBufferPhase2Retest: disabled" };
        }
        if ((m_Owner->m_DeclaredCullMask == 0u && m_Owner->m_DeclaredWPOMask == 0u && m_Owner->m_DeclaredDeformedCullMask == 0u) ||
            m_Owner->m_Binding->CurrentHiZResources.empty() ||
            m_Owner->m_Binding->FailOpenHiZResource == UINT32_MAX) {
            return { RenderPassStatus::Disabled, "VisBufferPhase2Retest: no cluster candidates" };
        }
        return {};
    }

    void VisibilityBufferScenePass::Phase2RetestStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            (m_Owner->m_DeclaredCullMask == 0u && m_Owner->m_DeclaredWPOMask == 0u && m_Owner->m_DeclaredDeformedCullMask == 0u)) {
            return;
        }
        const auto& b = *m_Owner->m_Binding;
        m_Owner->m_DAGSelector.DeclareSelectTextures(graph, "VisBufferInstanceRetest",
            b.CurrentHiZResources, b.FailOpenHiZResource, true);
        for (uint32_t c = 0u; c < 6u; ++c) {
            if ((m_Owner->m_DeclaredCullMask & (1u << c)) == 0u) continue;
            const std::string passName = "VisBufferPhase2Retest_" + std::to_string(c);
            m_Owner->m_Cullers[c].DeclarePhase2RetestTextures(
                graph, passName, b.CurrentHiZResources, b.FailOpenHiZResource);
        }
        for (uint32_t w = 0u; w < kMaxActiveWPOPassSlots; ++w) {
            if ((m_Owner->m_DeclaredWPOMask & (1u << w)) == 0u) continue;
            const std::string passName = "VisBufferPhase2Retest_WPO_" + std::to_string(w);
            m_Owner->m_WPOCullers[w].DeclarePhase2RetestTextures(
                graph, passName, b.CurrentHiZResources, b.FailOpenHiZResource);
        }
        for (uint32_t d = 0u; d < 6u; ++d) {
            if ((m_Owner->m_DeclaredDeformedCullMask & (1u << d)) == 0u) continue;
            const std::string passName = "VisBufferPhase2Retest_Deform_" + std::to_string(d);
            m_Owner->m_DeformedCullers[d].DeclarePhase2RetestTextures(
                graph, passName, b.CurrentHiZResources, b.FailOpenHiZResource);
        }
    }

    RenderPassResult VisibilityBufferScenePass::Phase2RetestStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled) {
            return RenderPassResult::Failed("VisBufferPhase2Retest: missing binding");
        }
        m_Recorder.Reset(&context);
        const auto& b = *m_Owner->m_Binding;
        if (m_Owner->m_HasEligibleDraws && m_Owner->m_DAGSelector.UsesInstanceRetest()) {
            const auto& fs = *b.FrameState;
            if (!m_Owner->m_DAGSelector.DeclarePhase2SelectReads(*context.Graph, "VisBufferInstanceRetest",
                    *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer, fs.DeformedSkinSlice.DeformedArenaBuffer,
                    b.VGBindings.Active ? &b.VGBindings : nullptr, fs.InstanceSlice.FoliageMetaBuffer))
                return RenderPassResult::Failed("VisBufferInstanceRetest resource declaration failed");
        }
        for (uint32_t c = 0u; c < 6u; ++c) {
            if ((m_Owner->m_DeclaredCullMask & (1u << c)) == 0u) continue;
            if ((m_Owner->m_ActiveCullMask & (1u << c)) == 0u || !m_Owner->m_Cullers[c].IsPrepared()) continue;
            const std::string passName = "VisBufferPhase2Retest_" + std::to_string(c);
            if (!m_Owner->m_Cullers[c].DeclarePhase2RetestReads(*context.Graph, passName)) {
                return RenderPassResult::Failed("VisBufferPhase2Retest: DeclarePhase2RetestReads failed");
            }
        }
        for (uint32_t w = 0u; w < kMaxActiveWPOPassSlots; ++w) {
            if ((m_Owner->m_DeclaredWPOMask & (1u << w)) == 0u) continue;
            if ((m_Owner->m_ActiveWPOMask & (1u << w)) == 0u || !m_Owner->m_WPOCullers[w].IsPrepared()) continue;
            const std::string passName = "VisBufferPhase2Retest_WPO_" + std::to_string(w);
            if (!m_Owner->m_WPOCullers[w].DeclarePhase2RetestReads(*context.Graph, passName)) {
                return RenderPassResult::Failed("VisBufferPhase2Retest: WPO DeclarePhase2RetestReads failed");
            }
        }
        for (uint32_t d = 0u; d < 6u; ++d) {
            if ((m_Owner->m_DeclaredDeformedCullMask & (1u << d)) == 0u) continue;
            if ((m_Owner->m_ActiveDeformedCullMask & (1u << d)) == 0u || !m_Owner->m_DeformedCullers[d].IsPrepared()) continue;
            const std::string passName = "VisBufferPhase2Retest_Deform_" + std::to_string(d);
            if (!m_Owner->m_DeformedCullers[d].DeclarePhase2RetestReads(*context.Graph, passName)) {
                return RenderPassResult::Failed("VisBufferPhase2Retest: Deform DeclarePhase2RetestReads failed");
            }
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::Phase2RetestStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !context.Commands || !context.Graph) {
            return RenderPassResult::Failed("VisBufferPhase2Retest: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass("VisBufferInstanceRetest"))
            return RenderPassResult::Failed("VisBufferInstanceRetest begin failed");
        if (m_Owner->m_HasEligibleDraws && m_Owner->m_DAGSelector.UsesInstanceRetest() &&
            !m_Owner->m_DAGSelector.RecordSelectPhase2(*context.Commands))
            return RenderPassResult::Failed(m_Owner->m_DAGSelector.GetDiagnostic());
        for (uint32_t c = 0u; c < 6u; ++c) {
            if ((m_Owner->m_DeclaredCullMask & (1u << c)) == 0u) continue;
            const std::string passName = "VisBufferPhase2Retest_" + std::to_string(c);
            if (!m_Recorder.BeginPass(passName)) {
                return RenderPassResult::Failed("VisBufferPhase2Retest: BeginPass failed: " + context.Graph->GetError());
            }
            if ((m_Owner->m_ActiveCullMask & (1u << c)) == 0u || !m_Owner->m_Cullers[c].IsPrepared()) continue;
            if (!m_Owner->m_Cullers[c].RecordPhase2Retest(*context.Commands)) {
                return RenderPassResult::Failed("VisBufferPhase2Retest: RecordPhase2Retest failed");
            }
            if (m_Owner->m_Binding->FrameState) {
                m_Owner->m_Binding->FrameState->DispatchCount += 4u;
            }
        }
        for (uint32_t w = 0u; w < kMaxActiveWPOPassSlots; ++w) {
            if ((m_Owner->m_DeclaredWPOMask & (1u << w)) == 0u) continue;
            const std::string passName = "VisBufferPhase2Retest_WPO_" + std::to_string(w);
            if (!m_Recorder.BeginPass(passName)) {
                return RenderPassResult::Failed("VisBufferPhase2Retest: BeginPass failed: " + context.Graph->GetError());
            }
            if ((m_Owner->m_ActiveWPOMask & (1u << w)) == 0u || !m_Owner->m_WPOCullers[w].IsPrepared()) continue;
            if (!m_Owner->m_WPOCullers[w].RecordPhase2Retest(*context.Commands)) {
                return RenderPassResult::Failed("VisBufferPhase2Retest: WPO RecordPhase2Retest failed");
            }
            if (m_Owner->m_Binding->FrameState) {
                m_Owner->m_Binding->FrameState->DispatchCount += 4u;
            }
        }
        for (uint32_t d = 0u; d < 6u; ++d) {
            if ((m_Owner->m_DeclaredDeformedCullMask & (1u << d)) == 0u) continue;
            const std::string passName = "VisBufferPhase2Retest_Deform_" + std::to_string(d);
            if (!m_Recorder.BeginPass(passName)) {
                return RenderPassResult::Failed("VisBufferPhase2Retest: BeginPass failed: " + context.Graph->GetError());
            }
            if ((m_Owner->m_ActiveDeformedCullMask & (1u << d)) == 0u || !m_Owner->m_DeformedCullers[d].IsPrepared()) continue;
            if (!m_Owner->m_DeformedCullers[d].RecordPhase2Retest(*context.Commands)) {
                return RenderPassResult::Failed("VisBufferPhase2Retest: Deform RecordPhase2Retest failed");
            }
            if (m_Owner->m_Binding->FrameState) {
                m_Owner->m_Binding->FrameState->DispatchCount += 4u;
            }
        }
        return {};
    }

    void VisibilityBufferScenePass::Phase2RetestStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // Phase2RasterStagePass ("VisBufferPhase2Raster")
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::Phase2RasterStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled) {
            return { RenderPassStatus::Disabled, "VisBufferPhase2Raster: disabled" };
        }
        if (m_Owner->m_DeclaredCullMask == 0u && m_Owner->m_DeclaredWPOMask == 0u && m_Owner->m_DeclaredDeformedCullMask == 0u) {
            return { RenderPassStatus::Disabled, "VisBufferPhase2Raster: no cluster candidates" };
        }
        if (!m_Owner->IsValid() || !m_Owner->m_ActiveViewRes || !m_Owner->m_Binding->FrameState) {
            return RenderPassResult::Failed("VisBufferPhase2Raster: invalid pass or view resources");
        }
        return {};
    }

    void VisibilityBufferScenePass::Phase2RasterStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            !m_Owner->m_ActiveViewRes ||
            (m_Owner->m_DeclaredCullMask == 0u && m_Owner->m_DeclaredWPOMask == 0u && m_Owner->m_DeclaredDeformedCullMask == 0u)) {
            return;
        }
        const auto& b = *m_Owner->m_Binding;
        graph.AddPass(GetName(), {
            { b.VisBufferTarget, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Load },
            { b.SceneDepth, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Load }
        });
    }

    RenderPassResult VisibilityBufferScenePass::Phase2RasterStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("VisBufferPhase2Raster: frame not prepared");
        }
        m_Recorder.Reset(&context);
        const auto& b = *m_Owner->m_Binding;
        const auto& fs = *b.FrameState;
        if (!m_Owner->m_HasEligibleDraws ||
            (m_Owner->m_ActiveCullMask == 0u && m_Owner->m_ActiveWPOMask == 0u && m_Owner->m_ActiveDeformedCullMask == 0u)) {
            return {};
        }

        for (uint32_t c = 0u; c < 6u; ++c) {
            if ((m_Owner->m_ActiveCullMask & (1u << c)) == 0u || !m_Owner->m_Cullers[c].IsPrepared()) continue;
            if (m_Owner->m_UseMeshShaderForFrame) {
                if (!m_Owner->m_Pass.DeclareMeshRasterReads(
                        *context.Graph, GetName(), *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer,
                        m_Owner->m_DAGSelector.GetSelectedClustersBuffer(),
                        m_Owner->m_Cullers[c].GetActivePhase2MeshTaskArgBuffer(),
                        m_Owner->m_Cullers[c].GetActivePhase2LookupBuffer(),
                        nullptr,
                        b.VGBindings.Active ? b.VGBindings.PagePool : nullptr)) {
                    return RenderPassResult::Failed("VisBufferPhase2Raster: Phase 2 mesh read declaration failed");
                }
            } else {
                if (!m_Owner->m_Pass.DeclareIndirectRasterReads(
                        *context.Graph, GetName(), *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer,
                        *m_Owner->m_DAGSelector.GetVisDrawRecordsBuffer(),
                        m_Owner->m_Cullers[c].GetPhase2Batch(), m_Owner->m_Cullers[c].GetActiveSlot())) {
                    return RenderPassResult::Failed("VisBufferPhase2Raster: Phase 2 indirect read declaration failed");
                }
            }
        }
        for (uint32_t w = 0u; w < kMaxActiveWPOPassSlots; ++w) {
            if ((m_Owner->m_ActiveWPOMask & (1u << w)) == 0u || !m_Owner->m_WPOCullers[w].IsPrepared()) continue;
            if (m_Owner->m_UseMeshShaderForFrame) {
                if (!m_Owner->m_Pass.DeclareMeshRasterReads(
                        *context.Graph, GetName(), *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer,
                        m_Owner->m_DAGSelector.GetSelectedClustersBuffer(),
                        m_Owner->m_WPOCullers[w].GetActivePhase2MeshTaskArgBuffer(),
                        m_Owner->m_WPOCullers[w].GetActivePhase2LookupBuffer(),
                        nullptr,
                        b.VGBindings.Active ? b.VGBindings.PagePool : nullptr)) {
                    return RenderPassResult::Failed("VisBufferPhase2Raster: Phase 2 WPO mesh read declaration failed");
                }
            } else {
                if (!m_Owner->m_Pass.DeclareIndirectRasterReads(
                        *context.Graph, GetName(), *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer,
                        *m_Owner->m_DAGSelector.GetVisDrawRecordsBuffer(),
                        m_Owner->m_WPOCullers[w].GetPhase2Batch(), m_Owner->m_WPOCullers[w].GetActiveSlot())) {
                    return RenderPassResult::Failed("VisBufferPhase2Raster: Phase 2 WPO indirect read declaration failed");
                }
            }
        }
        for (uint32_t d = 0u; d < 6u; ++d) {
            if ((m_Owner->m_ActiveDeformedCullMask & (1u << d)) == 0u || !m_Owner->m_DeformedCullers[d].IsPrepared()) continue;
            if (m_Owner->m_UseMeshShaderForFrame) {
                if (!m_Owner->m_Pass.DeclareMeshRasterReads(
                        *context.Graph, GetName(), *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer,
                        m_Owner->m_DAGSelector.GetSelectedClustersBuffer(),
                        m_Owner->m_DeformedCullers[d].GetActivePhase2MeshTaskArgBuffer(),
                        m_Owner->m_DeformedCullers[d].GetActivePhase2LookupBuffer(),
                        fs.DeformedSkinSlice.DeformedArenaBuffer,
                        b.VGBindings.Active ? b.VGBindings.PagePool : nullptr)) {
                    return RenderPassResult::Failed("VisBufferPhase2Raster: Phase 2 Deformed mesh read declaration failed");
                }
            } else {
                if (!fs.DeformedSkinSlice.DeformedArenaBuffer || !fs.DeformedSkinSlice.DeformedArenaBuffer->IsValid() ||
                    !m_Owner->m_Pass.DeclareIndirectRasterReads(
                        *context.Graph, GetName(), *fs.DeformedSkinSlice.DeformedArenaBuffer, *fs.InstanceSlice.Buffer,
                        *m_Owner->m_DAGSelector.GetVisDrawRecordsBuffer(),
                        m_Owner->m_DeformedCullers[d].GetPhase2Batch(), m_Owner->m_DeformedCullers[d].GetActiveSlot())) {
                    return RenderPassResult::Failed("VisBufferPhase2Raster: Phase 2 Deformed indirect read declaration failed");
                }
            }
        }
        if (((m_Owner->m_ActiveCullMask & 0x38u) != 0u || m_Owner->m_ActiveWPOMask != 0u ||
             (m_Owner->m_ActiveDeformedCullMask & 0x38u) != 0u) &&
            !m_Owner->m_Pass.DeclareCutoutRasterBindlessReads(*context.Graph, GetName())) {
            return RenderPassResult::Failed("VisBufferPhase2Raster: Phase 2 cutout/WPO bindless read declaration failed");
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::Phase2RasterStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_ActiveViewRes || !context.Commands) {
            return RenderPassResult::Failed("VisBufferPhase2Raster: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisBufferPhase2Raster: BeginPass failed");
        }
        const auto& b = *m_Owner->m_Binding;
        const auto& fs = *b.FrameState;
        auto& viewRes = *m_Owner->m_ActiveViewRes;
        auto& cmd = *context.Commands;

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

        if (m_Owner->m_HasEligibleDraws &&
            (m_Owner->m_ActiveCullMask != 0u || m_Owner->m_ActiveWPOMask != 0u || m_Owner->m_ActiveDeformedCullMask != 0u)) {
            if (!m_Owner->m_UseMeshShaderForFrame &&
                (m_Owner->m_ActiveCullMask != 0u || m_Owner->m_ActiveWPOMask != 0u) &&
                !fs.GeometryArena->BindVertexAndIndexBuffers(cmd)) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("VisBufferPhase2Raster: GeometryArena bind failed");
            }
            for (uint32_t c = 0u; c < 6u; ++c) {
                if ((m_Owner->m_ActiveCullMask & (1u << c)) == 0u || !m_Owner->m_Cullers[c].IsPrepared()) continue;
                const CullMode cullMode = CullModeForBucketIndex(c);
                const bool isCutout = IsCutoutBucket(c);
                if (m_Owner->m_UseMeshShaderForFrame) {
                    const auto* argBuf = m_Owner->m_Cullers[c].GetActivePhase2MeshTaskArgBuffer();
                    const bool recorded = isCutout
                        ? (argBuf && m_Owner->m_Pass.RecordCutoutMeshShaderIndirect(
                               cmd, b.DepthFormat, *argBuf, 0ull, b.Width, b.Height, RHIBindlessRegistry::Get(), cullMode, fs.ReverseWinding, c))
                        : (argBuf && m_Owner->m_Pass.RecordMeshShaderIndirect(
                               cmd, b.DepthFormat, *argBuf, 0ull, b.Width, b.Height, cullMode, fs.ReverseWinding, true, 3u + c));
                    if (!recorded) {
                        m_Recorder.EndRendering();
                        return RenderPassResult::Failed("VisBufferPhase2Raster: RecordMeshShaderIndirect (Phase 2) failed");
                    }
                } else {
                    const bool recorded = isCutout
                        ? m_Owner->m_Pass.RecordCutoutIndirectRaster(
                              cmd, b.DepthFormat, m_Owner->m_Cullers[c].GetPhase2Batch(),
                              m_Owner->m_Cullers[c].GetActiveSlot(), b.Width, b.Height, RHIBindlessRegistry::Get(), cullMode, fs.ReverseWinding)
                        : m_Owner->m_Pass.RecordIndirectRaster(
                              cmd, b.DepthFormat, m_Owner->m_Cullers[c].GetPhase2Batch(),
                              m_Owner->m_Cullers[c].GetActiveSlot(), b.Width, b.Height, cullMode, fs.ReverseWinding);
                    if (!recorded) {
                        m_Recorder.EndRendering();
                        return RenderPassResult::Failed("VisBufferPhase2Raster: RecordIndirectRaster (Phase 2) failed");
                    }
                }
                if (fs.DrawCallCount) *fs.DrawCallCount += 1u;
            }
            for (uint32_t w = 0u; w < kMaxActiveWPOPassSlots; ++w) {
                if ((m_Owner->m_ActiveWPOMask & (1u << w)) == 0u || !m_Owner->m_WPOCullers[w].IsPrepared()) continue;
                const auto& slot = m_Owner->m_ActiveWPOSlots[w];
                if (m_Owner->m_UseMeshShaderForFrame) {
                    const auto* argBuf = m_Owner->m_WPOCullers[w].GetActivePhase2MeshTaskArgBuffer();
                    const bool recorded = argBuf && m_Owner->m_Pass.RecordWPOMeshShaderIndirect(
                        slot.LayoutHash32, slot.WPOMS, cmd, b.DepthFormat, *argBuf, 0ull,
                        b.Width, b.Height, RHIBindlessRegistry::Get(), slot.Cull, fs.ReverseWinding, kMaxActiveWPOPassSlots + w,
                        slot.CutoutMeshPS);
                    if (!recorded) {
                        m_Recorder.EndRendering();
                        return RenderPassResult::Failed("VisBufferPhase2Raster: RecordWPOMeshShaderIndirect (Phase 2) failed");
                    }
                } else {
                    const bool recorded = m_Owner->m_Pass.RecordWPOIndirectRaster(
                        slot.LayoutHash32, slot.WPOVS, cmd, b.DepthFormat, m_Owner->m_WPOCullers[w].GetPhase2Batch(),
                        m_Owner->m_WPOCullers[w].GetActiveSlot(), b.Width, b.Height, RHIBindlessRegistry::Get(),
                        slot.Cull, fs.ReverseWinding, 0u, slot.CutoutPS);
                    if (!recorded) {
                        m_Recorder.EndRendering();
                        return RenderPassResult::Failed("VisBufferPhase2Raster: RecordWPOIndirectRaster (Phase 2) failed");
                    }
                }
                if (fs.DrawCallCount) *fs.DrawCallCount += 1u;
            }
            if (m_Owner->m_ActiveDeformedCullMask != 0u) {
                if (!m_Owner->m_UseMeshShaderForFrame) {
                    if (!fs.DeformedSkinSlice.DeformedArenaBuffer || !fs.DeformedSkinSlice.DeformedArenaBuffer->IsValid()) {
                        m_Recorder.EndRendering();
                        return RenderPassResult::Failed("VisBufferPhase2Raster: DeformedArena bind failed");
                    }
                    cmd.SetVertexBuffer(0u, fs.DeformedSkinSlice.DeformedArenaBuffer->GetNative(), 0ull,
                                        static_cast<uint32_t>(sizeof(RHI::RHIVertex3D)));
                    cmd.SetIndexBuffer(fs.DeformedSkinSlice.DeformedArenaBuffer->GetNative(), 0ull, nri::IndexType::UINT32);
                    cmd.KeepAlive(fs.DeformedSkinSlice.DeformedArenaLease);
                }
                for (uint32_t d = 0u; d < 6u; ++d) {
                    if ((m_Owner->m_ActiveDeformedCullMask & (1u << d)) == 0u || !m_Owner->m_DeformedCullers[d].IsPrepared()) continue;
                    const CullMode cullMode = CullModeForBucketIndex(d);
                    const bool isCutout = IsCutoutBucket(d);
                    if (m_Owner->m_UseMeshShaderForFrame) {
                        const auto* argBuf = m_Owner->m_DeformedCullers[d].GetActivePhase2MeshTaskArgBuffer();
                        const bool recorded = isCutout
                            ? (argBuf && m_Owner->m_Pass.RecordCutoutMeshShaderIndirect(
                                   cmd, b.DepthFormat, *argBuf, 0ull, b.Width, b.Height, RHIBindlessRegistry::Get(), cullMode, fs.ReverseWinding, 9u + (d - 3u)))
                            : (argBuf && m_Owner->m_Pass.RecordMeshShaderIndirect(
                                   cmd, b.DepthFormat, *argBuf, 0ull, b.Width, b.Height, cullMode, fs.ReverseWinding, true, 9u + d));
                        if (!recorded) {
                            m_Recorder.EndRendering();
                            return RenderPassResult::Failed("VisBufferPhase2Raster: RecordMeshShaderIndirect (Phase 2 Deformed) failed");
                        }
                    } else {
                        const bool recorded = isCutout
                            ? m_Owner->m_Pass.RecordCutoutIndirectRaster(
                                  cmd, b.DepthFormat, m_Owner->m_DeformedCullers[d].GetPhase2Batch(),
                                  m_Owner->m_DeformedCullers[d].GetActiveSlot(), b.Width, b.Height, RHIBindlessRegistry::Get(), cullMode, fs.ReverseWinding)
                            : m_Owner->m_Pass.RecordIndirectRaster(
                                  cmd, b.DepthFormat, m_Owner->m_DeformedCullers[d].GetPhase2Batch(),
                                  m_Owner->m_DeformedCullers[d].GetActiveSlot(), b.Width, b.Height, cullMode, fs.ReverseWinding);
                        if (!recorded) {
                            m_Recorder.EndRendering();
                            return RenderPassResult::Failed("VisBufferPhase2Raster: RecordIndirectRaster (Phase 2 Deformed) failed");
                        }
                    }
                    if (fs.DrawCallCount) *fs.DrawCallCount += 1u;
                }
            }
        }
        m_Recorder.EndRendering();
        return {};
    }

    void VisibilityBufferScenePass::Phase2RasterStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
    }

} // namespace Kite::Passes
