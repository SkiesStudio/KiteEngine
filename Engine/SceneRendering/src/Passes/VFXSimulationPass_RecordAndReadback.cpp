#include "VFXSimulationPassInternal.hpp"

namespace Kite::Passes {
    using namespace Kite::RHI;
    using namespace Kite::Passes::Detail;


    VFXGpuPoolRenderView VFXSimulationPass::GetEmitterRenderView(uint64_t poolKey) const {
        VFXGpuPoolRenderView view{};
        const auto it = m_Pools.find(poolKey);
        if (it == m_Pools.end()) {
            return view;
        }
        view.RenderParticlesBuffer = &it->second.RenderParticlesBuffer;
        view.AliveIndicesBuffer = &it->second.AliveABuffer;
        view.IndirectArgsBuffer = &it->second.IndirectArgsBuffer;
        view.CountersBuffer = &it->second.CountersBuffer;
        if (it->second.IsRibbon) {
            view.RibbonNodesBuffer = &it->second.RibbonNodesBuffer;
            view.RibbonIndicesBuffer = &it->second.RibbonIndicesBuffer;
            view.IsRibbon = true;
        }
        view.PoolCapacity = it->second.Capacity;
        view.LastSimulatedLogicalTickID = it->second.LastSimulatedLogicalTickID;
        return view;
    }

    RenderPassResult VFXSimulationPass::Configure(const RenderPassContext& context) {
        if (!m_Initialized) {
            return RenderPassResult::Failed("VFXSimulation: uninitialized");
        }
        if (!m_PendingInputs.Enabled || m_PreparedSteps.empty()) {
            return {RenderPassStatus::Disabled, "VFXSimulation: no GPU emitters"};
        }
        if (!context.Capabilities.Compute) {
            return RenderPassResult::Failed("VFXSimulation: compute queue capability required");
        }
        const bool anyWork = std::any_of(m_PreparedSteps.begin(), m_PreparedSteps.end(), [](const PreparedStep& s) {
            return s.NeedsInit || s.NeedsSimulate;
        });
        if (!anyWork) {
            return {RenderPassStatus::Disabled, "VFXSimulation: LogicalTickID already simulated"};
        }
        return {};
    }

