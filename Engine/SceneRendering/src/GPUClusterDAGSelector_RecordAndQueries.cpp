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
        commands.KeepAlive(m_ActiveFoliageMetaLease);
        commands.KeepAlive(m_ActiveCullMetaLease);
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

        thread_local RHI::RHIBarrierGroup group;
        auto addSRVRead = [&](nri::Buffer* b) {
            if (b) {
                group.AddBuffer(b,
                                RHI::RHIAccess::None,
                                RHI::RHIAccess::ShaderResourceRead,
                                RHI::RHIPipelineStage::None,
                                RHI::RHIPipelineStage::ComputeShader);
            }
        };
        auto addEnsureUAV = [&](const RHI::RHIBuffer& buf) {
            if (nri::Buffer* b = buf.GetNative()) {
                group.AddBuffer(b,
                                RHI::RHIAccess::None,
                                RHI::RHIAccess::ShaderResourceStorage,
                                RHI::RHIPipelineStage::None,
                                RHI::RHIPipelineStage::ComputeShader);
            }
        };
        auto addUAV = [&](const RHI::RHIBuffer& buf) {
            if (nri::Buffer* b = buf.GetNative()) {
                group.AddBuffer(b,
                                RHI::RHIAccess::ShaderResourceStorage,
                                RHI::RHIAccess::ShaderResourceStorage,
                                RHI::RHIPipelineStage::ComputeShader,
                                RHI::RHIPipelineStage::ComputeShader);
            }
        };
        auto flushBarriers = [&]() {
            if (!group.IsEmpty()) {
                commands.PipelineBarrier(group);
                group.Clear();
            }
        };

        group.Clear();
        addSRVRead(m_ActiveArenaNative);
        addSRVRead(m_ActiveDeformedArenaNative);
        addSRVRead(m_ActiveInstancesNative);
        addSRVRead(m_ActiveFoliageMetaNative);
        addSRVRead(m_ActiveCullMetaNative);
        if (!RHI::RHIDevice::Get().GetResources().HasAccessValidator(commands.GetNative())) {
            for (nri::Texture* tex : m_ActiveHistoryHiZNatives) {
                if (tex) {
                    group.AddTexture(tex, RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResource);
                }
            }
        }
        addEnsureUAV(*argBuf);
        addEnsureUAV(*cntBuf);
        addEnsureUAV(*lkpBuf);
        addEnsureUAV(slot.VisDrawRecordsBuffer);
        addEnsureUAV(slot.SelectedClustersBuffer);
        addEnsureUAV(slot.MeshTaskArgBuffer);
        addEnsureUAV(slot.NodeQueueABuffer);
        addEnsureUAV(slot.NodeQueueBBuffer);
        addEnsureUAV(slot.QueueCountsBuffer);
        addEnsureUAV(slot.DeferredNodeQueueBuffer);
        addEnsureUAV(slot.SWClusterQueueBuffer);
        addEnsureUAV(slot.HWClusterQueueBuffer);
        addEnsureUAV(slot.ProgrammableQueueBuffer);
        addEnsureUAV(slot.BVHDispatchArgsBuffer);
        for (nri::Buffer* vgBuf : m_ActiveVGReadNatives) {
            addSRVRead(vgBuf);
        }
        if (m_ActiveVGKeysNative) {
            group.AddBuffer(m_ActiveVGKeysNative,
                            RHI::RHIAccess::None,
                            RHI::RHIAccess::ShaderResourceStorage,
                            RHI::RHIPipelineStage::None,
                            RHI::RHIPipelineStage::ComputeShader);
        }
        if (m_ActiveVGPrioNative) {
            group.AddBuffer(m_ActiveVGPrioNative,
                            RHI::RHIAccess::None,
                            RHI::RHIAccess::ShaderResourceStorage,
                            RHI::RHIPipelineStage::None,
                            RHI::RHIPipelineStage::ComputeShader);
        }
        flushBarriers();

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
            group.Clear();
            addUAV(*argBuf);
            addUAV(*cntBuf);
            addUAV(*lkpBuf);
            addUAV(slot.MeshTaskArgBuffer);
            addUAV(slot.QueueCountsBuffer);
            addUAV(slot.DeferredNodeQueueBuffer);
            addUAV(slot.SWClusterQueueBuffer);
            addUAV(slot.HWClusterQueueBuffer);
            addUAV(slot.ProgrammableQueueBuffer);
            addUAV(slot.BVHDispatchArgsBuffer);
            flushBarriers();

            const uint32_t seedGroups = (m_PreparedInstanceCount + 63u) / 64u;
            const bool compact = m_SeedPush.LevelPass == static_cast<uint32_t>(DAGSeedStrategy::Compact);
            if (compact) {
                commands.SetRootConstants(0u, &m_SeedPush, sizeof(m_SeedPush), nri::BindPoint::COMPUTE);
                for (auto* pso : {m_PreCullPSO, m_PrefixPSO, m_ScatterPSO}) {
                    commands.SetPipeline(pso);
                    commands.Dispatch(pso == m_PrefixPSO ? 1u : seedGroups, 1u, 1u);
                    group.Clear();
                    addUAV(slot.QueueCountsBuffer);
                    if (pso == m_PreCullPSO) addUAV(*cntBuf);
                    if (pso == m_ScatterPSO)
                        group.AddBuffer(slot.BVHDispatchArgsBuffer.GetNative(),
                            RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ArgumentBuffer,
                            RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::Indirect);
                    flushBarriers();
                }
            }
            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_TraverseLayout);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2TraverseSet, nri::BindPoint::COMPUTE);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Space8TraverseSet, nri::BindPoint::COMPUTE);
            commands.SetPipeline(m_SeedRootsPSO);
            commands.SetRootConstants(0u, &m_SeedPush, sizeof(m_SeedPush), nri::BindPoint::COMPUTE);
            if (compact) commands.DispatchIndirect(slot.BVHDispatchArgsBuffer, 2ull * sizeof(GPUBVHDispatchArg));
            else commands.Dispatch(seedGroups, 1u, 1u);

            group.Clear();
            if (compact)
                group.AddBuffer(slot.BVHDispatchArgsBuffer.GetNative(),
                    RHI::RHIAccess::ArgumentBuffer, RHI::RHIAccess::ShaderResourceStorage,
                    RHI::RHIPipelineStage::Indirect, RHI::RHIPipelineStage::ComputeShader);
            addUAV(slot.NodeQueueABuffer);
            addUAV(slot.DeferredNodeQueueBuffer);
            addUAV(slot.QueueCountsBuffer);
            addUAV(*cntBuf);
            flushBarriers();

            if (!RecordBVHTraversalPasses(commands, 0u)) {
                return false;
            }

            group.Clear();
            addUAV(*argBuf);
            addUAV(*cntBuf);
            addUAV(*lkpBuf);
            addUAV(slot.VisDrawRecordsBuffer);
            addUAV(slot.SelectedClustersBuffer);
            addUAV(slot.MeshTaskArgBuffer);
            addUAV(slot.QueueCountsBuffer);
            addUAV(slot.DeferredNodeQueueBuffer);
            addUAV(slot.SWClusterQueueBuffer);
            addUAV(slot.HWClusterQueueBuffer);
            addUAV(slot.ProgrammableQueueBuffer);
            addUAV(slot.BVHDispatchArgsBuffer);
            flushBarriers();

            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Layout);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2Set, nri::BindPoint::COMPUTE);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Space8Set, nri::BindPoint::COMPUTE);
            commands.SetPipeline(m_FinalizeMeshTaskPSO);
            commands.SetRootConstants(0u, &zeroPush, sizeof(zeroPush), nri::BindPoint::COMPUTE);
            commands.Dispatch(1u, 1u, 1u);
        }
        return m_InstanceRetest || CopyInstanceCounters(commands);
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
        commands.KeepAlive(m_ActiveFoliageMetaLease);
        commands.KeepAlive(m_ActiveCullMetaLease);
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

        thread_local RHI::RHIBarrierGroup group;
        auto addSRVRead = [&](nri::Buffer* b) {
            if (b) {
                group.AddBuffer(b,
                                RHI::RHIAccess::None,
                                RHI::RHIAccess::ShaderResourceRead,
                                RHI::RHIPipelineStage::None,
                                RHI::RHIPipelineStage::ComputeShader);
            }
        };
        auto addEnsureUAV = [&](const RHI::RHIBuffer& buf) {
            if (nri::Buffer* b = buf.GetNative()) {
                group.AddBuffer(b,
                                RHI::RHIAccess::None,
                                RHI::RHIAccess::ShaderResourceStorage,
                                RHI::RHIPipelineStage::None,
                                RHI::RHIPipelineStage::ComputeShader);
            }
        };
        auto addUAV = [&](const RHI::RHIBuffer& buf) {
            if (nri::Buffer* b = buf.GetNative()) {
                group.AddBuffer(b,
                                RHI::RHIAccess::ShaderResourceStorage,
                                RHI::RHIAccess::ShaderResourceStorage,
                                RHI::RHIPipelineStage::ComputeShader,
                                RHI::RHIPipelineStage::ComputeShader);
            }
        };
        auto flushBarriers = [&]() {
            if (!group.IsEmpty()) {
                commands.PipelineBarrier(group);
                group.Clear();
            }
        };

        group.Clear();
        addSRVRead(m_ActiveArenaNative);
        addSRVRead(m_ActiveDeformedArenaNative);
        addSRVRead(m_ActiveInstancesNative);
        addSRVRead(m_ActiveFoliageMetaNative);
        addSRVRead(m_ActiveCullMetaNative);
        if (!RHI::RHIDevice::Get().GetResources().HasAccessValidator(commands.GetNative())) {
            for (nri::Texture* tex : m_ActiveCurrentHiZNatives) {
                if (tex) {
                    group.AddTexture(tex, RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResource);
                }
            }
        }
        addEnsureUAV(*argBuf);
        addEnsureUAV(*cntBuf);
        addEnsureUAV(*lkpBuf);
        addEnsureUAV(slot.VisDrawRecordsBuffer);
        addEnsureUAV(slot.SelectedClustersBuffer);
        addEnsureUAV(slot.MeshTaskArgBuffer);
        addEnsureUAV(slot.NodeQueueABuffer);
        addEnsureUAV(slot.NodeQueueBBuffer);
        addEnsureUAV(slot.QueueCountsBuffer);
        addEnsureUAV(slot.DeferredNodeQueueBuffer);
        addEnsureUAV(slot.SWClusterQueueBuffer);
        addEnsureUAV(slot.HWClusterQueueBuffer);
        addEnsureUAV(slot.ProgrammableQueueBuffer);
        addEnsureUAV(slot.BVHDispatchArgsBuffer);
        for (nri::Buffer* vgBuf : m_ActiveVGReadNatives) {
            addSRVRead(vgBuf);
        }
        if (m_ActiveVGKeysNative) {
            group.AddBuffer(m_ActiveVGKeysNative,
                            RHI::RHIAccess::None,
                            RHI::RHIAccess::ShaderResourceStorage,
                            RHI::RHIPipelineStage::None,
                            RHI::RHIPipelineStage::ComputeShader);
        }
        if (m_ActiveVGPrioNative) {
            group.AddBuffer(m_ActiveVGPrioNative,
                            RHI::RHIAccess::None,
                            RHI::RHIAccess::ShaderResourceStorage,
                            RHI::RHIPipelineStage::None,
                            RHI::RHIPipelineStage::ComputeShader);
        }
        flushBarriers();

        GPUBVHTraversePushConstants phase2Push{ 0u, 1u, 0u, m_EffectiveMaxQueueNodes, 1u, 0u, 0u, 0u };
        if (m_InstanceRetest) {
            phase2Push = m_SeedPush;
            phase2Push.Phase = 1u;
        }
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Layout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Space8Phase2Set, nri::BindPoint::COMPUTE);
        commands.SetPipeline(m_PreparePhase2PSO);
        commands.SetRootConstants(0u, &phase2Push, sizeof(phase2Push), nri::BindPoint::COMPUTE);
        commands.Dispatch(1u, 1u, 1u);

        group.Clear();
        if (nri::Buffer* argsBuf = slot.BVHDispatchArgsBuffer.GetNative()) {
            group.AddBuffer(argsBuf,
                            RHI::RHIAccess::ShaderResourceStorage,
                            RHI::RHIAccess::ArgumentBuffer,
                            RHI::RHIPipelineStage::ComputeShader,
                            RHI::RHIPipelineStage::Indirect);
        }
        addUAV(slot.QueueCountsBuffer);
        addUAV(slot.DeferredNodeQueueBuffer);
        flushBarriers();

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_TraverseLayout);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2TraverseSet, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Space8Phase2TraverseSet, nri::BindPoint::COMPUTE);
        commands.SetPipeline(m_InstanceRetest ? m_SeedRootsPSO : m_SeedPhase2PSO);
        commands.SetRootConstants(0u, &phase2Push, sizeof(phase2Push), nri::BindPoint::COMPUTE);
        commands.DispatchIndirect(
            slot.BVHDispatchArgsBuffer, 2ull * sizeof(GPUBVHDispatchArg));
        if (!commands.IsRecording()) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_RECORD_PHASE2: DispatchIndirect failed for CSSeedPhase2Queue.";
            return false;
        }

        group.Clear();
        if (nri::Buffer* argsBuf = slot.BVHDispatchArgsBuffer.GetNative()) {
            group.AddBuffer(argsBuf,
                            RHI::RHIAccess::ArgumentBuffer,
                            RHI::RHIAccess::ShaderResourceStorage,
                            RHI::RHIPipelineStage::Indirect,
                            RHI::RHIPipelineStage::ComputeShader);
        }
        addUAV(slot.NodeQueueABuffer);
        addUAV(slot.QueueCountsBuffer);
        addUAV(*cntBuf);
        flushBarriers();

        if (!RecordBVHTraversalPasses(commands, 1u)) {
            return false;
        }

        group.Clear();
        addUAV(*argBuf);
        addUAV(*cntBuf);
        addUAV(*lkpBuf);
        addUAV(slot.VisDrawRecordsBuffer);
        addUAV(slot.SelectedClustersBuffer);
        addUAV(slot.MeshTaskArgBuffer);
        addUAV(slot.QueueCountsBuffer);
        addUAV(slot.DeferredNodeQueueBuffer);
        addUAV(slot.SWClusterQueueBuffer);
        addUAV(slot.HWClusterQueueBuffer);
        addUAV(slot.ProgrammableQueueBuffer);
        addUAV(slot.BVHDispatchArgsBuffer);
        flushBarriers();

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Layout);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Space8Phase2Set, nri::BindPoint::COMPUTE);
        commands.SetPipeline(m_FinalizeMeshTaskPSO);
        commands.SetRootConstants(0u, &phase2Push, sizeof(phase2Push), nri::BindPoint::COMPUTE);
        commands.Dispatch(1u, 1u, 1u);
        return !m_InstanceRetest || CopyInstanceCounters(commands);
    }

    bool GPUClusterDAGSelector::CopyInstanceCounters(RHI::RHICommandBuffer& commands) {
        auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.Sample.Generation) return true;
        if (!commands.KeepAlive(slot.CounterReadback.AcquireLease())) return false;
        auto* src = slot.QueueCountsBuffer.GetNative();
        commands.TransitionBuffer(src, RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::CopySource,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::Copy);
        commands.CopyBuffer(*slot.CounterReadback.GetNative(), 0, *src, sizeof(DAGQueueRoutingTelemetry),
                            sizeof(GPUInstanceCounters));
        commands.TransitionBuffer(src, RHI::RHIAccess::CopySource, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::Copy, RHI::RHIPipelineStage::ComputeShader);
        slot.Copied = commands.IsRecording();
        return slot.Copied;
    }

    bool GPUClusterDAGSelector::PollInstanceTelemetry(uint64_t view, GPUInstanceTelemetry& out) {
        auto& device = RHI::RHIDevice::Get();
        out = {};
        if (!IsValid() || device.GetEpoch() != m_DeviceEpoch) return false;
        for (auto& slot : m_Slots) {
            if (slot.Sample.ViewKey != view || !slot.CounterToken || !device.IsCompleted(slot.CounterToken))
                continue;
            if (!slot.Sample.Valid) {
                const void* bytes = slot.CounterReadback.Map(0, sizeof(GPUInstanceCounters));
                if (!bytes) continue;
                std::memcpy(&slot.Sample.Counters, bytes, sizeof(GPUInstanceCounters));
                slot.CounterReadback.Unmap();
                slot.Sample.Valid = true;
            }
            if (!out.Valid || slot.Sample.Generation > out.Generation) out = slot.Sample;
        }
        return out.Valid;
    }

    void GPUClusterDAGSelector::StampCompletion(RHI::RHICompletionToken token) {
        if (m_Prepared && m_ActiveSlot < m_Slots.size() && m_Slots[m_ActiveSlot].Copied)
            m_Slots[m_ActiveSlot].CounterToken = token;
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
