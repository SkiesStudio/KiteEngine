#include "GPUClusterCullerInternal.hpp"

namespace Kite {
    using namespace Kite::Detail;


    bool GPUClusterCuller::DeclarePhase1CullReads(RenderGraph& graph, std::string_view passName) const {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        const SlotScratch& sc = m_SlotScratch[m_ActiveSlot];
        return
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                m_ActiveInstanceLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                m_ActiveArenaLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            graph.DeclareBuffer(passName, sc.Phase1ViewBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
            graph.DeclareBuffer(passName, sc.CandidatesBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
            graph.DeclareBuffer(passName, sc.DummyCountsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectArgumentBuffer,
                                                m_Phase1Batch.AcquireArgumentLease(m_ActiveSlot), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectCountBuffer,
                                                m_Phase1Batch.AcquireCountLease(m_ActiveSlot), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, m_Phase1Batch.AcquireInstanceLookupLease(m_ActiveSlot), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.DeferredBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.VisDecisionsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.DefDecisionsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.BlockSumsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.Phase1MeshTaskArgBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, m_ActiveDAGSelectedLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            graph.DeclareBuffer(passName, m_ActiveDAGMeshArgLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            (!m_ActiveDeformedArenaLease.IsLive() ||
             graph.DeclareBuffer(passName, m_ActiveDeformedArenaLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true));
    }

    bool GPUClusterCuller::DeclarePhase1CullPass(RenderGraph& graph,
                                                 std::string_view passName,
                                                 std::span<const RenderGraph::Resource> historyHiZResources,
                                                 RenderGraph::Resource failOpenHiZResource) const {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        return DeclarePhase1CullTextures(graph, passName, historyHiZResources, failOpenHiZResource, m_HistoryValidThisFrame) &&
               DeclarePhase1CullReads(graph, passName);
    }

    bool GPUClusterCuller::DeclarePhase1DrawReads(RenderGraph& graph, std::string_view passName) const {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        const SlotScratch& sc = m_SlotScratch[m_ActiveSlot];
        bool ok = M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectArgumentBuffer,
                                                      m_Phase1Batch.AcquireArgumentLease(m_ActiveSlot), RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, true);
        if (m_Phase1Batch.UsesHardwareCountBuffer()) {
            ok = ok && M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectCountBuffer,
                                                           m_Phase1Batch.AcquireCountLease(m_ActiveSlot), RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, true);
        }
        return ok &&
               graph.DeclareBuffer(passName, sc.Phase1MeshTaskArgBuffer.AcquireLease(),
                                   RHI::RHIAccess::ArgumentBuffer | RHI::RHIAccess::ShaderResourceRead,
                                   RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, m_Phase1Batch.AcquireInstanceLookupLease(m_ActiveSlot),
                                   RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::ShaderResourceRead) &&
               M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                   m_ActiveInstanceLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
               M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                   m_ActiveArenaLease,
                                                   RHI::RHIAccess::ShaderResourceRead | RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::IndexBuffer,
                                                   RenderGraph::Access::Read, true);
    }

    bool GPUClusterCuller::DeclareCurrentMaxHiZPasses(RenderGraph& graph,
                                                      RenderGraph::Resource phase1DepthRes,
                                                      std::span<const RenderGraph::Resource> currentHiZResources,
                                                      std::string_view passPrefix) {
        if (currentHiZResources.empty()) return false;
        return DeclareHiZPyramidPasses(graph, phase1DepthRes, currentHiZResources, passPrefix);
    }

    bool GPUClusterCuller::DeclareHiZPyramidPasses(RenderGraph& graph,
                                                   RenderGraph::Resource depthRes,
                                                   std::span<const RenderGraph::Resource> hiZResources,
                                                   std::string_view passPrefix) {
        if (!m_HiZPass || !m_HiZPass->IsInitialized() || hiZResources.empty()) return false;
        return m_HiZPass->DeclarePyramid(graph, depthRes, hiZResources, passPrefix);
    }

    bool GPUClusterCuller::DeclarePhase2RetestTextures(RenderGraph& graph,
                                                      std::string_view passName,
                                                      std::span<const RenderGraph::Resource> currentHiZResources,
                                                      RenderGraph::Resource failOpenHiZResource) const {
        std::vector<RenderGraph::Use> texUses;
        texUses.push_back({ failOpenHiZResource, RHI::RHIResourceLayout::ShaderResource });
        for (const auto& res : currentHiZResources) {
            texUses.push_back({ res, RHI::RHIResourceLayout::ShaderResource });
        }
        graph.AddPass(std::string(passName), std::move(texUses));
        return true;
    }

    bool GPUClusterCuller::DeclarePhase2RetestReads(RenderGraph& graph, std::string_view passName) const {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        const SlotScratch& sc = m_SlotScratch[m_ActiveSlot];
        return
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                m_ActiveInstanceLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                m_ActiveArenaLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            graph.DeclareBuffer(passName, sc.Phase2ViewBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
            graph.DeclareBuffer(passName, sc.DeferredBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectCountBuffer,
                                                m_Phase1Batch.AcquireCountLease(m_ActiveSlot), RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectArgumentBuffer,
                                                m_Phase2Batch.AcquireArgumentLease(m_ActiveSlot), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectCountBuffer,
                                                m_Phase2Batch.AcquireCountLease(m_ActiveSlot), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, m_Phase2Batch.AcquireInstanceLookupLease(m_ActiveSlot), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.DummyDeferredBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.VisDecisionsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.DefDecisionsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.BlockSumsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.Phase2MeshTaskArgBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, m_ActiveDAGSelectedLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            graph.DeclareBuffer(passName, m_ActiveDAGMeshArgLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
            (!m_ActiveDeformedArenaLease.IsLive() ||
             graph.DeclareBuffer(passName, m_ActiveDeformedArenaLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true));
    }

    bool GPUClusterCuller::DeclarePhase2RetestPass(RenderGraph& graph,
                                                   std::string_view passName,
                                                   std::span<const RenderGraph::Resource> currentHiZResources,
                                                   RenderGraph::Resource failOpenHiZResource) const {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        return DeclarePhase2RetestTextures(graph, passName, currentHiZResources, failOpenHiZResource) &&
               DeclarePhase2RetestReads(graph, passName);
    }

    bool GPUClusterCuller::DeclarePhase2DrawReads(RenderGraph& graph, std::string_view passName) const {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        const SlotScratch& sc = m_SlotScratch[m_ActiveSlot];
        bool ok = M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectArgumentBuffer,
                                                      m_Phase2Batch.AcquireArgumentLease(m_ActiveSlot), RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, true);
        if (m_Phase2Batch.UsesHardwareCountBuffer()) {
            ok = ok && M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectCountBuffer,
                                                           m_Phase2Batch.AcquireCountLease(m_ActiveSlot), RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, true);
        }
        return ok &&
               graph.DeclareBuffer(passName, sc.Phase2MeshTaskArgBuffer.AcquireLease(),
                                   RHI::RHIAccess::ArgumentBuffer | RHI::RHIAccess::ShaderResourceRead,
                                   RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, m_Phase2Batch.AcquireInstanceLookupLease(m_ActiveSlot),
                                   RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::ShaderResourceRead) &&
               M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                   m_ActiveInstanceLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
               M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                   m_ActiveArenaLease,
                                                   RHI::RHIAccess::ShaderResourceRead | RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::IndexBuffer,
                                                   RenderGraph::Access::Read, true);
    }

    bool GPUClusterCuller::RecordPhase1Cull(RHI::RHICommandBuffer& commands) {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        auto* pool = m_DescriptorRing.GetActivePool();
        const SlotScratch& sc = m_SlotScratch[m_ActiveSlot];
        if (!pool || !sc.Phase1Space2Set || !sc.Phase1Space8Set) return false;

        for (const auto& lease : m_ActiveHistoryHiZLeases) commands.KeepAlive(lease);
        commands.KeepAlive(sc.Phase1MeshTaskArgBuffer.AcquireLease());
        commands.KeepAlive(m_ActiveDAGSelectedLease);
        commands.KeepAlive(m_ActiveDAGMeshArgLease);
        if (m_ActiveDeformedArenaLease.IsLive()) {
            commands.KeepAlive(m_ActiveDeformedArenaLease);
        }

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_ComputeLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, sc.Phase1Space2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, sc.Phase1Space8Set, nri::BindPoint::COMPUTE);

        ClusterPushConstants push{};
        push.Phase = 0u;
        push.MaxBlocks = m_Phase1MaxBlocks;
        push.MaxEmitBlocks = m_Phase1MaxEmitBlocks;
        push.ModeFlags = m_ActiveModeFlags;
        commands.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);

