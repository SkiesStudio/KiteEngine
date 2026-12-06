#include "GPUClusterDAGSelectorInternal.hpp"

namespace Kite {
    using namespace Kite::Detail;


    bool GPUClusterDAGSelector::RecordSelect(RHI::RHICommandBuffer& commands) {
        if (!m_Prepared || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) return false;
        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        const uint32_t batchSlot = static_cast<uint32_t>(m_ActiveSlot);
        const auto* argBuf = m_IndirectBatch.GetArgumentBuffer(batchSlot);
        const auto* cntBuf = m_IndirectBatch.GetCountBuffer(batchSlot);
        const auto* lkpBuf = m_IndirectBatch.GetInstanceLookupBuffer(batchSlot);

        commands.KeepAlive(m_ActiveArenaLease);
        if (m_ActiveDeformedArenaNative) {
            commands.KeepAlive(m_ActiveDeformedArenaLease);
        }
        commands.KeepAlive(m_ActiveInstancesLease);
        for (const auto& vgLease : m_ActiveVGLeases) {
            commands.KeepAlive(vgLease);
        }
        commands.KeepAlive(m_FailOpenHiZTex.AcquireLease());
        for (const auto& lease : m_ActiveHistoryHiZLeases) {
            commands.KeepAlive(lease);
        }
        commands.KeepAlive(slot.CutConstantsBuffer.AcquireLease());
        commands.KeepAlive(slot.InputsBuffer.AcquireLease());
        commands.KeepAlive(slot.VisDrawRecordsBuffer.AcquireLease());
        commands.KeepAlive(slot.SelectedClustersBuffer.AcquireLease());
        commands.KeepAlive(slot.MeshTaskArgBuffer.AcquireLease());
        commands.KeepAlive(slot.NodeQueueABuffer.AcquireLease());
        commands.KeepAlive(slot.NodeQueueBBuffer.AcquireLease());
        commands.KeepAlive(slot.QueueCountsBuffer.AcquireLease());
        commands.KeepAlive(slot.DeferredNodeQueueBuffer.AcquireLease());
        commands.KeepAlive(slot.SWClusterQueueBuffer.AcquireLease());
        commands.KeepAlive(slot.HWClusterQueueBuffer.AcquireLease());
        commands.KeepAlive(slot.ProgrammableQueueBuffer.AcquireLease());
        commands.KeepAlive(slot.BVHDispatchArgsBuffer.AcquireLease());
        commands.KeepAlive(m_IndirectBatch.AcquireArgumentLease(batchSlot));
        commands.KeepAlive(m_IndirectBatch.AcquireCountLease(batchSlot));
        commands.KeepAlive(m_IndirectBatch.AcquireInstanceLookupLease(batchSlot));

        auto ensureUAVState = [&](const RHI::RHIBuffer& buf) {
            commands.TransitionBuffer(buf.GetNative(),
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        };
        auto uavBarrier = [&](const RHI::RHIBuffer& buf) {
            commands.TransitionBuffer(buf.GetNative(),
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader,
                                      RHI::RHIPipelineStage::ComputeShader);
        };

        if (m_ActiveArenaNative) {
            commands.TransitionBuffer(m_ActiveArenaNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceRead,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }
        if (m_ActiveDeformedArenaNative) {
            commands.TransitionBuffer(m_ActiveDeformedArenaNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceRead,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }
        if (m_ActiveInstancesNative) {
            commands.TransitionBuffer(m_ActiveInstancesNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceRead,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }
        if (!RHI::RHIDevice::Get().GetResources().HasAccessValidator(commands.GetNative())) {
            for (nri::Texture* tex : m_ActiveHistoryHiZNatives) {
                if (tex) {
                    commands.TransitionTexture(tex, RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResource);
                }
            }
        }
        ensureUAVState(*argBuf);
        ensureUAVState(*cntBuf);
        ensureUAVState(*lkpBuf);
        ensureUAVState(slot.VisDrawRecordsBuffer);
        ensureUAVState(slot.SelectedClustersBuffer);
        ensureUAVState(slot.MeshTaskArgBuffer);
        ensureUAVState(slot.NodeQueueABuffer);
        ensureUAVState(slot.NodeQueueBBuffer);
        ensureUAVState(slot.QueueCountsBuffer);
        ensureUAVState(slot.DeferredNodeQueueBuffer);
        ensureUAVState(slot.SWClusterQueueBuffer);
        ensureUAVState(slot.HWClusterQueueBuffer);
        ensureUAVState(slot.ProgrammableQueueBuffer);
        ensureUAVState(slot.BVHDispatchArgsBuffer);
        for (nri::Buffer* vgBuf : m_ActiveVGReadNatives) {
            if (vgBuf) {
                commands.TransitionBuffer(vgBuf,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
            }
        }
        if (m_ActiveVGKeysNative) {
            commands.TransitionBuffer(m_ActiveVGKeysNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }
        if (m_ActiveVGPrioNative) {
            commands.TransitionBuffer(m_ActiveVGPrioNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }

        const GPUBVHTraversePushConstants zeroPush{ 0u, 1u, 0u, m_EffectiveMaxQueueNodes, 0u, 0u, 0u, 0u };
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Layout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Space8Set, nri::BindPoint::COMPUTE);
        commands.SetRootConstants(0u, &zeroPush, sizeof(zeroPush), nri::BindPoint::COMPUTE);

        commands.SetPipeline(m_ClearPSO);
        const uint32_t clearGroups = std::max(1u, (m_IndirectBatch.GetMaxDrawCount() + 63u) / 64u);
        commands.Dispatch(clearGroups, 1u, 1u);

        if (m_PreparedInstanceCount > 0u) {
            uavBarrier(*argBuf);
            uavBarrier(*cntBuf);
            uavBarrier(*lkpBuf);
            uavBarrier(slot.MeshTaskArgBuffer);
            uavBarrier(slot.QueueCountsBuffer);
            uavBarrier(slot.DeferredNodeQueueBuffer);
            uavBarrier(slot.SWClusterQueueBuffer);
            uavBarrier(slot.HWClusterQueueBuffer);
            uavBarrier(slot.ProgrammableQueueBuffer);
            uavBarrier(slot.BVHDispatchArgsBuffer);

            commands.SetPipeline(m_SeedRootsPSO);
            commands.SetRootConstants(0u, &zeroPush, sizeof(zeroPush), nri::BindPoint::COMPUTE);
            const uint32_t seedGroups = std::max(1u, (m_PreparedInstanceCount + 63u) / 64u);
            commands.Dispatch(seedGroups, 1u, 1u);

            uavBarrier(slot.NodeQueueABuffer);
            uavBarrier(slot.DeferredNodeQueueBuffer);
            uavBarrier(slot.QueueCountsBuffer);
            uavBarrier(*cntBuf);

            if (!RecordBVHTraversalPasses(commands, 0u)) {
                return false;
            }

            uavBarrier(*argBuf);
            uavBarrier(*cntBuf);
            uavBarrier(*lkpBuf);
            uavBarrier(slot.VisDrawRecordsBuffer);
            uavBarrier(slot.SelectedClustersBuffer);
            uavBarrier(slot.MeshTaskArgBuffer);
            uavBarrier(slot.QueueCountsBuffer);
            uavBarrier(slot.DeferredNodeQueueBuffer);
            uavBarrier(slot.SWClusterQueueBuffer);
            uavBarrier(slot.HWClusterQueueBuffer);
            uavBarrier(slot.ProgrammableQueueBuffer);
            uavBarrier(slot.BVHDispatchArgsBuffer);

            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Layout);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2Set, nri::BindPoint::COMPUTE);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Space8Set, nri::BindPoint::COMPUTE);
            commands.SetPipeline(m_FinalizeMeshTaskPSO);
            commands.SetRootConstants(0u, &zeroPush, sizeof(zeroPush), nri::BindPoint::COMPUTE);
            commands.Dispatch(1u, 1u, 1u);
        }
        return true;
    }

    bool GPUClusterDAGSelector::RecordSelectPhase2(RHI::RHICommandBuffer& commands) {
        if (!m_Prepared || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) return false;
        if (m_PreparedInstanceCount == 0u) return true;

        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        const uint32_t batchSlot = static_cast<uint32_t>(m_ActiveSlot);
        const auto* argBuf = m_IndirectBatch.GetArgumentBuffer(batchSlot);
        const auto* cntBuf = m_IndirectBatch.GetCountBuffer(batchSlot);
        const auto* lkpBuf = m_IndirectBatch.GetInstanceLookupBuffer(batchSlot);

        commands.KeepAlive(m_ActiveArenaLease);
        if (m_ActiveDeformedArenaNative) {
            commands.KeepAlive(m_ActiveDeformedArenaLease);
        }
        commands.KeepAlive(m_ActiveInstancesLease);
        for (const auto& vgLease : m_ActiveVGLeases) {
            commands.KeepAlive(vgLease);
        }
        commands.KeepAlive(m_FailOpenHiZTex.AcquireLease());
        for (const auto& lease : m_ActiveCurrentHiZLeases) {
            commands.KeepAlive(lease);
        }
        commands.KeepAlive(slot.CutConstantsBuffer.AcquireLease());
        commands.KeepAlive(slot.InputsBuffer.AcquireLease());
        commands.KeepAlive(slot.VisDrawRecordsBuffer.AcquireLease());
        commands.KeepAlive(slot.SelectedClustersBuffer.AcquireLease());
        commands.KeepAlive(slot.MeshTaskArgBuffer.AcquireLease());
        commands.KeepAlive(slot.NodeQueueABuffer.AcquireLease());
        commands.KeepAlive(slot.NodeQueueBBuffer.AcquireLease());
        commands.KeepAlive(slot.QueueCountsBuffer.AcquireLease());
        commands.KeepAlive(slot.DeferredNodeQueueBuffer.AcquireLease());
        commands.KeepAlive(slot.SWClusterQueueBuffer.AcquireLease());
        commands.KeepAlive(slot.HWClusterQueueBuffer.AcquireLease());
        commands.KeepAlive(slot.ProgrammableQueueBuffer.AcquireLease());
        commands.KeepAlive(slot.BVHDispatchArgsBuffer.AcquireLease());
        commands.KeepAlive(m_IndirectBatch.AcquireArgumentLease(batchSlot));
        commands.KeepAlive(m_IndirectBatch.AcquireCountLease(batchSlot));
        commands.KeepAlive(m_IndirectBatch.AcquireInstanceLookupLease(batchSlot));

        auto ensureUAVState = [&](const RHI::RHIBuffer& buf) {
            commands.TransitionBuffer(buf.GetNative(),
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        };
        auto uavBarrier = [&](const RHI::RHIBuffer& buf) {
            commands.TransitionBuffer(buf.GetNative(),
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader,
                                      RHI::RHIPipelineStage::ComputeShader);
        };

        if (m_ActiveArenaNative) {
            commands.TransitionBuffer(m_ActiveArenaNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceRead,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }
        if (m_ActiveDeformedArenaNative) {
            commands.TransitionBuffer(m_ActiveDeformedArenaNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceRead,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }
        if (m_ActiveInstancesNative) {
            commands.TransitionBuffer(m_ActiveInstancesNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceRead,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }
        if (!RHI::RHIDevice::Get().GetResources().HasAccessValidator(commands.GetNative())) {
            for (nri::Texture* tex : m_ActiveCurrentHiZNatives) {
                if (tex) {
                    commands.TransitionTexture(tex, RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResource);
                }
            }
        }
        ensureUAVState(*argBuf);
        ensureUAVState(*cntBuf);
        ensureUAVState(*lkpBuf);
        ensureUAVState(slot.VisDrawRecordsBuffer);
        ensureUAVState(slot.SelectedClustersBuffer);
        ensureUAVState(slot.MeshTaskArgBuffer);
        ensureUAVState(slot.NodeQueueABuffer);
        ensureUAVState(slot.NodeQueueBBuffer);
        ensureUAVState(slot.QueueCountsBuffer);
        ensureUAVState(slot.DeferredNodeQueueBuffer);
        ensureUAVState(slot.SWClusterQueueBuffer);
        ensureUAVState(slot.HWClusterQueueBuffer);
        ensureUAVState(slot.ProgrammableQueueBuffer);
        ensureUAVState(slot.BVHDispatchArgsBuffer);
        for (nri::Buffer* vgBuf : m_ActiveVGReadNatives) {
            if (vgBuf) {
                commands.TransitionBuffer(vgBuf,
                                          RHI::RHIAccess::None,
                                          RHI::RHIAccess::ShaderResourceRead,
                                          RHI::RHIPipelineStage::None,
                                          RHI::RHIPipelineStage::ComputeShader);
            }
        }
        if (m_ActiveVGKeysNative) {
            commands.TransitionBuffer(m_ActiveVGKeysNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }
        if (m_ActiveVGPrioNative) {
            commands.TransitionBuffer(m_ActiveVGPrioNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }

        const GPUBVHTraversePushConstants phase2Push{ 0u, 1u, 0u, m_EffectiveMaxQueueNodes, 1u, 0u, 0u, 0u };
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Layout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Space8Phase2Set, nri::BindPoint::COMPUTE);
        commands.SetPipeline(m_PreparePhase2PSO);
        commands.SetRootConstants(0u, &phase2Push, sizeof(phase2Push), nri::BindPoint::COMPUTE);
        commands.Dispatch(1u, 1u, 1u);

        commands.TransitionBuffer(slot.BVHDispatchArgsBuffer.GetNative(),
                                  RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIAccess::ArgumentBuffer,
                                  RHI::RHIPipelineStage::ComputeShader,
                                  RHI::RHIPipelineStage::Indirect);
        uavBarrier(slot.QueueCountsBuffer);
        uavBarrier(slot.DeferredNodeQueueBuffer);

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_TraverseLayout);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2TraverseSet, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Space8Phase2TraverseSet, nri::BindPoint::COMPUTE);
        commands.SetPipeline(m_SeedPhase2PSO);
        commands.SetRootConstants(0u, &phase2Push, sizeof(phase2Push), nri::BindPoint::COMPUTE);
        commands.DispatchIndirect(
            slot.BVHDispatchArgsBuffer, 2ull * sizeof(GPUBVHDispatchArg));
        if (!commands.IsRecording()) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_RECORD_PHASE2: DispatchIndirect failed for CSSeedPhase2Queue.";
            return false;
        }

        commands.TransitionBuffer(slot.BVHDispatchArgsBuffer.GetNative(),
                                  RHI::RHIAccess::ArgumentBuffer,
                                  RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::Indirect,
                                  RHI::RHIPipelineStage::ComputeShader);
        uavBarrier(slot.NodeQueueABuffer);
        uavBarrier(slot.QueueCountsBuffer);
        uavBarrier(*cntBuf);

        if (!RecordBVHTraversalPasses(commands, 1u)) {
            return false;
        }

        uavBarrier(*argBuf);
        uavBarrier(*cntBuf);
        uavBarrier(*lkpBuf);
        uavBarrier(slot.VisDrawRecordsBuffer);
        uavBarrier(slot.SelectedClustersBuffer);
        uavBarrier(slot.MeshTaskArgBuffer);
        uavBarrier(slot.QueueCountsBuffer);
        uavBarrier(slot.DeferredNodeQueueBuffer);
        uavBarrier(slot.SWClusterQueueBuffer);
        uavBarrier(slot.HWClusterQueueBuffer);
        uavBarrier(slot.ProgrammableQueueBuffer);
        uavBarrier(slot.BVHDispatchArgsBuffer);

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Layout);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Space8Phase2Set, nri::BindPoint::COMPUTE);
        commands.SetPipeline(m_FinalizeMeshTaskPSO);
        commands.SetRootConstants(0u, &phase2Push, sizeof(phase2Push), nri::BindPoint::COMPUTE);
        commands.Dispatch(1u, 1u, 1u);
        return true;
    }

    void GPUClusterDAGSelector::StampCompletion(RHI::RHICompletionToken token) {
        if (m_DescriptorRing.IsValid()) {
            m_DescriptorRing.StampActiveCompletion(token);
        }
        m_Prepared = false;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetVisDrawRecordsBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].VisDrawRecordsBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetSelectedClustersBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].SelectedClustersBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetMeshTaskArgBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].MeshTaskArgBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetSWClusterQueueBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].SWClusterQueueBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetHWClusterQueueBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].HWClusterQueueBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetProgrammableQueueBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].ProgrammableQueueBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetQueueDispatchArgsBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].BVHDispatchArgsBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetQueueCountsBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].QueueCountsBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetDeferredNodeQueueBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].DeferredNodeQueueBuffer : nullptr;
    }

    bool GPUClusterDAGSelector::ReadbackSelection(DAGCutTelemetry& outTelemetry,
                                                  std::vector<GPUSelectedCluster>& outClusters,
                                                  std::vector<VisDrawRecord>& outVisRecords,
                                                  std::vector<nri::DrawIndexedDesc>& outArgs) const {
        outTelemetry = {};
        outClusters.clear();
        outVisRecords.clear();
        outArgs.clear();
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) return false;

        auto& device = RHI::RHIDevice::Get();
        if (!device.WaitIdle()) return false;

        const uint32_t batchSlot = static_cast<uint32_t>(m_ActiveSlot);
        const auto& slot = m_Slots[m_ActiveSlot];
        const auto* cntBuf = m_IndirectBatch.GetCountBuffer(batchSlot);
        const auto* argBuf = m_IndirectBatch.GetArgumentBuffer(batchSlot);
        if (!cntBuf || !argBuf) return false;

        auto readBuf = [&](const RHI::RHIBuffer& src, void* dst, uint64_t bytes) -> bool {
            if (bytes == 0ull || bytes > src.GetSize()) return false;
            RHI::RHIBufferDesc rbDesc{};
            rbDesc.Size = bytes;
            rbDesc.Usage = RHI::RHIBufferUsage::None;
            rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
            rbDesc.DebugName = "ClusterDAGReadback";
            RHI::RHIBuffer rb;
            RHI::RHICommandBuffer cmd;
            if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;
            cmd.KeepAlive(src.AcquireLease());
            cmd.KeepAlive(rb.AcquireLease());
            cmd.TransitionBuffer(src.GetNative(),
                                 RHI::RHIAccess::ShaderResourceStorage,
                                 RHI::RHIAccess::CopySource,
                                 RHI::RHIPipelineStage::ComputeShader,
                                 RHI::RHIPipelineStage::Copy);
            cmd.CopyBuffer(*rb.GetNative(), 0ull, *src.GetNative(), 0ull, bytes);
            cmd.TransitionBuffer(src.GetNative(),
                                 RHI::RHIAccess::CopySource,
                                 RHI::RHIAccess::ShaderResourceStorage,
                                 RHI::RHIPipelineStage::Copy,
                                 RHI::RHIPipelineStage::ComputeShader);
            if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
            const void* ptr = rb.Map(0ull, bytes);
            if (!ptr) return false;
            std::memcpy(dst, ptr, static_cast<size_t>(bytes));
            rb.Unmap();
            return true;
        };

        if (!readBuf(*cntBuf, &outTelemetry, sizeof(DAGCutTelemetry))) {
            return false;
        }
        const uint32_t emitted = std::min(outTelemetry.EmittedDrawCount, m_Desc.MaxOutputClusters);
        const uint32_t argCount = std::min(emitted, m_IndirectBatch.GetMaxDrawCount());
        if (emitted > 0u) {
            outClusters.resize(emitted);
            outVisRecords.resize(emitted);
            outArgs.resize(argCount);
            if (!readBuf(slot.SelectedClustersBuffer, outClusters.data(), static_cast<uint64_t>(emitted) * sizeof(GPUSelectedCluster)) ||
                !readBuf(slot.VisDrawRecordsBuffer, outVisRecords.data(), static_cast<uint64_t>(emitted) * sizeof(VisDrawRecord)) ||
                (argCount > 0u && !readBuf(*argBuf, outArgs.data(), static_cast<uint64_t>(argCount) * sizeof(nri::DrawIndexedDesc)))) {
                return false;
            }
        }
        return true;
    }

    bool GPUClusterDAGSelector::ReadbackQueueRouting(DAGQueueRoutingTelemetry& outQueueStats,
                                                     std::vector<uint32_t>& outSWQueue,
                                                     std::vector<uint32_t>& outHWQueue,
                                                     std::vector<uint32_t>& outProgQueue,
                                                     std::vector<GPUBVHDispatchArg>* outDispatchArgs) const {
        outQueueStats = {};
        outSWQueue.clear();
        outHWQueue.clear();
        outProgQueue.clear();
        if (outDispatchArgs) {
            outDispatchArgs->clear();
        }
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) return false;

        auto& device = RHI::RHIDevice::Get();
        if (!device.WaitIdle()) return false;

        const auto& slot = m_Slots[m_ActiveSlot];
        auto readBuf = [&](const RHI::RHIBuffer& src, void* dst, uint64_t bytes) -> bool {
            if (bytes == 0ull || bytes > src.GetSize()) return false;
            RHI::RHIBufferDesc rbDesc{};
            rbDesc.Size = bytes;
            rbDesc.Usage = RHI::RHIBufferUsage::None;
            rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
            rbDesc.DebugName = "ClusterDAGQueueReadback";
            RHI::RHIBuffer rb;
            RHI::RHICommandBuffer cmd;
            if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;
            cmd.KeepAlive(src.AcquireLease());
            cmd.KeepAlive(rb.AcquireLease());
            cmd.TransitionBuffer(src.GetNative(),
                                 RHI::RHIAccess::ShaderResourceStorage,
                                 RHI::RHIAccess::CopySource,
                                 RHI::RHIPipelineStage::ComputeShader,
                                 RHI::RHIPipelineStage::Copy);
            cmd.CopyBuffer(*rb.GetNative(), 0ull, *src.GetNative(), 0ull, bytes);
            cmd.TransitionBuffer(src.GetNative(),
                                 RHI::RHIAccess::CopySource,
                                 RHI::RHIAccess::ShaderResourceStorage,
                                 RHI::RHIPipelineStage::Copy,
                                 RHI::RHIPipelineStage::ComputeShader);
            if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
            const void* ptr = rb.Map(0ull, bytes);
            if (!ptr) return false;
            std::memcpy(dst, ptr, static_cast<size_t>(bytes));
            rb.Unmap();
            return true;
        };

        if (!readBuf(slot.QueueCountsBuffer, &outQueueStats, sizeof(DAGQueueRoutingTelemetry))) {
            return false;
        }
        const uint32_t swCount = std::min(outQueueStats.SWClusterCount, m_Desc.MaxOutputClusters);
        const uint32_t hwCount = std::min(outQueueStats.HWClusterCount, m_Desc.MaxOutputClusters);
        const uint32_t progCount = std::min(outQueueStats.ProgrammableClusterCount, m_Desc.MaxOutputClusters);
        if (swCount > 0u) {
            outSWQueue.resize(swCount);
            if (!readBuf(slot.SWClusterQueueBuffer, outSWQueue.data(), static_cast<uint64_t>(swCount) * sizeof(uint32_t))) {
                return false;
            }
        }
        if (hwCount > 0u) {
            outHWQueue.resize(hwCount);
            if (!readBuf(slot.HWClusterQueueBuffer, outHWQueue.data(), static_cast<uint64_t>(hwCount) * sizeof(uint32_t))) {
                return false;
            }
        }
        if (progCount > 0u) {
            outProgQueue.resize(progCount);
            if (!readBuf(slot.ProgrammableQueueBuffer, outProgQueue.data(), static_cast<uint64_t>(progCount) * sizeof(uint32_t))) {
                return false;
            }
        }
        if (outDispatchArgs) {
            outDispatchArgs->resize(6u);
            if (!readBuf(slot.BVHDispatchArgsBuffer, outDispatchArgs->data(), 6ull * sizeof(GPUBVHDispatchArg))) {
                return false;
            }
        }
        return true;
    }

} // namespace Kite