    void VFXSimulationPass::Declare(RenderGraph& graph) {
        if (!m_PendingInputs.Enabled || m_PreparedSteps.empty()) return;
        const bool anyWork = std::any_of(m_PreparedSteps.begin(), m_PreparedSteps.end(), [](const PreparedStep& s) {
            return s.NeedsInit || s.NeedsSimulate;
        });
        if (!anyWork) return;

        const auto& slot = m_Slots[m_ActiveSlot];
        const bool doLutUpload = slot.CurveLutNeedsUpload &&
                                 slot.CurveLutTexture.IsValid() &&
                                 slot.CurveLutStagingBuffer.IsValid() &&
                                 slot.CurveLutUsedRows > 0u;
        const bool hasBoundPrevDepth =
            slot.BoundPrevDepthTexture && slot.BoundPrevDepthTexture->IsValid();
        const bool doDummyDepthUpload = !hasBoundPrevDepth &&
                                        !m_DummyDepthUploaded &&
                                        m_DummyDepthTexture.IsValid() &&
                                        m_DummyDepthStaging.IsValid();
        RenderGraph::Resource lutRes = UINT32_MAX;
        if (slot.CurveLutTexture.IsValid()) {
            lutRes = graph.Import("VFXCurveLutAtlas", slot.CurveLutTexture.GetNative(), !doLutUpload);
        } else if (auto whiteTex = RHIMaterial::GetDefaultWhiteTexture(); whiteTex && whiteTex->IsValid()) {
            lutRes = graph.Import("VFXCurveLutDefaultWhite", whiteTex->GetNative(), true);
        }
        if (doLutUpload && lutRes != UINT32_MAX) {
            graph.AddPass("VFXCurveLutUpload", RenderGraph::PassQueue::AsyncCompute, {
                { lutRes, RHIResourceLayout::CopyDest, RenderGraph::Access::Write, RenderGraph::Load::None, RenderGraph::Store::Preserve }
            });
            (void)graph.DeclareBuffer("VFXCurveLutUpload", slot.CurveLutStagingBuffer.AcquireLease(),
                                      RHIAccess::CopySource, RenderGraph::Access::Read, true);
        }

        RenderGraph::Resource depthRes = UINT32_MAX;
        if (hasBoundPrevDepth) {
            depthRes = graph.Import("VFXPrevSceneDepth", slot.BoundPrevDepthTexture->GetNative(), true);
        } else if (m_DummyDepthTexture.IsValid()) {
            depthRes = graph.Import("VFXDummyDepth", m_DummyDepthTexture.GetNative(), !doDummyDepthUpload);
            if (doDummyDepthUpload && depthRes != UINT32_MAX) {
                graph.AddPass("VFXDummyDepthUpload", RenderGraph::PassQueue::AsyncCompute, {
                    { depthRes, RHIResourceLayout::CopyDest, RenderGraph::Access::Write, RenderGraph::Load::None, RenderGraph::Store::Preserve }
                });
                (void)graph.DeclareBuffer("VFXDummyDepthUpload", m_DummyDepthStaging.AcquireLease(),
                                          RHIAccess::CopySource, RenderGraph::Access::Read, true);
            }
        }

        std::vector<RenderGraph::Use> simTexUses;
        std::vector<const nri::Texture*> seenSimTextures;
        auto pushSimTexOnce = [&](RenderGraph::Resource res, const nri::Texture* nativeTex) {
            if (res == UINT32_MAX || !nativeTex) return;
            if (std::find(seenSimTextures.begin(), seenSimTextures.end(), nativeTex) != seenSimTextures.end()) {
                return;
            }
            seenSimTextures.push_back(nativeTex);
            simTexUses.push_back({ res, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read,
                                   RenderGraph::Load::None, RenderGraph::Store::Preserve });
        };
        if (slot.CurveLutTexture.IsValid()) {
            pushSimTexOnce(lutRes, slot.CurveLutTexture.GetNative());
        } else if (auto whiteTex = RHIMaterial::GetDefaultWhiteTexture(); whiteTex && whiteTex->IsValid()) {
            pushSimTexOnce(lutRes, whiteTex->GetNative());
        }
        if (hasBoundPrevDepth) {
            pushSimTexOnce(depthRes, slot.BoundPrevDepthTexture->GetNative());
        } else if (m_DummyDepthTexture.IsValid()) {
            pushSimTexOnce(depthRes, m_DummyDepthTexture.GetNative());
        }
        for (size_t bIdx = 0u; bIdx < m_FrameBridgeBindings.size(); ++bIdx) {
            const RHITexture* vfTex = m_FrameBridgeBindings[bIdx].VectorFieldTexture;
            if (!vfTex || !vfTex->IsValid()) continue;
            nri::Texture* nativeVf = vfTex->GetNative();
            if (!nativeVf ||
                std::find(seenSimTextures.begin(), seenSimTextures.end(), nativeVf) != seenSimTextures.end()) {
                continue;
            }
            const std::string vfName = (bIdx == 0u)
                ? std::string("VFXDummyVectorField3D")
                : ("VFXVectorField3D_" + std::to_string(bIdx));
            const RenderGraph::Resource vfRes = graph.Import(vfName, nativeVf, true);
            pushSimTexOnce(vfRes, nativeVf);
        }
        std::vector<std::string> deps;
        if (doLutUpload) deps.emplace_back("VFXCurveLutUpload");
        if (doDummyDepthUpload) deps.emplace_back("VFXDummyDepthUpload");
        graph.AddPass(GetName(), RenderGraph::PassQueue::AsyncCompute, std::move(simTexUses), std::move(deps));
        (void)graph.DeclareRead(GetName(), slot.ParamsCBVBuffer.GetCBV());
        (void)graph.DeclareRead(GetName(), slot.WindCB.GetCBV());
        (void)graph.DeclareRead(GetName(), slot.FrameSimCB.GetCBV());

        bool hasAsyncReadback = false;
        bool anyRibbonStep = false;
        for (size_t i = 0u; i < m_PreparedSteps.size(); ++i) {
            const auto& step = m_PreparedSteps[i];
            if (!step.NeedsInit && !step.NeedsSimulate) continue;
            auto it = m_Pools.find(step.PoolKey);
            if (it == m_Pools.end()) continue;
            auto& pool = it->second;

            if (slot.AsyncCountersReadbackBuffer.IsValid() && i < slot.AsyncReadbackCapacityCount) {
                hasAsyncReadback = true;
            }
            (void)graph.DeclareBuffer(GetName(), pool.StateBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true, "State");
            (void)graph.DeclareBuffer(GetName(), pool.FreeStackBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true, "FreeStack");
            (void)graph.DeclareBuffer(GetName(), pool.FreeCountBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true, "FreeCount");
            (void)graph.DeclareBuffer(GetName(), pool.AliveABuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true, "AliveA");
            (void)graph.DeclareBuffer(GetName(), pool.AliveBBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true, "AliveB");
            (void)graph.DeclareBuffer(GetName(), pool.CountersBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true, "Counters");
            (void)graph.DeclareBuffer(GetName(), pool.RenderParticlesBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true, "RenderParticles");
            (void)graph.DeclareBuffer(GetName(), pool.IndirectArgsBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true, "IndirectArgs");
            (void)graph.DeclareBuffer(GetName(), pool.SimDispatchArgsBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage | RHIAccess::ArgumentBuffer, RenderGraph::Access::ReadWrite, true, "SimDispatchArgs");
            if (step.IsRibbon && pool.IsRibbon) {
                anyRibbonStep = true;
                (void)graph.DeclareBuffer(GetName(), pool.RibbonTrailHeadersBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true, "RibbonHeaders");
                (void)graph.DeclareBuffer(GetName(), pool.RibbonSamplesBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true, "RibbonSamples");
                (void)graph.DeclareBuffer(GetName(), pool.RibbonNodesBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true, "RibbonNodes");
                (void)graph.DeclareBuffer(GetName(), pool.RibbonIndicesBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true, "RibbonIndices");
                (void)graph.DeclareBuffer(GetName(), pool.RibbonCountersBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true, "RibbonCounters");
            }
        }
        if (anyRibbonStep && slot.RibbonParamsCBVBuffer.IsValid()) {
            (void)graph.DeclareRead(GetName(), slot.RibbonParamsCBVBuffer.GetCBV());
        }

        if (slot.BridgeSpawnBuffer.IsValid()) {
            (void)graph.DeclareBuffer(GetName(), slot.BridgeSpawnBuffer.AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "BridgeSpawns");
        } else if (m_DummyBridgeBuffer.IsValid()) {
            (void)graph.DeclareBuffer(GetName(), m_DummyBridgeBuffer.AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "DummyBridge");
        }
        if (slot.ForceFieldsBuffer.IsValid()) {
            (void)graph.DeclareBuffer(GetName(), slot.ForceFieldsBuffer.AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "ForceFields");
        } else if (m_DummyForceFieldBuffer.IsValid()) {
            (void)graph.DeclareBuffer(GetName(), m_DummyForceFieldBuffer.AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "DummyForceFields");
        }
        if (slot.CollidersBuffer.IsValid()) {
            (void)graph.DeclareBuffer(GetName(), slot.CollidersBuffer.AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "Colliders");
        } else if (m_DummyColliderBuffer.IsValid()) {
            (void)graph.DeclareBuffer(GetName(), m_DummyColliderBuffer.AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "DummyColliders");
        }
        const RHIBuffer& prevEvBuf = (m_EventRingParity == 0u) ? m_EventRingA : m_EventRingB;
        const RHIBuffer& nextEvBuf = (m_EventRingParity == 0u) ? m_EventRingB : m_EventRingA;
        if (prevEvBuf.IsValid()) {
            (void)graph.DeclareBuffer(GetName(), prevEvBuf.AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "PrevEventRing");
        } else if (m_DummyEventRingBuffer.IsValid()) {
            (void)graph.DeclareBuffer(GetName(), m_DummyEventRingBuffer.AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "DummyEventRing");
        }
        if (m_CurrEventRing.IsValid()) {
            (void)graph.DeclareBuffer(GetName(), m_CurrEventRing.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true, "CurrEventRing");
        }
        if (nextEvBuf.IsValid()) {
            (void)graph.DeclareBuffer(GetName(), nextEvBuf.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true, "NextEventRing");
        }
        if (m_EventCounters.IsValid()) {
            (void)graph.DeclareBuffer(GetName(), m_EventCounters.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true, "EventCounters");
        }
        std::vector<RHIResourceHandle> seenReadBuffers;
        auto declareReadBufferOnce = [&](const RHIResourceLease& lease, const char* label) {
            if (!lease.IsLive()) return;
            const RHIResourceHandle handle = lease.GetHandle();
            if (!handle ||
                std::find(seenReadBuffers.begin(), seenReadBuffers.end(), handle) != seenReadBuffers.end()) {
                return;
            }
            seenReadBuffers.push_back(handle);
            (void)graph.DeclareBuffer(GetName(), lease, RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, label);
        };
        if (m_DummyMeshAliasBuffer.IsValid()) {
            declareReadBufferOnce(m_DummyMeshAliasBuffer.AcquireLease(), "DummyMeshAlias");
        }
        if (m_DummyMeshVertexBuffer.IsValid()) {
            declareReadBufferOnce(m_DummyMeshVertexBuffer.AcquireLease(), "DummyMeshVert");
        }
        if (m_DummySkeletalVertexBuffer.IsValid()) {
            declareReadBufferOnce(m_DummySkeletalVertexBuffer.AcquireLease(), "DummySkelVert");
        }
        if (m_DummySkinPaletteBuffer.IsValid()) {
            declareReadBufferOnce(m_DummySkinPaletteBuffer.AcquireLease(), "DummySkinPal");
        }
        if (m_DummyMorphDeltaBuffer.IsValid()) {
            declareReadBufferOnce(m_DummyMorphDeltaBuffer.AcquireLease(), "DummyMorphDelta");
        }
        if (m_DummyMorphWeightBuffer.IsValid()) {
            declareReadBufferOnce(m_DummyMorphWeightBuffer.AcquireLease(), "DummyMorphWt");
        }
        for (const auto& b : m_FrameBridgeBindings) {
            if (b.MeshAliasBuffer && b.MeshAliasBuffer->IsValid()) {
                declareReadBufferOnce(b.MeshAliasBuffer->AcquireLease(), "MeshSurfaceAlias");
            }
            if (b.MeshVertexBuffer && b.MeshVertexBuffer->IsValid()) {
                declareReadBufferOnce(b.MeshVertexBuffer->AcquireLease(), "MeshSurfaceVert");
            }
            if (b.SkeletalVertexLease.IsLive()) {
                declareReadBufferOnce(b.SkeletalVertexLease, "SkelSourceVert");
            }
        }
        for (const auto& skLease : m_BoundSkinningLeases) {
            if (skLease.IsLive()) {
                declareReadBufferOnce(skLease, "SkelSkinningBuf");
            }
        }

        if (hasAsyncReadback) {
            graph.AddPass("VFXSimReadback", RenderGraph::PassQueue::AsyncCompute, {});
            (void)graph.DeclareBuffer("VFXSimReadback", slot.AsyncCountersReadbackBuffer.AcquireLease(),
                                      RHIAccess::CopyDest, RenderGraph::Access::Write, false);
            for (size_t i = 0u; i < m_PreparedSteps.size() && i < slot.AsyncReadbackCapacityCount; ++i) {
                const auto& step = m_PreparedSteps[i];
                if (!step.NeedsInit && !step.NeedsSimulate) continue;
                auto it = m_Pools.find(step.PoolKey);
                if (it == m_Pools.end()) continue;
                (void)graph.DeclareBuffer("VFXSimReadback", it->second.CountersBuffer.AcquireLease(),
                                          RHIAccess::CopySource, RenderGraph::Access::Read, true);
            }
        }
    }

