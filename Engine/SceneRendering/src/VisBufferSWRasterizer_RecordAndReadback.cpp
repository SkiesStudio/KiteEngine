#include "VisBufferSWRasterizerInternal.hpp"

namespace Kite {


    bool VisBufferSWRasterizer::RecordClear(RHI::RHICommandBuffer& commands) {
        if (!IsValid() || !m_Prepared || m_ActiveSlot >= m_Slots.size() || !commands.IsRecording()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        commands.KeepAlive(m_ActiveTargetLease);
        commands.KeepAlive(slot.ClearConstantsBuffer.AcquireLease());
        commands.KeepAlive(slot.StatsBuffer.AcquireLease());

        const bool insideValidatedGraph = RHI::RHIDevice::Get().GetResources().HasAccessValidator(commands.GetNative());
        if (!insideValidatedGraph) {
            if (m_PreparedUseBuffer && m_ActiveBufferNative) {
                commands.TransitionBuffer(m_ActiveBufferNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceStorage,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
            } else if (!m_PreparedUseBuffer && m_ActiveImageNative) {
                commands.TransitionTexture(m_ActiveImageNative,
                                           RHI::RHIResourceLayout::Undefined,
                                           RHI::RHIResourceLayout::ShaderResourceStorage);
            }
            commands.TransitionBuffer(slot.StatsBuffer.GetNative(),
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }

        pool->Bind(commands.GetNative());

        RHI::RHIPipelineLayout& clearLayout = m_PreparedUseBuffer ? m_ClearBufferLayout : m_ClearImageLayout;
        nri::Pipeline* clearPSO = m_PreparedUseBuffer ? m_ClearBufferPSO : m_ClearImagePSO;
        nri::DescriptorSet* clearSet = m_PreparedUseBuffer ? slot.ClearBufferSpace2Set : slot.ClearImageSpace2Set;
        if (!clearPSO || !clearSet) return false;

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, clearLayout);
        commands.SetPipeline(clearPSO);
        commands.SetRootDescriptor(0u, slot.ClearConstantsBuffer.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, clearSet, nri::BindPoint::COMPUTE);

        const uint32_t tilesX = ComputeVisBuffer64TileCountX(m_PreparedWidth);
        const uint32_t tilesY = ComputeVisBuffer64TileCountY(m_PreparedHeight);
        commands.Dispatch(tilesX, tilesY, 1u);

        if (m_Desc.EnableStats) {
            commands.KeepAlive(slot.RasterConstantsBuffer.AcquireLease());
            commands.KeepAlive(m_ActiveInstancesLease);
            commands.KeepAlive(m_ActiveSelectedClustersLease);
            commands.KeepAlive(m_ActiveArenaLease);
            if (m_ActiveVGPagePoolLease.IsLive()) {
                commands.KeepAlive(m_ActiveVGPagePoolLease);
            }
            commands.KeepAlive(m_ActiveSWQueueLease);
            if (!insideValidatedGraph) {
                commands.TransitionBuffer(m_ActiveInstancesNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
                commands.TransitionBuffer(m_ActiveSelectedClustersNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
                commands.TransitionBuffer(m_ActiveArenaNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
                if (m_ActiveDeformedArenaNative) {
                    commands.TransitionBuffer(m_ActiveDeformedArenaNative,
                                              RHI::RHIAccess::None,
                                              RHI::RHIAccess::ShaderResourceRead,
                                              RHI::RHIPipelineStage::None,
                                              RHI::RHIPipelineStage::ComputeShader);
                }
                if (m_ActiveVGPagePoolNative) {
                    commands.TransitionBuffer(m_ActiveVGPagePoolNative,
                                              RHI::RHIAccess::None,
                                              RHI::RHIAccess::ShaderResourceRead,
                                              RHI::RHIPipelineStage::None,
                                              RHI::RHIPipelineStage::ComputeShader);
                }
                commands.TransitionBuffer(m_ActiveSWQueueNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
            }

            RHI::RHIPipelineLayout& rasterLayout = m_PreparedUseBuffer ? m_RasterBufferLayout : m_RasterImageLayout;
            nri::Pipeline* clearStatsPSO = m_PreparedUseBuffer ? m_ClearStatsBufferPSO : m_ClearStatsImagePSO;
            nri::DescriptorSet* rasterS2 = m_PreparedUseBuffer ? slot.RasterBufferSpace2Set : slot.RasterImageSpace2Set;
            if (!clearStatsPSO || !rasterS2 || !slot.RasterSpace8Set) return false;

            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, rasterLayout);
            commands.SetPipeline(clearStatsPSO);
            commands.SetRootDescriptor(0u, slot.RasterConstantsBuffer.GetCBV(), 0u, nri::BindPoint::COMPUTE);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, rasterS2, nri::BindPoint::COMPUTE);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.RasterSpace8Set, nri::BindPoint::COMPUTE);
            commands.Dispatch(1u, 1u, 1u);
        }

        return true;
    }

    bool VisBufferSWRasterizer::RecordRaster(RHI::RHICommandBuffer& commands) {
        if (!IsValid() || !m_Prepared || m_ActiveSlot >= m_Slots.size() || !commands.IsRecording()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        commands.KeepAlive(m_ActiveTargetLease);
        commands.KeepAlive(slot.RasterConstantsBuffer.AcquireLease());
        commands.KeepAlive(slot.StatsBuffer.AcquireLease());
        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(m_ActiveSelectedClustersLease);
        commands.KeepAlive(m_ActiveArenaLease);
        if (m_ActiveDeformedArenaLease.IsLive()) {
            commands.KeepAlive(m_ActiveDeformedArenaLease);
        }
        if (m_ActiveVGPagePoolLease.IsLive()) {
            commands.KeepAlive(m_ActiveVGPagePoolLease);
        }
        commands.KeepAlive(m_ActiveSWQueueLease);
        if (m_ActiveDispatchArgsNative) {
            commands.KeepAlive(m_ActiveDispatchArgsLease);
        }

        const bool insideValidatedGraph = RHI::RHIDevice::Get().GetResources().HasAccessValidator(commands.GetNative());
        if (!insideValidatedGraph) {
            if (m_ActiveDispatchArgsNative) {
                commands.TransitionBuffer(m_ActiveDispatchArgsNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ArgumentBuffer,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::Indirect);
            }
            if (!m_Desc.EnableStats) {
                commands.TransitionBuffer(m_ActiveInstancesNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
                commands.TransitionBuffer(m_ActiveSelectedClustersNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
                commands.TransitionBuffer(m_ActiveArenaNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
                if (m_ActiveDeformedArenaNative) {
                    commands.TransitionBuffer(m_ActiveDeformedArenaNative,
                                              RHI::RHIAccess::None,
                                              RHI::RHIAccess::ShaderResourceRead,
                                              RHI::RHIPipelineStage::None,
                                              RHI::RHIPipelineStage::ComputeShader);
                }
                if (m_ActiveVGPagePoolNative) {
                    commands.TransitionBuffer(m_ActiveVGPagePoolNative,
                                              RHI::RHIAccess::None,
                                              RHI::RHIAccess::ShaderResourceRead,
                                              RHI::RHIPipelineStage::None,
                                              RHI::RHIPipelineStage::ComputeShader);
                }
                commands.TransitionBuffer(m_ActiveSWQueueNative,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
            }
        }

        if (m_PreparedUseBuffer && m_ActiveBufferNative) {
            commands.TransitionBuffer(m_ActiveBufferNative,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader,
                                      RHI::RHIPipelineStage::ComputeShader);
        } else if (!m_PreparedUseBuffer && m_ActiveImageNative) {
            commands.TransitionTexture(m_ActiveImageNative,
                                       RHI::RHIResourceLayout::ShaderResourceStorage,
                                       RHI::RHIResourceLayout::ShaderResourceStorage);
        }
        commands.TransitionBuffer(slot.StatsBuffer.GetNative(),
                                  RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader,
                                  RHI::RHIPipelineStage::ComputeShader);

        RHI::RHIPipelineLayout& rasterLayout = m_PreparedUseBuffer ? m_RasterBufferLayout : m_RasterImageLayout;
        nri::Pipeline* rasterPSO = m_PreparedUseBuffer ? m_RasterBufferPSO : m_RasterImagePSO;
        nri::DescriptorSet* rasterS2 = m_PreparedUseBuffer ? slot.RasterBufferSpace2Set : slot.RasterImageSpace2Set;
        if (!rasterPSO || !rasterS2 || !slot.RasterSpace8Set) return false;

        pool->Bind(commands.GetNative());
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, rasterLayout);
        commands.SetPipeline(rasterPSO);
        commands.SetRootDescriptor(0u, slot.RasterConstantsBuffer.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, rasterS2, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.RasterSpace8Set, nri::BindPoint::COMPUTE);

        if (m_ActiveDispatchArgsNative) {
            commands.DispatchIndirect(*m_ActiveDispatchArgsNative, m_PreparedQueueArgsOffset);
        } else if (m_PreparedClusterCount > 0u) {
            Detail::DispatchRasterGroups(commands, m_PreparedClusterCount);
        }

        return true;
    }

    bool VisBufferSWRasterizer::RecordClearAndRaster(RHI::RHICommandBuffer& commands) {
        return RecordClear(commands) && RecordRaster(commands);
    }

    bool VisBufferSWRasterizer::PrepareDepthExport(const VisBufferDepthExportInputs& inputs,
                                                   bool advanceFrameSlot) {
        if (!IsValid() || !HasDepthExportPipelines()) return false;
        if (inputs.Source64.Width == 0u || inputs.Source64.Height == 0u) {
            m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: invalid target dimensions.";
            return false;
        }
        bool useBuffer = false;
        if (!ResolveUseBufferFallback(inputs.Source64, useBuffer)) {
            m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: Source64 target invalid.";
            return false;
        }
        if (useBuffer && (!inputs.Source64.BufferTarget->GetSRV() || !m_DepthExportBufferReady)) {
            m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: BufferFallback SRV or pipeline unavailable.";
            return false;
        }
        if (!useBuffer && (!inputs.Source64.ImageTarget->GetUAV() || !m_DepthExportImageReady)) {
            m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: R64_UINT UAV or pipeline unavailable.";
            return false;
        }
        if (!inputs.VisBuffer || !inputs.VisBuffer->IsValid() || !inputs.VisBuffer->GetRTV()) {
            m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: VisBuffer RTV invalid.";
            return false;
        }
        nri::Descriptor* dsv = inputs.SceneDepthDSVOverride
            ? inputs.SceneDepthDSVOverride
            : (inputs.SceneDepth ? inputs.SceneDepth->GetDSV() : nullptr);
        if (!dsv) {
            m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: SceneDepth DSV invalid.";
            return false;
        }

        if (advanceFrameSlot) {
            if (!BeginFrame()) return false;
        } else {
            auto& device = RHI::RHIDevice::Get();
            if (!device.CanCreateResources() || device.GetEpoch() != m_DeviceEpoch || m_ActiveSlot >= m_Slots.size()) {
                m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: invalid frame slot.";
                return false;
            }
        }

        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        VisBufferDepthExportConstants cb{};
        cb.Width = inputs.Source64.Width;
        cb.Height = inputs.Source64.Height;
        cb.TilesX = ComputeVisBuffer64TileCountX(inputs.Source64.Width);
        cb.Flags = 0u;
        if (!slot.DepthExportConstantsBuffer.UpdateData(&cb, sizeof(cb))) {
            m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: failed updating DepthExportConstantsBuffer.";
            return false;
        }

        bool bindOk = false;
        if (useBuffer) {
            bindOk = slot.DepthExportBufferSpace8Set != nullptr &&
                     pool->UpdateBufferRange(slot.DepthExportBufferSpace8Set, 0u, 0u, { inputs.Source64.BufferTarget->GetSRV() });
        } else {
            bindOk = slot.DepthExportImageSpace8Set != nullptr &&
                     pool->UpdateStorageTexture(slot.DepthExportImageSpace8Set, 0u, 0u, inputs.Source64.ImageTarget->GetUAV());
        }
        if (!bindOk) {
            m_Diagnostic = "VISBUFFER_DEPTH_EXPORT_PREPARE: failed updating space8 descriptors.";
            return false;
        }

        m_DepthExportUseBuffer = useBuffer;
        m_ActiveExportImageNative = useBuffer ? nullptr : inputs.Source64.ImageTarget->GetNative();
        m_ActiveExportBufferNative = useBuffer ? inputs.Source64.BufferTarget->GetNative() : nullptr;
        m_ActiveExportSourceLease = useBuffer
            ? inputs.Source64.BufferTarget->AcquireLease()
            : inputs.Source64.ImageTarget->AcquireLease();
        m_DepthExportPrepared = true;
        return true;
    }

    bool VisBufferSWRasterizer::DeclareDepthExportReads(RenderGraph& graph,
                                                        std::string_view passName,
                                                        const VisBufferDepthExportInputs& inputs) const {
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) return false;
        bool useBuffer = false;
        if (!ResolveUseBufferFallback(inputs.Source64, useBuffer)) return false;

        const auto& slot = m_Slots[m_ActiveSlot];
        if (!graph.DeclareBuffer(passName, slot.DepthExportConstantsBuffer.AcquireLease(),
                                 RHI::RHIAccess::ConstantBuffer, RenderGraph::Access::Read, true)) {
            return false;
        }
        if (useBuffer) {
            if (!graph.DeclareBuffer(passName, inputs.Source64.BufferTarget->AcquireLease(),
                                     RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true)) {
                return false;
            }
        }
        return true;
    }

    bool VisBufferSWRasterizer::DeclareDepthExportPass(RenderGraph& graph,
                                                       std::string_view passName,
                                                       RenderGraph::Resource visBufferRes,
                                                       RenderGraph::Resource sceneDepthRes,
                                                       RenderGraph::Resource swImageRes,
                                                       const VisBufferDepthExportInputs& inputs,
                                                       std::vector<std::string> dependencies) const {
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) return false;
        bool useBuffer = false;
        if (!ResolveUseBufferFallback(inputs.Source64, useBuffer)) return false;

        std::vector<RenderGraph::Use> uses = {
            { visBufferRes, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Load },
            { sceneDepthRes, RHI::RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Load }
        };
        if (!useBuffer && swImageRes != UINT32_MAX) {
            uses.push_back({ swImageRes, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None });
        }
        graph.AddPass(std::string(passName), std::move(uses), std::move(dependencies));
        return DeclareDepthExportReads(graph, passName, inputs);
    }

    bool VisBufferSWRasterizer::RecordDepthExport(RHI::RHICommandBuffer& commands,
                                                  const VisBufferDepthExportInputs& inputs,
                                                  bool manageRenderingPass) {
        if (!IsValid() || !m_DepthExportPrepared || m_ActiveSlot >= m_Slots.size() || !commands.IsRecording()) {
            return false;
        }
        if (!inputs.VisBuffer || !inputs.VisBuffer->IsValid() || !inputs.VisBuffer->GetRTV()) return false;
        nri::Descriptor* dsv = inputs.SceneDepthDSVOverride
            ? inputs.SceneDepthDSVOverride
            : (inputs.SceneDepth ? inputs.SceneDepth->GetDSV() : nullptr);
        if (!dsv) return false;

        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        nri::Pipeline* pso = GetOrCreateDepthExportPipeline(inputs.DepthFormat, m_DepthExportUseBuffer);
        if (!pso) return false;

        commands.KeepAlive(m_ActiveExportSourceLease);
        commands.KeepAlive(slot.DepthExportConstantsBuffer.AcquireLease());
        commands.KeepAlive(inputs.VisBuffer->AcquireLease());
        if (inputs.SceneDepth && inputs.SceneDepth->IsValid()) {
            commands.KeepAlive(inputs.SceneDepth->AcquireLease());
        }

        const bool insideValidatedGraph = RHI::RHIDevice::Get().GetResources().HasAccessValidator(commands.GetNative());
        if (!insideValidatedGraph) {
            if (m_DepthExportUseBuffer && m_ActiveExportBufferNative) {
                commands.TransitionBuffer(m_ActiveExportBufferNative,
                                          RHI::RHIAccess::ShaderResourceStorage,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::ComputeShader,
                                          RHI::RHIPipelineStage::FragmentShader);
            } else if (!m_DepthExportUseBuffer && m_ActiveExportImageNative) {
                commands.TransitionTexture(m_ActiveExportImageNative,
                                           RHI::RHIResourceLayout::ShaderResourceStorage,
                                           RHI::RHIResourceLayout::ShaderResourceStorage);
            }
            if (manageRenderingPass) {
                commands.TransitionTexture(inputs.VisBuffer->GetNative(),
                                           RHI::RHIResourceLayout::Undefined,
                                           RHI::RHIResourceLayout::ColorAttachment);
                if (inputs.SceneDepth && inputs.SceneDepth->IsValid()) {
                    commands.TransitionTexture(inputs.SceneDepth->GetNative(),
                                               RHI::RHIResourceLayout::Undefined,
                                               RHI::RHIResourceLayout::DepthStencilWrite);
                }
            }
        }

        if (manageRenderingPass) {
            nri::AttachmentDesc vc{};
            vc.descriptor = inputs.VisBuffer->GetRTV();
            vc.loadOp = nri::LoadOp::LOAD;
            vc.storeOp = nri::StoreOp::STORE;

            nri::AttachmentDesc vd{};
            vd.descriptor = dsv;
            vd.loadOp = nri::LoadOp::LOAD;
            vd.storeOp = nri::StoreOp::STORE;

            nri::RenderingDesc rd{};
            rd.colors = &vc;
            rd.colorNum = 1u;
            rd.depth = vd;
            commands.BeginRendering(rd);
        }

        RHI::RHIPipelineLayout& layout = m_DepthExportUseBuffer ? m_DepthExportBufferLayout : m_DepthExportImageLayout;
        nri::DescriptorSet* s8Set = m_DepthExportUseBuffer ? slot.DepthExportBufferSpace8Set : slot.DepthExportImageSpace8Set;
        if (!s8Set) {
            if (manageRenderingPass) commands.EndRendering();
            return false;
        }

        pool->Bind(commands.GetNative());
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, layout);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, s8Set, nri::BindPoint::GRAPHICS);
        commands.SetRootDescriptor(0u, slot.DepthExportConstantsBuffer.GetCBV(), 0u, nri::BindPoint::GRAPHICS);
        commands.SetViewport({
            0.0f, 0.0f,
            static_cast<float>(inputs.Source64.Width),
            static_cast<float>(inputs.Source64.Height),
            0.0f, 1.0f
        });
        commands.SetScissor({
            0, 0,
            static_cast<nri::Dim_t>(inputs.Source64.Width),
            static_cast<nri::Dim_t>(inputs.Source64.Height)
        });
        commands.SetPipeline(pso);
        commands.Draw(3u, 1u, 0u, 0u);

        if (manageRenderingPass) {
            commands.EndRendering();
        }
        return true;
    }

    void VisBufferSWRasterizer::StampCompletion(RHI::RHICompletionToken token) {
        if (m_DescriptorRing.IsValid()) {
            m_DescriptorRing.StampActiveCompletion(token);
        }
        m_Prepared = false;
        m_ProgPrepared = false;
        m_TessPrepared = false;
        m_DepthExportPrepared = false;
    }

    bool VisBufferSWRasterizer::ReadbackStats(VisBufferSWRasterStats& outStats) const {
        outStats = {};
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) return false;
        auto& device = RHI::RHIDevice::Get();
        if (!device.WaitIdle()) return false;

        const auto& statsBuf = m_Slots[m_ActiveSlot].StatsBuffer;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = sizeof(VisBufferSWRasterStats);
        rbDesc.Usage = RHI::RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "SWRasterStatsReadback";
        RHI::RHIBuffer rb;
        RHI::RHICommandBuffer cmd;
        if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;
        cmd.KeepAlive(statsBuf.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionBuffer(statsBuf.GetNative(),
                             RHI::RHIAccess::ShaderResourceStorage,
                             RHI::RHIAccess::CopySource,
                             RHI::RHIPipelineStage::ComputeShader,
                             RHI::RHIPipelineStage::Copy);
        cmd.CopyBuffer(*rb.GetNative(), 0ull, *statsBuf.GetNative(), 0ull, sizeof(VisBufferSWRasterStats));
        cmd.TransitionBuffer(statsBuf.GetNative(),
                             RHI::RHIAccess::CopySource,
                             RHI::RHIAccess::ShaderResourceStorage,
                             RHI::RHIPipelineStage::Copy,
                             RHI::RHIPipelineStage::ComputeShader);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
        const void* ptr = rb.Map(0ull, sizeof(VisBufferSWRasterStats));
        if (!ptr) return false;
        std::memcpy(&outStats, ptr, sizeof(VisBufferSWRasterStats));
        rb.Unmap();
        return true;
    }

    bool VisBufferSWRasterizer::ReadbackVisBuffer64(const VisBufferSWTarget& target,
                                                    std::vector<uint64_t>& outLinearPixels) const {
        outLinearPixels.clear();
        if (!IsValid() || target.Width == 0u || target.Height == 0u) return false;
        bool useBuffer = false;
        if (!ResolveUseBufferFallback(target, useBuffer)) return false;

        auto& device = RHI::RHIDevice::Get();
        if (!device.WaitIdle()) return false;

        const uint64_t linearCount = static_cast<uint64_t>(target.Width) * static_cast<uint64_t>(target.Height);
        outLinearPixels.resize(static_cast<size_t>(linearCount));

        if (useBuffer) {
            const uint64_t swizzledCount = ComputeVisBuffer64SwizzledElementCount(target.Width, target.Height);
            const uint64_t totalBytes = swizzledCount * sizeof(uint64_t);
            if (target.BufferTarget->GetSize() < totalBytes) return false;

            RHI::RHIBufferDesc rbDesc{};
            rbDesc.Size = totalBytes;
            rbDesc.Usage = RHI::RHIBufferUsage::None;
            rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
            rbDesc.DebugName = "VisBuffer64BufReadback";
            RHI::RHIBuffer rb;
            RHI::RHICommandBuffer cmd;
            if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;
            cmd.KeepAlive(target.BufferTarget->AcquireLease());
            cmd.KeepAlive(rb.AcquireLease());
            cmd.TransitionBuffer(target.BufferTarget->GetNative(),
                                 RHI::RHIAccess::ShaderResourceStorage,
                                 RHI::RHIAccess::CopySource,
                                 RHI::RHIPipelineStage::ComputeShader,
                                 RHI::RHIPipelineStage::Copy);
            cmd.CopyBuffer(*rb.GetNative(), 0ull, *target.BufferTarget->GetNative(), 0ull, totalBytes);
            cmd.TransitionBuffer(target.BufferTarget->GetNative(),
                                 RHI::RHIAccess::CopySource,
                                 RHI::RHIAccess::ShaderResourceStorage,
                                 RHI::RHIPipelineStage::Copy,
                                 RHI::RHIPipelineStage::ComputeShader);
            if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

            const auto* src = static_cast<const uint64_t*>(rb.Map(0ull, totalBytes));
            if (!src) return false;
            for (uint32_t y = 0u; y < target.Height; ++y) {
                for (uint32_t x = 0u; x < target.Width; ++x) {
                    const uint64_t swzIdx = ComputeVisBuffer64SwizzleIndex(x, y, target.Width);
                    outLinearPixels[static_cast<size_t>(y) * target.Width + x] = src[swzIdx];
                }
            }
            rb.Unmap();
            return true;
        }

        const uint32_t rowAlign = std::max<uint32_t>(
            256u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint64_t rawRowBytes = static_cast<uint64_t>(target.Width) * sizeof(uint64_t);
        const uint64_t rowPitch = (rawRowBytes + rowAlign - 1ull) & ~static_cast<uint64_t>(rowAlign - 1ull);
        const uint64_t slicePitch = rowPitch * static_cast<uint64_t>(target.Height);

        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = slicePitch;
        rbDesc.Usage = RHI::RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "VisBuffer64ImgReadback";
        RHI::RHIBuffer rb;
        RHI::RHICommandBuffer cmd;
        if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;
        cmd.KeepAlive(target.ImageTarget->AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(target.ImageTarget->GetNative(),
                              RHI::RHIResourceLayout::ShaderResourceStorage,
                              RHI::RHIResourceLayout::CopySource);

        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = static_cast<uint32_t>(rowPitch);
        dl.slicePitch = static_cast<uint32_t>(slicePitch);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(target.Width);
        region.height = static_cast<nri::Dim_t>(target.Height);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *target.ImageTarget->GetNative(), region);
        cmd.TransitionTexture(target.ImageTarget->GetNative(),
                              RHI::RHIResourceLayout::CopySource,
                              RHI::RHIResourceLayout::ShaderResourceStorage);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const auto* srcBytes = static_cast<const uint8_t*>(rb.Map(0ull, slicePitch));
        if (!srcBytes) return false;
        for (uint32_t y = 0u; y < target.Height; ++y) {
            std::memcpy(
                outLinearPixels.data() + static_cast<size_t>(y) * target.Width,
                srcBytes + static_cast<size_t>(y) * rowPitch,
                static_cast<size_t>(rawRowBytes));
        }
        rb.Unmap();
        return true;
    }

} // namespace Kite