        RHI::RHIBarrierGroup uavBarrier;
        uavBarrier.AddGlobal({ RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                               RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader });

        commands.SetPipeline(m_EvalScanPSO);
        commands.Dispatch(m_Phase1MaxBlocks, 1u, 1u);
        commands.PipelineBarrier(uavBarrier);

        commands.SetPipeline(m_ScanBlocksPSO);
        commands.Dispatch(1u, 1u, 1u);
        commands.PipelineBarrier(uavBarrier);

        commands.SetPipeline(m_EmitPSO);
        commands.Dispatch(m_Phase1MaxEmitBlocks, 1u, 1u);
        commands.PipelineBarrier(uavBarrier);

        commands.SetPipeline(m_FinalizeMeshArgPSO);
        commands.Dispatch(1u, 1u, 1u);
        return commands.IsRecording();
    }

    bool GPUClusterCuller::RecordPhase2Retest(RHI::RHICommandBuffer& commands) {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        auto* pool = m_DescriptorRing.GetActivePool();
        const SlotScratch& sc = m_SlotScratch[m_ActiveSlot];
        if (!pool || !sc.Phase2Space2Set || !sc.Phase2Space8Set) return false;

        for (const auto& lease : m_ActiveCurrentHiZLeases) commands.KeepAlive(lease);
        commands.KeepAlive(sc.Phase2MeshTaskArgBuffer.AcquireLease());
        commands.KeepAlive(m_ActiveDAGSelectedLease);
        commands.KeepAlive(m_ActiveDAGMeshArgLease);
        if (m_ActiveDeformedArenaLease.IsLive()) {
            commands.KeepAlive(m_ActiveDeformedArenaLease);
        }

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_ComputeLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, sc.Phase2Space2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, sc.Phase2Space8Set, nri::BindPoint::COMPUTE);

        ClusterPushConstants push{};
        push.Phase = 1u;
        push.MaxBlocks = m_Phase2MaxBlocks;
        push.MaxEmitBlocks = m_Phase2MaxEmitBlocks;
        push.ModeFlags = m_ActiveModeFlags;
        commands.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);

        RHI::RHIBarrierGroup uavBarrier;
        uavBarrier.AddGlobal({ RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                               RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader });

        commands.SetPipeline(m_EvalScanPSO);
        commands.Dispatch(m_Phase2MaxBlocks, 1u, 1u);
        commands.PipelineBarrier(uavBarrier);

        commands.SetPipeline(m_ScanBlocksPSO);
        commands.Dispatch(1u, 1u, 1u);
        commands.PipelineBarrier(uavBarrier);

        commands.SetPipeline(m_EmitPSO);
        commands.Dispatch(m_Phase2MaxEmitBlocks, 1u, 1u);
        commands.PipelineBarrier(uavBarrier);

        commands.SetPipeline(m_FinalizeMeshArgPSO);
        commands.Dispatch(1u, 1u, 1u);
        return commands.IsRecording();
    }

    bool GPUClusterCuller::BindPhase1LookupStream(RHI::RHICommandBuffer& commands, uint32_t streamSlot) const {
        if (!m_Prepared) return false;
        const auto* lkp = m_Phase1Batch.GetInstanceLookupBuffer(m_ActiveSlot);
        if (!lkp || !lkp->IsValid() || !commands.KeepAlive(lkp->AcquireLease())) return false;
        commands.SetVertexBuffer(static_cast<uint16_t>(streamSlot), lkp->GetNative(), 0ull, sizeof(uint32_t));
        return true;
    }

    bool GPUClusterCuller::RecordPhase1DrawIndexed(RHI::RHICommandBuffer& commands) const {
        if (!m_Prepared) return false;
        return m_Phase1Batch.RecordDrawIndexed(commands, m_ActiveSlot, m_Desc.MaxDrawCount, 0ull, 0ull);
    }

    bool GPUClusterCuller::RecordCurrentMaxHiZ(RHI::RHICommandBuffer& commands,
                                               RenderGraph& graph,
                                               RHI::RHITexture* phase1Depth,
                                               ConservativeHiZPyramid& pyramid,
                                               uint32_t& dispatchCount,
                                               std::string_view passPrefix,
                                               Passes::PassRecorder* recorder) {
        if (!m_HiZPass || !m_HiZPass->IsInitialized() || !phase1Depth || !pyramid.IsValid()) return false;
        const auto ptrs = pyramid.GetCurrentLevelPtrs();
        return m_HiZPass->RecordPyramid(commands, graph, phase1Depth, ptrs,
                                        Passes::HiZReductionMode::MaxFarthest, passPrefix, dispatchCount, recorder);
    }

    bool GPUClusterCuller::RecordMinHiZ(RHI::RHICommandBuffer& commands,
                                        RenderGraph& graph,
                                        RHI::RHITexture* depthSource,
                                        std::span<RHI::RHITexture* const> levels,
                                        uint32_t& dispatchCount,
                                        std::string_view passPrefix,
                                        Passes::PassRecorder* recorder) {
        if (!m_HiZPass || !m_HiZPass->IsInitialized() || !depthSource || levels.empty()) return false;
        return m_HiZPass->RecordPyramid(commands, graph, depthSource, levels,
                                        Passes::HiZReductionMode::MinNearest, passPrefix, dispatchCount, recorder);
    }

    bool GPUClusterCuller::BindPhase2LookupStream(RHI::RHICommandBuffer& commands, uint32_t streamSlot) const {
        if (!m_Prepared) return false;
        const auto* lkp = m_Phase2Batch.GetInstanceLookupBuffer(m_ActiveSlot);
        if (!lkp || !lkp->IsValid() || !commands.KeepAlive(lkp->AcquireLease())) return false;
        commands.SetVertexBuffer(static_cast<uint16_t>(streamSlot), lkp->GetNative(), 0ull, sizeof(uint32_t));
        return true;
    }

    bool GPUClusterCuller::RecordPhase2DrawIndexed(RHI::RHICommandBuffer& commands) const {
        if (!m_Prepared) return false;
        return m_Phase2Batch.RecordDrawIndexed(commands, m_ActiveSlot, m_Desc.MaxDrawCount, 0ull, 0ull);
    }

    void GPUClusterCuller::StampCompletion(RHI::RHICompletionToken token) {
        m_DescriptorRing.StampActiveCompletion(token);
        if (m_HiZPass) m_HiZPass->StampCompletion(token);
        m_Prepared = false;
    }

    const RHI::RHIBuffer* GPUClusterCuller::GetActivePhase1MeshTaskArgBuffer() const {
        return m_ActiveSlot < m_SlotScratch.size() ? &m_SlotScratch[m_ActiveSlot].Phase1MeshTaskArgBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterCuller::GetActivePhase2MeshTaskArgBuffer() const {
        return m_ActiveSlot < m_SlotScratch.size() ? &m_SlotScratch[m_ActiveSlot].Phase2MeshTaskArgBuffer : nullptr;
    }

    GPUClusterConeCPUStats GPUClusterCuller::EvaluateConeReferenceCPU(
        std::span<const GPUInstanceData> instances,
        std::span<const GPUMeshletDescriptor* const> meshletTablesByInstance,
        std::span<const GPUClusterCandidate> candidates,
        const GPUClusterCullPrepParams& params) {
        GPUClusterConeCPUStats stats{};
        const glm::mat4 curVP = params.ProjMatrixZO * params.ViewMatrix;
        const bool isPersp = std::abs(params.ProjMatrixZO[2][3]) > 0.5f;

        for (const auto& cand : candidates) {
            if (cand.InstanceIndex >= instances.size()) continue;
            const auto& inst = instances[cand.InstanceIndex];
            const uint32_t flags = inst.MaterialAndFlags.z;
            const uint32_t bucket = inst.MaterialAndFlags.w;
            if ((flags & params.RequiredFlags) != params.RequiredFlags) continue;
            if ((flags & params.ExcludedFlags) != 0u) continue;
            if (params.BucketFilter != kGPUPipelineBucketWildcard && bucket != params.BucketFilter) continue;

            const bool candHasMeshlet = (cand.MeshletIndex != 0xFFFFFFFFu) &&
                                        ((flags & kGPUInstanceFlagHasMeshlets) != 0u) &&
                                        (cand.MeshletIndex < inst.ClusterAndReserved.x) &&
                                        (cand.InstanceIndex < meshletTablesByInstance.size()) &&
                                        (meshletTablesByInstance[cand.InstanceIndex] != nullptr);
            if (cand.MeshletIndex != 0xFFFFFFFFu && !candHasMeshlet) continue;

            ++stats.TotalEvaluated;
            glm::vec3 bMin(inst.LocalBoundsMinAndScale);
            glm::vec3 bMax(inst.LocalBoundsMaxAndPad);
            const GPUMeshletDescriptor* ml = nullptr;
            if (candHasMeshlet) {
                ml = &meshletTablesByInstance[cand.InstanceIndex][cand.MeshletIndex];
                const glm::vec3 c(ml->BoundingSphere);
                const float r = ml->BoundingSphere.w;
                bMin = c - glm::vec3(r);
                bMax = c + glm::vec3(r);
            }
            const float minAxisScale = std::max(1e-4f, std::min({
                glm::length(glm::vec3(inst.WorldCol0)),
                glm::length(glm::vec3(inst.WorldCol1)),
                glm::length(glm::vec3(inst.WorldCol2))
            }));
            const float localWpoMargin = std::max(0.0f, inst.LocalBoundsMaxAndPad.w) / minAxisScale;
            if (localWpoMargin > 0.0f) {
                bMin -= glm::vec3(localWpoMargin);
                bMax += glm::vec3(localWpoMargin);
            }

            const glm::mat4 model = ReconstructMat4(inst.WorldCol0, inst.WorldCol1, inst.WorldCol2, inst.WorldCol3);
            if ((params.ModeFlags & kGPUClusterCullEnableFrustum) != 0u && !CPUFrustumTestAABB(curVP, model, bMin, bMax)) {
                ++stats.FrustumRejected;
                continue;
            }

            bool coneCulled = false;
            const bool hasWPO = ((flags & kGPUInstanceFlagHasWPO) != 0u) || (inst.LocalBoundsMaxAndPad.w > 0.0f);
            if (!hasWPO && ml && (params.ModeFlags & kGPUClusterCullEnableNormalCone) != 0u) {
                const uint32_t cullMode = (inst.MaterialAndFlags.y >> 24u) & 0xFFu;
                const uint32_t mFlags = ExtractMeshletFlags(*ml);
                const float cutoff = ml->ConeApexAndCutoff.w;
                const glm::vec3 localAxis(ml->ConeAxisAndFlags);
                if ((flags & kGPUInstanceFlagTwoSided) == 0u && cullMode == 0u &&
                    (mFlags & kGPUMeshletFlagConeCullable) != 0u &&
                    cutoff < 0.999f && glm::length(localAxis) >= 0.5f) {
                    const glm::vec3 c0(inst.WorldCol0);
                    const glm::vec3 c1(inst.WorldCol1);
                    const glm::vec3 c2(inst.WorldCol2);
                    const float s0 = glm::length(c0);
                    const float s1 = glm::length(c1);
                    const float s2 = glm::length(c2);
                    const float sMin = std::min(s0, std::min(s1, s2));
                    const float sMax = std::max(s0, std::max(s1, s2));
                    const float det = glm::dot(c0, glm::cross(c1, c2));
                    const bool transformSafe = (sMin > 1e-6f) && (det > 1e-12f) && (sMax <= sMin * 1.001f) &&
                                               (std::abs(glm::dot(c0, c1)) <= 1e-3f * s0 * s1) &&
                                               (std::abs(glm::dot(c1, c2)) <= 1e-3f * s1 * s2) &&
                                               (std::abs(glm::dot(c2, c0)) <= 1e-3f * s2 * s0);
                    if (transformSafe) {
                        const glm::vec3 worldCenter = glm::vec3(model * glm::vec4(glm::vec3(ml->BoundingSphere), 1.0f));
                        const float worldRadius = std::max(ml->BoundingSphere.w * s0, 0.0f);
                        const glm::vec3 viewPos = glm::vec3(params.ViewMatrix * glm::vec4(worldCenter, 1.0f));
                        const float depth = -viewPos.z;
                        const float safeNear = std::max(params.NearClip, 0.001f);
                        if ((depth - worldRadius) > safeNear * 1.05f &&
                            glm::length(worldCenter - params.CameraPosition) > worldRadius * 1.05f) {
                            const glm::vec3 worldAxis = glm::normalize(c0 * localAxis.x + c1 * localAxis.y + c2 * localAxis.z);
                            if (isPersp) {
                                const glm::vec3 worldApex = glm::vec3(model * glm::vec4(glm::vec3(ml->ConeApexAndCutoff), 1.0f));
                                const glm::vec3 viewVec = worldApex - params.CameraPosition;
                                const float dist = glm::length(viewVec);
                                if (dist > 1e-4f) {
                                    coneCulled = glm::dot(viewVec, worldAxis) >= (cutoff + params.ConeEps) * dist;
                                }
                            } else {
                                const glm::vec3 worldFwd = glm::normalize(-glm::vec3(params.ViewMatrix[0][2], params.ViewMatrix[1][2], params.ViewMatrix[2][2]));
                                coneCulled = glm::dot(worldFwd, worldAxis) >= (cutoff + params.ConeEps);
                            }
                        }
                    }
                }
            }

            if (coneCulled) {
                ++stats.ConeRejected;
                continue;
            }

            ++stats.VisibleCount;
            stats.EmittedInstanceIndices.push_back(cand.InstanceIndex);
            stats.EmittedMeshletIndices.push_back(cand.MeshletIndex);
        }
        return stats;
    }

} // namespace Kite