    RenderPassResult VFXSimulationPass::Prepare(const RenderPassContext& context) {
        (void)context;
        return {};
    }

    void VFXSimulationPass::DispatchGlobalComputeBarrier(RHICommandBuffer& commands) const {
        RHIBarrierGroup barrier;
        barrier.AddGlobal(
            RHIAccess::ShaderResourceStorage,
            RHIAccess::ShaderResourceStorage,
            RHIPipelineStage::ComputeShader,
            RHIPipelineStage::ComputeShader);
        commands.PipelineBarrier(barrier);
    }

    RenderPassResult VFXSimulationPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !context.Commands->IsRecording()) {
            return RenderPassResult::Failed("VFXSimulation: invalid command buffer");
        }
        m_Recorder.Reset(&context);
        auto& slot = m_Slots[m_ActiveSlot];
        if (slot.CurveLutNeedsUpload &&
            slot.CurveLutTexture.IsValid() &&
            slot.CurveLutStagingBuffer.IsValid() &&
            slot.CurveLutUsedRows > 0u) {
            if (!m_Recorder.BeginPass("VFXCurveLutUpload")) {
                return RenderPassResult::Failed("VFXCurveLutUpload: BeginPass failed");
            }
            auto& upCmd = m_Recorder.Commands();
            nri::TextureRegionDesc region{};
            region.mipOffset = 0u;
            region.layerOffset = 0u;
            region.width = static_cast<nri::Dim_t>(slot.CurveLutWidth);
            region.height = static_cast<nri::Dim_t>(slot.CurveLutUsedRows);
            region.depth = 1u;
            region.planes = nri::PlaneBits::ALL;

            const uint32_t rawPitch = slot.CurveLutWidth * 8u;
            const uint32_t alignedPitch = (rawPitch + 511u) & ~511u;
            nri::TextureDataLayoutDesc dataLayout{};
            dataLayout.offset = 0ull;
            dataLayout.rowPitch = alignedPitch;
            dataLayout.slicePitch = alignedPitch * slot.CurveLutUsedRows;
            upCmd.UploadBufferToTexture(*slot.CurveLutTexture.GetNative(), region,
                                        *slot.CurveLutStagingBuffer.GetNative(), dataLayout);
            slot.CurveLutNeedsUpload = false;
        }
        const bool hasBoundPrevDepth =
            slot.BoundPrevDepthTexture && slot.BoundPrevDepthTexture->IsValid();
        if (!hasBoundPrevDepth && !m_DummyDepthUploaded &&
            m_DummyDepthTexture.IsValid() && m_DummyDepthStaging.IsValid()) {
            if (!m_Recorder.BeginPass("VFXDummyDepthUpload")) {
                return RenderPassResult::Failed("VFXDummyDepthUpload: BeginPass failed");
            }
            auto& upCmd = m_Recorder.Commands();
            nri::TextureRegionDesc region{};
            region.width = 1u;
            region.height = 1u;
            region.depth = 1u;
            region.planes = nri::PlaneBits::ALL;
            nri::TextureDataLayoutDesc dataLayout{};
            dataLayout.rowPitch = 512u;
            dataLayout.slicePitch = 512u;
            upCmd.UploadBufferToTexture(*m_DummyDepthTexture.GetNative(), region,
                                        *m_DummyDepthStaging.GetNative(), dataLayout);
            m_DummyDepthUploaded = true;
        }

        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VFXSimulation: BeginPass failed");
        }

        m_LastFrameBarrierCount = 0u;
        m_LastFrameDispatchCount = 0u;

        auto& cmd = m_Recorder.Commands();
        slot.DescriptorPool.Bind(cmd.GetNative());

        struct ActiveEntry {
            size_t StepIndex = 0u;
            const PreparedStep* Step = nullptr;
            GpuPool* Pool = nullptr;
            nri::Pipeline* UpdatePipe = nullptr;
            nri::Pipeline* SpawnPipe = nullptr;
            bool HasSpawns = false;
        };
        std::vector<ActiveEntry> activeEntries;
        activeEntries.reserve(m_PreparedSteps.size());

        bool anyInit = false;
        bool anySim = false;
        bool anySpawn = false;
        bool anyRibbonInit = false;
        bool anyRibbonWork = false;
        uint32_t maxPrewarmTicks = 0u;

        for (size_t i = 0u; i < m_PreparedSteps.size(); ++i) {
            const auto& step = m_PreparedSteps[i];
            if (!step.NeedsInit && !step.NeedsSimulate) continue;
            auto it = m_Pools.find(step.PoolKey);
            if (it == m_Pools.end() ||
                i >= slot.WriteArgsUavSets.size() || !slot.WriteArgsUavSets[i] ||
                i >= slot.IndirectUavSets.size() || !slot.IndirectUavSets[i]) {
                return RenderPassResult::Failed("VFXSimulation: missing pool or UAV descriptor set");
            }
            GpuPool& pool = it->second;
            if (step.IsRibbon && pool.IsRibbon &&
                (i >= slot.RibbonUavSets.size() || !slot.RibbonUavSets[i])) {
                return RenderPassResult::Failed("VFXSimulation: missing ribbon UAV descriptor set");
            }

            nri::Pipeline* updatePipe = m_UpdateAndCompactPipeline;
            nri::Pipeline* spawnPipe = m_SpawnPipeline;
            if (step.CustomShaderKey != 0ull) {
                const auto cIt = m_CustomGenerations.find(step.CustomShaderKey);
                if (cIt != m_CustomGenerations.end() && cIt->second &&
                    cIt->second->DeviceEpoch == m_DeviceEpoch &&
                    cIt->second->UsesCustomShader &&
                    cIt->second->UpdateAndCompactPipeline &&
                    cIt->second->SpawnPipeline) {
                    updatePipe = cIt->second->UpdateAndCompactPipeline;
                    spawnPipe = cIt->second->SpawnPipeline;
                }
            }

            const bool hasSpawns = step.NeedsSimulate &&
                                   (step.PendingRateSpawns + step.BridgeSpawnCount > 0u || step.ListensToEventRing);
            anyInit = anyInit || step.NeedsInit;
            anySim = anySim || step.NeedsSimulate;
            anySpawn = anySpawn || hasSpawns;
            if (step.IsRibbon && pool.IsRibbon) {
                anyRibbonWork = true;
                if (step.NeedsInit || !pool.RibbonInitialized) {
                    anyRibbonInit = true;
                }
            }
            if (step.PrewarmTickCount > maxPrewarmTicks) {
                maxPrewarmTicks = step.PrewarmTickCount;
            }

            activeEntries.push_back(ActiveEntry{i, &step, &pool, updatePipe, spawnPipe, hasSpawns});
        }

        auto bindWriteArgsLayout = [&]() -> bool {
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_LayoutWriteArgs);
            if (slot.WriteArgsBridgeSet && !m_Recorder.BindDescriptor(1u, slot.WriteArgsBridgeSet, nri::BindPoint::COMPUTE)) {
                return false;
            }
            if (slot.SkinningSet && !m_Recorder.BindDescriptor(2u, slot.SkinningSet, nri::BindPoint::COMPUTE)) {
                return false;
            }
            return true;
        };
        auto bindIndirectLayout = [&]() -> bool {
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_LayoutIndirectDispatch);
            if (slot.IndirectBridgeSet && !m_Recorder.BindDescriptor(1u, slot.IndirectBridgeSet, nri::BindPoint::COMPUTE)) {
                return false;
            }
            if (slot.SkinningSet && !m_Recorder.BindDescriptor(2u, slot.SkinningSet, nri::BindPoint::COMPUTE)) {
                return false;
            }
            return true;
        };

        auto runSimWaveSequence = [&](const auto& includeFn, const auto& hasSpawnsFn, const auto& cbOffsetFn, bool stampLogicalTick) -> RenderPassResult {
            bool seqAnySim = false;
            bool seqAnySpawn = false;
            bool seqAnyEventRing = false;
            const ActiveEntry* firstSimEntry = nullptr;
            for (const auto& entry : activeEntries) {
                if (!includeFn(entry)) continue;
                if (!firstSimEntry) firstSimEntry = &entry;
                seqAnySim = true;
                if (hasSpawnsFn(entry)) seqAnySpawn = true;
                if (entry.Step->UsesEventRing || entry.Step->ListensToEventRing) seqAnyEventRing = true;
            }
            if (!seqAnySim) return {};

            // Wave 1: PrepareEventRingCS (if active, zero extra barriers) + PrepareTickCS
            if (!bindWriteArgsLayout()) {
                return RenderPassResult::Failed("VFXSimulation: failed to bind WriteArgs bridge set (prepare)");
            }
            if (stampLogicalTick && seqAnyEventRing && m_PrepareEventRingPipeline && firstSimEntry) {
                cmd.SetPipeline(m_PrepareEventRingPipeline);
                cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), cbOffsetFn(*firstSimEntry), nri::BindPoint::COMPUTE);
                cmd.SetRootDescriptor(1u, slot.WindCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
                if (!m_Recorder.BindDescriptor(0u, slot.WriteArgsUavSets[firstSimEntry->StepIndex], nri::BindPoint::COMPUTE)) {
                    return RenderPassResult::Failed("VFXSimulation: failed to bind WriteArgs UAV set (event ring)");
                }
                cmd.Dispatch(1u, 1u, 1u);
                ++m_LastFrameDispatchCount;
                if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
                m_EventRingInitialized = true;
            }
            cmd.SetPipeline(m_PrepareTickPipeline);
            for (const auto& entry : activeEntries) {
                if (!includeFn(entry)) continue;
                cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), cbOffsetFn(entry), nri::BindPoint::COMPUTE);
                cmd.SetRootDescriptor(1u, slot.WindCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
                if (!m_Recorder.BindDescriptor(0u, slot.WriteArgsUavSets[entry.StepIndex], nri::BindPoint::COMPUTE)) {
                    return RenderPassResult::Failed("VFXSimulation: failed to bind WriteArgs UAV set (prepare)");
                }
                cmd.Dispatch(1u, 1u, 1u);
                ++m_LastFrameDispatchCount;
                if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
            }

            // Barrier 1: Global compute UAV->UAV + batch transition SimDispatchArgsBuffer -> ArgumentBuffer
            {
                RHIBarrierGroup b1;
                b1.AddGlobal(RHIAccess::ShaderResourceStorage, RHIAccess::ShaderResourceStorage,
                             RHIPipelineStage::ComputeShader, RHIPipelineStage::ComputeShader);
                for (const auto& entry : activeEntries) {
                    if (!includeFn(entry)) continue;
                    b1.AddBuffer(entry.Pool->SimDispatchArgsBuffer.GetNative(),
                                 RHIAccess::ShaderResourceStorage, RHIAccess::ArgumentBuffer,
                                 RHIPipelineStage::ComputeShader, RHIPipelineStage::Indirect);
                }
                cmd.PipelineBarrier(b1);
                ++m_LastFrameBarrierCount;
            }

            // Wave 2: UpdateAndCompactCS via DispatchIndirect on live prevAlive count
            if (!bindIndirectLayout()) {
                return RenderPassResult::Failed("VFXSimulation: failed to bind IndirectDispatch bridge set (update)");
            }
            nri::DescriptorSet* currentSpace2Set = slot.IndirectBridgeSet;
            for (const auto& entry : activeEntries) {
                if (!includeFn(entry)) continue;
                nri::DescriptorSet* wantSpace2Set =
                    (entry.Step->BridgeSlotIndex < slot.IndirectBridgeSets.size() &&
                     slot.IndirectBridgeSets[entry.Step->BridgeSlotIndex])
                        ? slot.IndirectBridgeSets[entry.Step->BridgeSlotIndex]
                        : slot.IndirectBridgeSet;
                if (wantSpace2Set && wantSpace2Set != currentSpace2Set) {
                    if (!m_Recorder.BindDescriptor(1u, wantSpace2Set, nri::BindPoint::COMPUTE)) {
                        return RenderPassResult::Failed("VFXSimulation: failed to bind bridge space2 descriptor set");
                    }
                    currentSpace2Set = wantSpace2Set;
                }
                cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), cbOffsetFn(entry), nri::BindPoint::COMPUTE);
                cmd.SetRootDescriptor(1u, slot.WindCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
                if (!m_Recorder.BindDescriptor(0u, slot.IndirectUavSets[entry.StepIndex], nri::BindPoint::COMPUTE)) {
                    return RenderPassResult::Failed("VFXSimulation: failed to bind Indirect UAV set (update)");
                }
                cmd.SetPipeline(entry.UpdatePipe);
                cmd.DispatchIndirect(entry.Pool->SimDispatchArgsBuffer, 0ull);
                ++m_LastFrameDispatchCount;
                if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
            }

            // Barrier 2: Global compute UAV->UAV + transition SimDispatchArgsBuffer -> UAV for spawning pools only
            {
                RHIBarrierGroup b2;
                b2.AddGlobal(RHIAccess::ShaderResourceStorage, RHIAccess::ShaderResourceStorage,
                             RHIPipelineStage::ComputeShader, RHIPipelineStage::ComputeShader);
                for (const auto& entry : activeEntries) {
                    if (!includeFn(entry) || !hasSpawnsFn(entry)) continue;
                    b2.AddBuffer(entry.Pool->SimDispatchArgsBuffer.GetNative(),
                                 RHIAccess::ArgumentBuffer, RHIAccess::ShaderResourceStorage,
                                 RHIPipelineStage::Indirect, RHIPipelineStage::ComputeShader);
                }
                cmd.PipelineBarrier(b2);
                ++m_LastFrameBarrierCount;
            }

            if (seqAnySpawn) {
                // Wave 3: ReserveSpawnCS computes clamped spawn count and SpawnCS/FinalizeIndirectCS indirect args
                if (!bindWriteArgsLayout()) {
                    return RenderPassResult::Failed("VFXSimulation: failed to bind WriteArgs bridge set (reserve)");
                }
                cmd.SetPipeline(m_ReserveSpawnPipeline);
                for (const auto& entry : activeEntries) {
                    if (!includeFn(entry) || !hasSpawnsFn(entry)) continue;
                    cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), cbOffsetFn(entry), nri::BindPoint::COMPUTE);
                    cmd.SetRootDescriptor(1u, slot.WindCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
                    if (!m_Recorder.BindDescriptor(0u, slot.WriteArgsUavSets[entry.StepIndex], nri::BindPoint::COMPUTE)) {
                        return RenderPassResult::Failed("VFXSimulation: failed to bind WriteArgs UAV set (reserve)");
                    }
                    cmd.Dispatch(1u, 1u, 1u);
                    ++m_LastFrameDispatchCount;
                    if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
                }

                // Barrier 3: Global compute UAV->UAV + transition spawning SimDispatchArgsBuffer -> ArgumentBuffer
                {
                    RHIBarrierGroup b3;
                    b3.AddGlobal(RHIAccess::ShaderResourceStorage, RHIAccess::ShaderResourceStorage,
                                 RHIPipelineStage::ComputeShader, RHIPipelineStage::ComputeShader);
                    for (const auto& entry : activeEntries) {
                        if (!includeFn(entry) || !hasSpawnsFn(entry)) continue;
                        b3.AddBuffer(entry.Pool->SimDispatchArgsBuffer.GetNative(),
                                     RHIAccess::ShaderResourceStorage, RHIAccess::ArgumentBuffer,
                                     RHIPipelineStage::ComputeShader, RHIPipelineStage::Indirect);
                    }
                    cmd.PipelineBarrier(b3);
                    ++m_LastFrameBarrierCount;
                }

                // Wave 4: SpawnCS via DispatchIndirect on clamped reserved spawn count
                if (!bindIndirectLayout()) {
                    return RenderPassResult::Failed("VFXSimulation: failed to bind IndirectDispatch bridge set (spawn)");
                }
                nri::DescriptorSet* currentSpawnSpace2Set = slot.IndirectBridgeSet;
                for (const auto& entry : activeEntries) {
                    if (!includeFn(entry) || !hasSpawnsFn(entry)) continue;
                    nri::DescriptorSet* wantSpace2Set =
                        (entry.Step->BridgeSlotIndex < slot.IndirectBridgeSets.size() &&
                         slot.IndirectBridgeSets[entry.Step->BridgeSlotIndex])
                            ? slot.IndirectBridgeSets[entry.Step->BridgeSlotIndex]
                            : slot.IndirectBridgeSet;
                    if (wantSpace2Set && wantSpace2Set != currentSpawnSpace2Set) {
                        if (!m_Recorder.BindDescriptor(1u, wantSpace2Set, nri::BindPoint::COMPUTE)) {
                            return RenderPassResult::Failed("VFXSimulation: failed to bind bridge space2 descriptor set (spawn)");
                        }
                        currentSpawnSpace2Set = wantSpace2Set;
                    }
                    cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), cbOffsetFn(entry), nri::BindPoint::COMPUTE);
                    cmd.SetRootDescriptor(1u, slot.WindCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
                    if (!m_Recorder.BindDescriptor(0u, slot.IndirectUavSets[entry.StepIndex], nri::BindPoint::COMPUTE)) {
                        return RenderPassResult::Failed("VFXSimulation: failed to bind Indirect UAV set (spawn)");
                    }
                    cmd.SetPipeline(entry.SpawnPipe);
                    cmd.DispatchIndirect(entry.Pool->SimDispatchArgsBuffer, 12ull);
                    ++m_LastFrameDispatchCount;
                    if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
                }

                // Barrier 4: Global compute UAV->UAV before FinalizeIndirectCS
                DispatchGlobalComputeBarrier(cmd);
                ++m_LastFrameBarrierCount;
            } else {
                if (!bindIndirectLayout()) {
                    return RenderPassResult::Failed("VFXSimulation: failed to bind IndirectDispatch bridge set (finalize)");
                }
            }

            // Wave 5: FinalizeIndirectCS via DispatchIndirect at offset 24 (live finalAlive count)
            cmd.SetPipeline(m_FinalizeIndirectPipeline);
            for (const auto& entry : activeEntries) {
                if (!includeFn(entry)) continue;
                cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), cbOffsetFn(entry), nri::BindPoint::COMPUTE);
                cmd.SetRootDescriptor(1u, slot.WindCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
                if (!m_Recorder.BindDescriptor(0u, slot.IndirectUavSets[entry.StepIndex], nri::BindPoint::COMPUTE)) {
                    return RenderPassResult::Failed("VFXSimulation: failed to bind Indirect UAV set (finalize)");
                }
                cmd.DispatchIndirect(entry.Pool->SimDispatchArgsBuffer, 24ull);
                ++m_LastFrameDispatchCount;
                if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
                if (stampLogicalTick) {
                    entry.Pool->LastSimulatedLogicalTickID = entry.Step->LogicalTickID;
                }
            }

            // Restore SimDispatchArgsBuffer to ShaderResourceStorage so next tick or frame begins cleanly.
            {
                RHIBarrierGroup bRestore;
                for (const auto& entry : activeEntries) {
                    if (!includeFn(entry)) continue;
                    bRestore.AddBuffer(entry.Pool->SimDispatchArgsBuffer.GetNative(),
                                       RHIAccess::ArgumentBuffer, RHIAccess::ShaderResourceStorage,
                                       RHIPipelineStage::Indirect, RHIPipelineStage::ComputeShader);
                }
                if (!bRestore.IsEmpty()) {
                    cmd.PipelineBarrier(bRestore);
                }
            }
            return {};
        };

        // Wave 0: Initialize newly created or reset pools (and ribbon headers in the same barrier epoch)
        if (anyInit || anyRibbonInit) {
            if (anyInit) {
                if (!bindWriteArgsLayout()) {
                    return RenderPassResult::Failed("VFXSimulation: failed to bind WriteArgs bridge set (init)");
                }
                cmd.SetPipeline(m_InitPoolPipeline);
                for (const auto& entry : activeEntries) {
                    if (!entry.Step->NeedsInit) continue;
                    cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), entry.Step->ParamsCBOffsetBytes, nri::BindPoint::COMPUTE);
                    cmd.SetRootDescriptor(1u, slot.WindCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
                    if (!m_Recorder.BindDescriptor(0u, slot.WriteArgsUavSets[entry.StepIndex], nri::BindPoint::COMPUTE)) {
                        return RenderPassResult::Failed("VFXSimulation: failed to bind WriteArgs UAV set (init)");
                    }
                    const uint32_t poolGroups = (entry.Step->PoolCapacity + kThreadGroupSize - 1u) / kThreadGroupSize;
                    cmd.Dispatch(poolGroups, 1u, 1u);
                    ++m_LastFrameDispatchCount;
                    if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
                    entry.Pool->Initialized = true;
                }
            }
            if (anyRibbonInit && m_InitRibbonTrailsPipeline) {
                cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_LayoutRibbonBuild);
                cmd.SetPipeline(m_InitRibbonTrailsPipeline);
                for (const auto& entry : activeEntries) {
                    if (!entry.Step->IsRibbon || !entry.Pool->IsRibbon ||
                        (!entry.Step->NeedsInit && entry.Pool->RibbonInitialized)) {
                        continue;
                    }
                    cmd.SetRootDescriptor(0u, slot.RibbonParamsCBVBuffer.GetCBV(), entry.Step->RibbonParamsCBOffsetBytes, nri::BindPoint::COMPUTE);
                    if (!m_Recorder.BindDescriptor(0u, slot.RibbonUavSets[entry.StepIndex], nri::BindPoint::COMPUTE)) {
                        return RenderPassResult::Failed("VFXSimulation: failed to bind Ribbon UAV set (init)");
                    }
                    const uint32_t poolGroups = (entry.Step->PoolCapacity + kThreadGroupSize - 1u) / kThreadGroupSize;
                    cmd.Dispatch(poolGroups, 1u, 1u);
                    ++m_LastFrameDispatchCount;
                    if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
                    entry.Pool->RibbonInitialized = true;
                }
            }
            DispatchGlobalComputeBarrier(cmd);
            ++m_LastFrameBarrierCount;
        }

        // Bounded GPU prewarm ticks (<= 600 fixed ticks, run only for newly initialized/reset pools)
        if (maxPrewarmTicks > 0u) {
            const uint32_t paramsStride = static_cast<uint32_t>(sizeof(VFXGpuUberParams));
            for (uint32_t pt = 0u; pt < maxPrewarmTicks; ++pt) {
                auto preResult = runSimWaveSequence(
                    [pt](const ActiveEntry& e) { return pt < e.Step->PrewarmTickCount; },
                    [pt](const ActiveEntry& e) {
                        return pt < e.Step->PrewarmTickSpawns.size() && e.Step->PrewarmTickSpawns[pt] > 0u;
                    },
                    [pt, paramsStride](const ActiveEntry& e) {
                        return e.Step->PrewarmCBBaseOffsetBytes + pt * paramsStride;
                    },
                    false);
                if (preResult.Status != RenderPassStatus::Supported) {
                    return preResult;
                }
                DispatchGlobalComputeBarrier(cmd);
            }
        }

        if (anySim) {
            auto mainResult = runSimWaveSequence(
                [](const ActiveEntry& e) { return e.Step->NeedsSimulate; },
                [](const ActiveEntry& e) { return e.HasSpawns; },
                [](const ActiveEntry& e) { return e.Step->ParamsCBOffsetBytes; },
                true);
            if (mainResult.Status != RenderPassStatus::Supported) {
                return mainResult;
            }
        }

        // Wave 6 (strictly gated on active ribbon emitters): Build GPU Ribbon strip topology & indirect draw args
        if (anyRibbonWork && m_PrepareRibbonTickPipeline && m_UpdateRibbonTrailsAndBuildPipeline && m_FinalizeRibbonIndirectPipeline) {
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_LayoutRibbonBuild);
            cmd.SetPipeline(m_PrepareRibbonTickPipeline);
            for (const auto& entry : activeEntries) {
                if (!entry.Step->IsRibbon || !entry.Pool->IsRibbon) continue;
                cmd.SetRootDescriptor(0u, slot.RibbonParamsCBVBuffer.GetCBV(), entry.Step->RibbonParamsCBOffsetBytes, nri::BindPoint::COMPUTE);
                if (!m_Recorder.BindDescriptor(0u, slot.RibbonUavSets[entry.StepIndex], nri::BindPoint::COMPUTE)) {
                    return RenderPassResult::Failed("VFXSimulation: failed to bind Ribbon UAV set (prepare)");
                }
                cmd.Dispatch(1u, 1u, 1u);
                ++m_LastFrameDispatchCount;
                if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
            }

            DispatchGlobalComputeBarrier(cmd);
            ++m_LastFrameBarrierCount;

            cmd.SetPipeline(m_UpdateRibbonTrailsAndBuildPipeline);
            for (const auto& entry : activeEntries) {
                if (!entry.Step->IsRibbon || !entry.Pool->IsRibbon) continue;
                cmd.SetRootDescriptor(0u, slot.RibbonParamsCBVBuffer.GetCBV(), entry.Step->RibbonParamsCBOffsetBytes, nri::BindPoint::COMPUTE);
                if (!m_Recorder.BindDescriptor(0u, slot.RibbonUavSets[entry.StepIndex], nri::BindPoint::COMPUTE)) {
                    return RenderPassResult::Failed("VFXSimulation: failed to bind Ribbon UAV set (build)");
                }
                const uint32_t poolGroups = (entry.Step->PoolCapacity + kThreadGroupSize - 1u) / kThreadGroupSize;
                cmd.Dispatch(poolGroups, 1u, 1u);
                ++m_LastFrameDispatchCount;
                if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
            }

            DispatchGlobalComputeBarrier(cmd);
            ++m_LastFrameBarrierCount;

            cmd.SetPipeline(m_FinalizeRibbonIndirectPipeline);
            for (const auto& entry : activeEntries) {
                if (!entry.Step->IsRibbon || !entry.Pool->IsRibbon) continue;
                cmd.SetRootDescriptor(0u, slot.RibbonParamsCBVBuffer.GetCBV(), entry.Step->RibbonParamsCBOffsetBytes, nri::BindPoint::COMPUTE);
                if (!m_Recorder.BindDescriptor(0u, slot.RibbonUavSets[entry.StepIndex], nri::BindPoint::COMPUTE)) {
                    return RenderPassResult::Failed("VFXSimulation: failed to bind Ribbon UAV set (finalize)");
                }
                cmd.Dispatch(1u, 1u, 1u);
                ++m_LastFrameDispatchCount;
                if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
            }
        }

        if (!cmd.IsRecording()) {
            return RenderPassResult::Failed("VFXSimulation: command recording failed");
        }

        bool hasAsyncReadback = false;
        if (slot.AsyncCountersReadbackBuffer.IsValid()) {
            for (size_t i = 0u; i < m_PreparedSteps.size() && i < slot.AsyncReadbackCapacityCount; ++i) {
                const auto& step = m_PreparedSteps[i];
                if (!step.NeedsInit && !step.NeedsSimulate) continue;
                if (m_Pools.find(step.PoolKey) != m_Pools.end()) {
                    hasAsyncReadback = true;
                    break;
                }
            }
        }

        if (hasAsyncReadback) {
            if (!m_Recorder.BeginPass("VFXSimReadback")) {
                return RenderPassResult::Failed("VFXSimReadback: BeginPass failed");
            }
            auto& rbCmd = m_Recorder.Commands();
            for (size_t i = 0u; i < m_PreparedSteps.size() && i < slot.AsyncReadbackCapacityCount; ++i) {
                const auto& step = m_PreparedSteps[i];
                if (!step.NeedsInit && !step.NeedsSimulate) continue;
                auto it = m_Pools.find(step.PoolKey);
                if (it == m_Pools.end()) continue;

                rbCmd.CopyBuffer(
                    *slot.AsyncCountersReadbackBuffer.GetNative(),
                    static_cast<uint64_t>(i) * 16ull,
                    *it->second.CountersBuffer.GetNative(),
                    0u,
                    16u);

                if (slot.AsyncReadbackPoolKeys.size() <= i) {
                    slot.AsyncReadbackPoolKeys.resize(i + 1u, 0ull);
                    slot.AsyncReadbackCapacities.resize(i + 1u, 0u);
                }
                slot.AsyncReadbackPoolKeys[i] = step.PoolKey;
                slot.AsyncReadbackCapacities[i] = step.PoolCapacity;
                slot.AsyncReadbackPending = true;
            }
            if (!rbCmd.IsRecording()) {
                return RenderPassResult::Failed("VFXSimReadback: copy recording failed");
            }
        }

        return {};
    }

    void VFXSimulationPass::Finalize(const RenderPassContext& context, const RenderPassResult& result) {
        (void)context;
        (void)result;
        m_Recorder.Reset();
        m_BoundSkinningLeases.clear();
        m_FrameBridgeBindings.clear();
    }

    bool VFXSimulationPass::ReadbackPoolDiagnosticsForTest(uint64_t poolKey, VFXGpuPoolCountersReadback& out) const {
        out = {};
        if (!m_Initialized || !m_Device) return false;
        const auto it = m_Pools.find(poolKey);
        if (it == m_Pools.end()) return false;
        const GpuPool& pool = it->second;

        m_Device->WaitIdle();

        RHIBufferDesc rbFreeDesc{};
        rbFreeDesc.Size = 16u;
        rbFreeDesc.Usage = RHIBufferUsage::None;
        rbFreeDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbFreeDesc.DebugName = "VFXTest_FreeCountRB";

        RHIBufferDesc rbCntDesc{};
        rbCntDesc.Size = 16u;
        rbCntDesc.Usage = RHIBufferUsage::None;
        rbCntDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbCntDesc.DebugName = "VFXTest_CountersRB";

        RHIBufferDesc rbArgsDesc{};
        rbArgsDesc.Size = sizeof(nri::DrawIndexedDesc);
        rbArgsDesc.Usage = RHIBufferUsage::None;
        rbArgsDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbArgsDesc.DebugName = "VFXTest_ArgsRB";

        RHIBuffer rbFree;
        RHIBuffer rbCnt;
        RHIBuffer rbArgs;
        if (!rbFree.Init(rbFreeDesc) || !rbCnt.Init(rbCntDesc) || !rbArgs.Init(rbArgsDesc)) {
            return false;
        }

        RHICommandBuffer copyCmd;
        if (!copyCmd.Init() || !copyCmd.Reset() || !copyCmd.Begin()) {
            return false;
        }
        copyCmd.CopyBuffer(*rbFree.GetNative(), 0u, *pool.FreeCountBuffer.GetNative(), 0u, 16u);
        copyCmd.CopyBuffer(*rbCnt.GetNative(), 0u, *pool.CountersBuffer.GetNative(), 0u, 16u);
        copyCmd.CopyBuffer(*rbArgs.GetNative(), 0u, *pool.IndirectArgsBuffer.GetNative(), 0u, sizeof(nri::DrawIndexedDesc));

        if (!copyCmd.End() || !copyCmd.Submit()) {
            return false;
        }
        m_Device->WaitIdle();

        uint32_t freeWords[4]{};
        uint32_t cntWords[4]{};
        nri::DrawIndexedDesc argDesc{};
        if (const void* p = rbFree.Map()) {
            std::memcpy(freeWords, p, sizeof(freeWords));
            rbFree.Unmap();
        }
        if (const void* p = rbCnt.Map()) {
            std::memcpy(cntWords, p, sizeof(cntWords));
            rbCnt.Unmap();
        }
        if (const void* p = rbArgs.Map()) {
            std::memcpy(&argDesc, p, sizeof(argDesc));
            rbArgs.Unmap();
        }

        out.Valid = true;
        out.FreeCount = freeWords[0];
        out.AliveCount = cntWords[0];
        out.Capacity = pool.Capacity;
        out.IndirectIndexNum = argDesc.indexNum;
        out.IndirectInstanceNum = argDesc.instanceNum;
        return true;
    }

    bool VFXSimulationPass::ReadbackRenderParticlesForTest(uint64_t poolKey,
                                                           std::vector<VFXRenderParticle>& outParticles) const {
        outParticles.clear();
        if (!m_Initialized || !m_Device) return false;
        const auto it = m_Pools.find(poolKey);
        if (it == m_Pools.end()) return false;
        const GpuPool& pool = it->second;
        if (pool.Capacity == 0u || !pool.RenderParticlesBuffer.IsValid()) return false;

        m_Device->WaitIdle();

        RHIBufferDesc rbDesc{};
        rbDesc.Size = static_cast<uint64_t>(pool.Capacity) * sizeof(VFXRenderParticle);
        rbDesc.Usage = RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "VFXTest_RenderParticlesRB";

        RHIBuffer rb;
        if (!rb.Init(rbDesc)) return false;

        RHICommandBuffer copyCmd;
        if (!copyCmd.Init() || !copyCmd.Reset() || !copyCmd.Begin()) return false;
        copyCmd.CopyBuffer(*rb.GetNative(), 0u, *pool.RenderParticlesBuffer.GetNative(), 0u, rbDesc.Size);
        if (!copyCmd.End() || !copyCmd.Submit()) return false;
        m_Device->WaitIdle();

        outParticles.resize(pool.Capacity);
        if (const void* p = rb.Map()) {
            std::memcpy(outParticles.data(), p, rbDesc.Size);
            rb.Unmap();
            return true;
        }
        return false;
    }

    bool VFXSimulationPass::ReadbackRibbonDiagnosticsForTest(uint64_t poolKey,
                                                             VFXGpuRibbonDiagnosticsReadback& out) const {
        out = {};
        if (!m_Initialized || !m_Device) return false;
        const auto it = m_Pools.find(poolKey);
        if (it == m_Pools.end()) return false;
        const GpuPool& pool = it->second;
        if (!pool.IsRibbon || !pool.RibbonCountersBuffer.IsValid() ||
            !pool.IndirectArgsBuffer.IsValid() || !pool.RibbonNodesBuffer.IsValid() ||
            !pool.RibbonIndicesBuffer.IsValid()) {
            return false;
        }

        m_Device->WaitIdle();

        RHIBufferDesc rbCntDesc{};
        rbCntDesc.Size = 16u;
        rbCntDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbCntDesc.DebugName = "VFXTest_RibbonCntRB";

        RHIBufferDesc rbArgsDesc{};
        rbArgsDesc.Size = sizeof(nri::DrawIndexedDesc);
        rbArgsDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbArgsDesc.DebugName = "VFXTest_RibbonArgsRB";

        RHIBuffer rbCnt;
        RHIBuffer rbArgs;
        if (!rbCnt.Init(rbCntDesc) || !rbArgs.Init(rbArgsDesc)) {
            return false;
        }

        RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Reset() || !cmd.Begin()) return false;
        cmd.CopyBuffer(*rbCnt.GetNative(), 0u, *pool.RibbonCountersBuffer.GetNative(), 0u, 16u);
        cmd.CopyBuffer(*rbArgs.GetNative(), 0u, *pool.IndirectArgsBuffer.GetNative(), 0u, sizeof(nri::DrawIndexedDesc));
        if (!cmd.End() || !cmd.Submit()) return false;
        m_Device->WaitIdle();

        uint32_t cntWords[4]{};
        nri::DrawIndexedDesc argDesc{};
        if (const void* p = rbCnt.Map()) {
            std::memcpy(cntWords, p, sizeof(cntWords));
            rbCnt.Unmap();
        }
        if (const void* p = rbArgs.Map()) {
            std::memcpy(&argDesc, p, sizeof(argDesc));
            rbArgs.Unmap();
        }

        const uint32_t maxNodes = std::clamp(pool.RibbonMaxNodesPerTrail, 2u, 64u);
        const uint32_t capNodes = pool.Capacity * maxNodes;
        const uint32_t capIndices = pool.Capacity * (maxNodes - 1u) * 6u;
        const uint32_t totalNodes = std::min(cntWords[1], capNodes);
        const uint32_t totalIndices = std::min(cntWords[2], capIndices);

        out.Valid = true;
        out.PoolCapacity = pool.Capacity;
        out.MaxNodesPerTrail = maxNodes;
        out.ActiveTrails = cntWords[0];
        out.TotalNodes = totalNodes;
        out.TotalIndices = totalIndices;
        out.IndirectIndexNum = argDesc.indexNum;
        out.IndirectInstanceNum = argDesc.instanceNum;

        if (totalNodes > 0u || totalIndices > 0u) {
            RHIBuffer rbNodes;
            RHIBuffer rbIndices;
            if (totalNodes > 0u) {
                RHIBufferDesc d{};
                d.Size = static_cast<uint64_t>(totalNodes) * sizeof(VFXRibbonNode);
                d.MemoryLocation = RHIMemoryLocation::HostReadback;
                d.DebugName = "VFXTest_RibbonNodesRB";
                if (!rbNodes.Init(d)) return false;
            }
            if (totalIndices > 0u) {
                RHIBufferDesc d{};
                d.Size = static_cast<uint64_t>(totalIndices) * sizeof(uint32_t);
                d.MemoryLocation = RHIMemoryLocation::HostReadback;
                d.DebugName = "VFXTest_RibbonIndicesRB";
                if (!rbIndices.Init(d)) return false;
            }

            RHICommandBuffer dataCmd;
            if (!dataCmd.Init() || !dataCmd.Reset() || !dataCmd.Begin()) return false;
            if (totalNodes > 0u) {
                dataCmd.CopyBuffer(*rbNodes.GetNative(), 0u, *pool.RibbonNodesBuffer.GetNative(), 0u,
                                   static_cast<uint64_t>(totalNodes) * sizeof(VFXRibbonNode));
            }
            if (totalIndices > 0u) {
                dataCmd.CopyBuffer(*rbIndices.GetNative(), 0u, *pool.RibbonIndicesBuffer.GetNative(), 0u,
                                   static_cast<uint64_t>(totalIndices) * sizeof(uint32_t));
            }
            if (!dataCmd.End() || !dataCmd.Submit()) return false;
            m_Device->WaitIdle();

            if (totalNodes > 0u) {
                out.Nodes.resize(totalNodes);
                if (const void* p = rbNodes.Map()) {
                    std::memcpy(out.Nodes.data(), p, static_cast<size_t>(totalNodes) * sizeof(VFXRibbonNode));
                    rbNodes.Unmap();
                }
            }
            if (totalIndices > 0u) {
                out.Indices.resize(totalIndices);
                if (const void* p = rbIndices.Map()) {
                    std::memcpy(out.Indices.data(), p, static_cast<size_t>(totalIndices) * sizeof(uint32_t));
                    rbIndices.Unmap();
                }
            }
        }
        return true;
    }

    RenderPassResult VFXSimulationPass::DepthHistoryCopyStage::Configure(const RenderPassContext& context) {
        (void)context;
        if (!m_Inputs.Enabled || !m_Inputs.SceneDepthNative ||
            !m_Inputs.DestHistoryTex || !m_Inputs.DestHistoryTex->IsValid() ||
            m_Inputs.SceneDepthRes == UINT32_MAX) {
            return {RenderPassStatus::Disabled, "VFXDepthHistoryCopy: disabled"};
        }
        return {};
    }

    void VFXSimulationPass::DepthHistoryCopyStage::Declare(RenderGraph& graph) {
        if (!m_Inputs.Enabled || !m_Inputs.SceneDepthNative ||
            !m_Inputs.DestHistoryTex || !m_Inputs.DestHistoryTex->IsValid() ||
            m_Inputs.SceneDepthRes == UINT32_MAX) {
            return;
        }
        const RenderGraph::Resource histRes = graph.Import(
            "VFXFallbackDepthHistory", m_Inputs.DestHistoryTex->GetNative(), false);
        if (histRes == UINT32_MAX) return;
        graph.AddPass(GetName(), RenderGraph::PassQueue::Graphics, {
            { m_Inputs.SceneDepthRes, RHIResourceLayout::CopySource, RenderGraph::Access::Read },
            { histRes, RHIResourceLayout::CopyDest, RenderGraph::Access::Write }
        });
    }

    RenderPassResult VFXSimulationPass::DepthHistoryCopyStage::Prepare(const RenderPassContext& context) {
        (void)context;
        return {};
    }

    RenderPassResult VFXSimulationPass::DepthHistoryCopyStage::Record(const RenderPassContext& context) {
        if (!m_Inputs.Enabled || !m_Inputs.SceneDepthNative ||
            !m_Inputs.DestHistoryTex || !m_Inputs.DestHistoryTex->IsValid()) {
            return {RenderPassStatus::Disabled, "VFXDepthHistoryCopy: skipped"};
        }
        m_Recorder.Reset(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VFXDepthHistoryCopy: BeginPass failed");
        }
        m_Recorder.Commands().CopyTexture(*m_Inputs.DestHistoryTex->GetNative(), nullptr, *m_Inputs.SceneDepthNative, nullptr);
        if (m_Inputs.OutCopiedFlag) {
            *m_Inputs.OutCopiedFlag = true;
        }
        return {};
    }

    void VFXSimulationPass::DepthHistoryCopyStage::Finalize(const RenderPassContext& context, const RenderPassResult& result) {
        (void)context;
        (void)result;
        m_Recorder.Reset();
    }

} // namespace Kite::Passes
