#include "VisibilityBufferPassInternal.hpp"

namespace Kite {
    using namespace Kite::Detail;


    bool VisibilityBufferPass::RecordMeshShaderDraws(RHI::RHICommandBuffer& commands,
                                                     nri::Format depthFormat,
                                                     std::span<const VisRasterDrawItem> draws,
                                                     uint32_t viewportWidth,
                                                     uint32_t viewportHeight) {
        if (!IsValid() || !m_MeshRasterAvailable || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) return false;
        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool || !slot.MeshRasterSpace8Set) return false;
        if (draws.empty()) return true;

        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(m_ActiveDrawRecordsLease);
        commands.KeepAlive(m_ActiveMeshArenaLease);
        commands.KeepAlive(m_ActiveMeshDeformedArenaLease);
        commands.KeepAlive(m_ActiveMeshVGPagePoolLease);
        commands.KeepAlive(m_ActiveMeshClustersLease);
        if (m_FallbackMeshArgBuf.IsValid()) {
            commands.KeepAlive(m_FallbackMeshArgBuf.AcquireLease());
        }
        commands.KeepAlive(slot.RasterCameraCB.AcquireLease());

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_MeshRasterLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.MeshRasterSpace8Set, nri::BindPoint::GRAPHICS);
        commands.SetRootDescriptor(0u, slot.RasterCameraCB.GetCBV());
        commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(viewportWidth), static_cast<float>(viewportHeight), 0.0f, 1.0f });
        commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(viewportWidth), static_cast<nri::Dim_t>(viewportHeight) });

        nri::Pipeline* lastPSO = nullptr;
        size_t i = 0u;
        while (i < draws.size()) {
            const CullMode cull = draws[i].Cull;
            const bool rev = draws[i].ReverseWinding;
            size_t end = i + 1u;
            while (end < draws.size() && draws[end].Cull == cull && draws[end].ReverseWinding == rev) {
                ++end;
            }
            nri::Pipeline* pso = GetOrCreateMeshRasterPipeline(depthFormat, cull, rev);
            if (!pso) return false;
            if (pso != lastPSO) {
                commands.SetPipeline(pso);
                lastPSO = pso;
            }
            const uint32_t batchStart = static_cast<uint32_t>(i);
            const uint32_t batchCount = static_cast<uint32_t>(end - i);
            const uint32_t packedViewport = (viewportWidth & 0xFFFFu) | ((viewportHeight & 0xFFFFu) << 16u);
            const uint32_t shaderCull = (cull == CullMode::Back) ? 1u :
                                        (cull == CullMode::Front) ? 2u : 0u;
            const uint32_t packedCull = shaderCull | (rev ? 4u : 0u);
            const uint32_t pushConsts[4] = { batchStart, batchCount, packedViewport, packedCull };
            commands.SetRootConstants(0u, pushConsts, sizeof(pushConsts), nri::BindPoint::GRAPHICS);
            const uint32_t taskGroups = (batchCount + 31u) / 32u;
            commands.DrawMeshTasks(taskGroups, 1u, 1u);
            i = end;
        }
        return true;
    }

    bool VisibilityBufferPass::RecordMeshShaderIndirect(RHI::RHICommandBuffer& commands,
                                                        nri::Format depthFormat,
                                                        const RHI::RHIBuffer& meshTaskArgBuffer,
                                                        uint64_t argOffset,
                                                        uint32_t viewportWidth,
                                                        uint32_t viewportHeight,
                                                        CullMode cullMode,
                                                        bool reverseWinding,
                                                        bool useIndirectList,
                                                        uint32_t space8VariantSlot) {
        if (!IsValid() || !m_MeshRasterAvailable || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) return false;
        if (useIndirectList && space8VariantSlot >= 12u) return false;
        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        nri::DescriptorSet* space8Set = useIndirectList
            ? slot.MeshRasterIndirectSpace8Sets[space8VariantSlot]
            : slot.MeshRasterSpace8Set;
        if (!pool || !space8Set) return false;

        nri::Pipeline* pso = GetOrCreateMeshRasterPipeline(depthFormat, cullMode, reverseWinding);
        if (!pso) return false;

        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(m_ActiveMeshArenaLease);
        commands.KeepAlive(m_ActiveMeshDeformedArenaLease);
        commands.KeepAlive(m_ActiveMeshVGPagePoolLease);
        commands.KeepAlive(m_ActiveMeshClustersLease);
        if (useIndirectList) {
            commands.KeepAlive(m_ActiveMeshVariantArgLeases[space8VariantSlot]);
            commands.KeepAlive(m_ActiveMeshVariantVisibleIndicesLeases[space8VariantSlot]);
        } else {
            commands.KeepAlive(m_ActiveMeshTaskArgLease);
        }
        commands.KeepAlive(slot.RasterCameraCB.AcquireLease());

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_MeshRasterLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, space8Set, nri::BindPoint::GRAPHICS);
        commands.SetRootDescriptor(0u, slot.RasterCameraCB.GetCBV());
        const uint32_t packedViewport = (viewportWidth & 0xFFFFu) | ((viewportHeight & 0xFFFFu) << 16u);
        const uint32_t shaderCull = (cullMode == CullMode::Back) ? 1u :
                                    (cullMode == CullMode::Front) ? 2u : 0u;
        const uint32_t packedCull = shaderCull | (reverseWinding ? 4u : 0u);
        const uint32_t pushConsts[4] = { 0u, useIndirectList ? kVisMeshModeIndirectList : 0u, packedViewport, packedCull };
        commands.SetRootConstants(0u, pushConsts, sizeof(pushConsts), nri::BindPoint::GRAPHICS);
        commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(viewportWidth), static_cast<float>(viewportHeight), 0.0f, 1.0f });
        commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(viewportWidth), static_cast<nri::Dim_t>(viewportHeight) });
        commands.SetPipeline(pso);
        return commands.DrawMeshTasksIndirect(meshTaskArgBuffer, argOffset, 1u, sizeof(GPUMeshTaskArg), nullptr, 0ull);
    }

    bool VisibilityBufferPass::RecordCutoutMeshShaderIndirect(RHI::RHICommandBuffer& commands,
                                                              nri::Format depthFormat,
                                                              const RHI::RHIBuffer& meshTaskArgBuffer,
                                                              uint64_t argOffset,
                                                              uint32_t viewportWidth,
                                                              uint32_t viewportHeight,
                                                              RHI::RHIBindlessRegistry& bindless,
                                                              CullMode cullMode,
                                                              bool reverseWinding,
                                                              uint32_t cutoutSpace8VariantSlot) {
        if (!IsValid() || !m_CutoutMeshRasterAvailable || !m_CutoutMeshRasterLayout.IsValid() ||
            !commands.IsRecording() || m_ActiveSlot >= m_Slots.size() || cutoutSpace8VariantSlot >= 12u ||
            !bindless.IsInitialized()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        nri::DescriptorSet* space8Set = slot.CutoutMeshRasterIndirectSpace8Sets[cutoutSpace8VariantSlot];
        if (!pool || !space8Set || !slot.CutoutMeshRasterSpace9Set) return false;

        nri::Pipeline* pso = GetOrCreateCutoutMeshRasterPipeline(depthFormat, cullMode, reverseWinding);
        if (!pso) return false;

        if (!slot.CutoutMeshRasterSpace9Populated) {
            if (!bindless.PopulateSpace9DescriptorSet(*pool, slot.CutoutMeshRasterSpace9Set)) {
                return false;
            }
            slot.CutoutMeshRasterSpace9Populated = true;
        }

        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(m_ActiveMeshArenaLease);
        commands.KeepAlive(m_ActiveMeshDeformedArenaLease);
        commands.KeepAlive(m_ActiveMeshVGPagePoolLease);
        commands.KeepAlive(m_ActiveMeshClustersLease);
        commands.KeepAlive(m_ActiveCutoutMeshVariantArgLeases[cutoutSpace8VariantSlot]);
        commands.KeepAlive(m_ActiveCutoutMeshVariantVisibleIndicesLeases[cutoutSpace8VariantSlot]);
        commands.KeepAlive(bindless.GetMaterialHeapBuffer().AcquireLease());
        if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
            commands.KeepAlive(bindless.GetMaterialGraphParamHeapBuffer().AcquireLease());
        }
        if (bindless.GetMaterialReliefHeapBuffer().IsValid()) {
            commands.KeepAlive(bindless.GetMaterialReliefHeapBuffer().AcquireLease());
        }
        commands.KeepAlive(slot.RasterCameraCB.AcquireLease());
        commands.KeepAlive(slot.WindCB.AcquireLease());

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_CutoutMeshRasterLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, space8Set, nri::BindPoint::GRAPHICS);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.CutoutMeshRasterSpace9Set, nri::BindPoint::GRAPHICS);
        commands.SetRootDescriptor(0u, slot.RasterCameraCB.GetCBV());
        commands.SetRootDescriptor(1u, slot.WindCB.GetCBV());
        const uint32_t packedViewport = (viewportWidth & 0xFFFFu) | ((viewportHeight & 0xFFFFu) << 16u);
        const uint32_t shaderCull = (cullMode == CullMode::Back) ? 1u :
                                    (cullMode == CullMode::Front) ? 2u : 0u;
        const uint32_t packedCull = shaderCull | (reverseWinding ? 4u : 0u);
        const uint32_t pushConsts[4] = { 0u, kVisMeshModeIndirectList, packedViewport, packedCull };
        commands.SetRootConstants(0u, pushConsts, sizeof(pushConsts), nri::BindPoint::GRAPHICS);
        commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(viewportWidth), static_cast<float>(viewportHeight), 0.0f, 1.0f });
        commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(viewportWidth), static_cast<nri::Dim_t>(viewportHeight) });
        commands.SetPipeline(pso);
        return commands.DrawMeshTasksIndirect(meshTaskArgBuffer, argOffset, 1u, sizeof(GPUMeshTaskArg), nullptr, 0ull);
    }

    bool VisibilityBufferPass::RecordWPOMeshShaderIndirect(uint32_t layoutHash32,
                                                           const RHI::RHIShaderBytecode& wpoMS,
                                                           RHI::RHICommandBuffer& commands,
                                                           nri::Format depthFormat,
                                                           const RHI::RHIBuffer& meshTaskArgBuffer,
                                                           uint64_t argOffset,
                                                           uint32_t viewportWidth,
                                                           uint32_t viewportHeight,
                                                           RHI::RHIBindlessRegistry& bindless,
                                                           CullMode cullMode,
                                                           bool reverseWinding,
                                                           uint32_t wpoSpace8VariantSlot,
                                                           const RHI::RHIShaderBytecode& cutoutMeshPS) {
        if (!IsValid() || !m_MeshRasterAvailable || !m_CutoutMeshRasterLayout.IsValid() || (!wpoMS.IsValid() && !cutoutMeshPS.IsValid()) ||
            !commands.IsRecording() || m_ActiveSlot >= m_Slots.size() || wpoSpace8VariantSlot >= kMaxActiveWPOPassSlots * 2u ||
            !bindless.IsInitialized()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        nri::DescriptorSet* space8Set = slot.WPOMeshRasterIndirectSpace8Sets[wpoSpace8VariantSlot];
        if (!pool || !space8Set || !slot.CutoutMeshRasterSpace9Set) return false;

        nri::Pipeline* pso = GetOrCreateWPOMeshRasterPipeline(layoutHash32, wpoMS, depthFormat, cullMode, reverseWinding, cutoutMeshPS);
        if (!pso) return false;

        if (!slot.CutoutMeshRasterSpace9Populated) {
            if (!bindless.PopulateSpace9DescriptorSet(*pool, slot.CutoutMeshRasterSpace9Set)) {
                return false;
            }
            slot.CutoutMeshRasterSpace9Populated = true;
        }

        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(m_ActiveMeshArenaLease);
        commands.KeepAlive(m_ActiveMeshDeformedArenaLease);
        commands.KeepAlive(m_ActiveMeshVGPagePoolLease);
        commands.KeepAlive(m_ActiveMeshClustersLease);
        commands.KeepAlive(m_ActiveWPOMeshVariantArgLeases[wpoSpace8VariantSlot]);
        commands.KeepAlive(m_ActiveWPOMeshVariantVisibleIndicesLeases[wpoSpace8VariantSlot]);
        commands.KeepAlive(bindless.GetMaterialHeapBuffer().AcquireLease());
        if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
            commands.KeepAlive(bindless.GetMaterialGraphParamHeapBuffer().AcquireLease());
        }
        if (bindless.GetMaterialReliefHeapBuffer().IsValid()) {
            commands.KeepAlive(bindless.GetMaterialReliefHeapBuffer().AcquireLease());
        }
        commands.KeepAlive(slot.RasterCameraCB.AcquireLease());
        commands.KeepAlive(slot.WindCB.AcquireLease());

        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_CutoutMeshRasterLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, space8Set, nri::BindPoint::GRAPHICS);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.CutoutMeshRasterSpace9Set, nri::BindPoint::GRAPHICS);
        commands.SetRootDescriptor(0u, slot.RasterCameraCB.GetCBV());
        commands.SetRootDescriptor(1u, slot.WindCB.GetCBV());
        const uint32_t packedViewport = (viewportWidth & 0xFFFFu) | ((viewportHeight & 0xFFFFu) << 16u);
        const uint32_t shaderCull = (cullMode == CullMode::Back) ? 1u :
                                    (cullMode == CullMode::Front) ? 2u : 0u;
        const uint32_t packedCull = shaderCull | (reverseWinding ? 4u : 0u);
        const uint32_t pushConsts[4] = { 0u, kVisMeshModeIndirectList, packedViewport, packedCull };
        commands.SetRootConstants(0u, pushConsts, sizeof(pushConsts), nri::BindPoint::GRAPHICS);
        commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(viewportWidth), static_cast<float>(viewportHeight), 0.0f, 1.0f });
        commands.SetScissor({ 0, 0, static_cast<nri::Dim_t>(viewportWidth), static_cast<nri::Dim_t>(viewportHeight) });
        commands.SetPipeline(pso);
        return commands.DrawMeshTasksIndirect(meshTaskArgBuffer, argOffset, 1u, sizeof(GPUMeshTaskArg), nullptr, 0ull);
    }

    bool VisibilityBufferPass::DeclareMaterialEvaluateReads(RenderGraph& graph,
                                                            std::string_view passName,
                                                            const VisResolveDispatchInputs& inputs) const {
        if (!IsTwoStageMaterialEvalAvailable() || !inputs.GeometryArena || !inputs.Instances || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        const auto& recordsBuf = inputs.DrawRecords ? *inputs.DrawRecords : slot.DrawRecordsBuffer;
        bool ok = graph.RequirePassFeatures(passName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::VisibilityResolve)) &&
                  M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                      inputs.GeometryArena->AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                      RenderGraph::Access::Read, true) &&
                  M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                      inputs.Instances->AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                      RenderGraph::Access::Read, true) &&
                  graph.DeclareBuffer(passName, recordsBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
                  graph.DeclareBuffer(passName, slot.ResolveCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer) &&
                  graph.DeclareBuffer(passName, slot.WaveTelemetryBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisWaveTelemetry") &&
                  graph.DeclareBuffer(passName, m_FallbackZeroUIntBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        if (inputs.DeformedArena && inputs.DeformedArena->IsValid() && inputs.DeformedArena != inputs.GeometryArena) {
            ok = ok && graph.DeclareBuffer(passName, inputs.DeformedArena->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        if (inputs.VGPagePool && inputs.VGPagePool->IsValid() && inputs.VGPagePool != inputs.GeometryArena) {
            ok = ok && graph.DeclareBuffer(passName, inputs.VGPagePool->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        if (inputs.FoliageMeta && inputs.FoliageMeta->IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, inputs.FoliageMeta->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        } else if (m_FallbackFoliageMetaBuf.IsValid()) {
            ok = ok && graph.DeclareBuffer(passName, m_FallbackFoliageMetaBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }

        auto white = RHI::RHIMaterial::GetDefaultWhiteTexture();
        auto black = RHI::RHIMaterial::GetDefaultBlackTexture();
        auto defaultPref = RHI::RHIMaterial::GetDefaultPrefilterCubemap();
        auto transparentBlack = RHI::RHIMaterial::GetDefaultTransparentBlackTexture();
        const nri::Descriptor* readDescs[] = {
            inputs.SceneCBV ? inputs.SceneCBV : m_FallbackSceneCB.GetCBV(),
            inputs.WindCBV ? inputs.WindCBV : slot.WindCB.GetCBV(),
            white->GetSRV(),
            black->GetSRV(),
            defaultPref->GetSRV(),
            (inputs.PrevCorrespondence && inputs.PrevCorrespondence->IsValid()) ? inputs.PrevCorrespondence->GetSRV() : m_FallbackUIntSRV.GetSRV(),
            (inputs.DecalCorrespondenceHash && inputs.DecalCorrespondenceHash->IsValid()) ? inputs.DecalCorrespondenceHash->GetSRV() : m_FallbackUIntSRV.GetSRV(),
            inputs.DecalDBufferBaseColorSRV ? inputs.DecalDBufferBaseColorSRV : transparentBlack->GetSRV(),
            inputs.DecalDBufferNormalSRV ? inputs.DecalDBufferNormalSRV : transparentBlack->GetSRV(),
            inputs.DecalDBufferRoughMetalSRV ? inputs.DecalDBufferRoughMetalSRV : transparentBlack->GetSRV()
        };
        for (const nri::Descriptor* d : readDescs) {
            if (d) ok = ok && graph.DeclareRead(passName, d);
        }
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (bindless.IsInitialized()) {
            ok = ok && graph.DeclareBuffer(passName, bindless.GetMaterialHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
                ok = ok && graph.DeclareBuffer(passName, bindless.GetMaterialGraphParamHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            }
            if (bindless.GetMaterialReliefHeapBuffer().IsValid()) {
                ok = ok && graph.DeclareBuffer(passName, bindless.GetMaterialReliefHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            }
            for (nri::Descriptor* texSRV : bindless.CollectActiveTextureSRVs()) {
                if (texSRV) ok = ok && graph.DeclareRead(passName, texSRV);
            }
        }
        return ok;
    }

    bool VisibilityBufferPass::ReadbackWaveTelemetry(uint32_t& outFastExecutions, uint32_t& outSlowFallbacks) const {
        outFastExecutions = 0u;
        outSlowFallbacks = 0u;
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.WaveTelemetryBuffer.IsValid()) {
            return false;
        }
        if (!RHI::RHIDevice::Get().WaitIdle()) {
            return false;
        }
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = 16ull;
        rbDesc.Usage = RHI::RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "VisWaveTelemetryReadback";
        RHI::RHIBuffer rb;
        if (!rb.Init(rbDesc)) {
            return false;
        }
        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) {
            return false;
        }
        cmd.CopyBuffer(*rb.GetNative(), 0ull, *slot.WaveTelemetryBuffer.GetNative(), 0ull, 16ull);
        if (!cmd.End() || !cmd.Submit() || !RHI::RHIDevice::Get().WaitIdle()) {
            return false;
        }
        uint32_t words[4]{};
        void* mapped = rb.Map();
        if (!mapped) {
            return false;
        }
        std::memcpy(words, mapped, sizeof(words));
        rb.Unmap();
        outFastExecutions = words[0];
        outSlowFallbacks = words[1];
        return true;
    }

    bool VisibilityBufferPass::ReadbackBinnedTelemetry(VisBinTelemetry& outTelemetry) const {
        outTelemetry = {};
        if (!IsValid() || !m_BinningAvailable || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.BinTelemetryBuffer.IsValid() || !slot.WaveTelemetryBuffer.IsValid()) {
            return false;
        }
        if (!RHI::RHIDevice::Get().WaitIdle()) {
            return false;
        }
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = sizeof(VisBinTelemetry) + 16ull;
        rbDesc.Usage = RHI::RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "VisBinTelemetryReadback";
        RHI::RHIBuffer rb;
        if (!rb.Init(rbDesc)) {
            return false;
        }
        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) {
            return false;
        }
        cmd.CopyBuffer(*rb.GetNative(), 0ull, *slot.BinTelemetryBuffer.GetNative(), 0ull, sizeof(VisBinTelemetry));
        cmd.CopyBuffer(*rb.GetNative(), sizeof(VisBinTelemetry), *slot.WaveTelemetryBuffer.GetNative(), 0ull, 16ull);
        if (!cmd.End() || !cmd.Submit() || !RHI::RHIDevice::Get().WaitIdle()) {
            return false;
        }
        const uint8_t* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) {
            return false;
        }
        std::memcpy(&outTelemetry, mapped, sizeof(VisBinTelemetry));
        uint32_t waveWords[4]{};
        std::memcpy(waveWords, mapped + sizeof(VisBinTelemetry), sizeof(waveWords));
        rb.Unmap();
        outTelemetry.WaveFastPathExecutions = waveWords[0];
        outTelemetry.WaveSlowFallbackExecutions = waveWords[1];
        return true;
    }

    bool VisibilityBufferPass::ReadbackDeferredTileTelemetry(VisDeferredTileTelemetry& outTelemetry) const {
        outTelemetry = {};
        if (!IsValid() || !m_DeferredBinningAvailable || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.DeferredBinTelemetryBuffer.IsValid()) {
            return false;
        }
        if (!RHI::RHIDevice::Get().WaitIdle()) {
            return false;
        }
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = sizeof(VisDeferredTileTelemetry);
        rbDesc.Usage = RHI::RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "VisDefBinTelemetryReadback";
        RHI::RHIBuffer rb;
        if (!rb.Init(rbDesc)) {
            return false;
        }
        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) {
            return false;
        }
        cmd.CopyBuffer(*rb.GetNative(), 0ull, *slot.DeferredBinTelemetryBuffer.GetNative(), 0ull, sizeof(VisDeferredTileTelemetry));
        if (!cmd.End() || !cmd.Submit() || !RHI::RHIDevice::Get().WaitIdle()) {
            return false;
        }
        const void* mapped = rb.Map();
        if (!mapped) {
            return false;
        }
        std::memcpy(&outTelemetry, mapped, sizeof(VisDeferredTileTelemetry));
        rb.Unmap();
        return true;
    }

    void VisibilityBufferPass::StampCompletion(RHI::RHICompletionToken token) {
        if (m_DescriptorRing.IsValid()) {
            m_DescriptorRing.StampActiveCompletion(token);
        }
        m_PreparedFrame = false;
        m_PreparedBinning = false;
        m_PreparedDeferredBinning = false;
    }

    bool VisibilityBufferPass::DeclareStage1ExtractReads(RenderGraph& graph,
                                                          std::string_view passName,
                                                          const VisStage1ExtractDispatchInputs& inputs) const {
        if (!IsValid() || !IsStage1ExtractAvailable() || !inputs.VisBuffer || !inputs.VisBuffer->IsValid() ||
            m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        const auto& recBuf = (inputs.DrawRecords && inputs.DrawRecords->IsValid()) ? *inputs.DrawRecords : slot.DrawRecordsBuffer;
        const auto& arenaBuf = (inputs.GeometryArena && inputs.GeometryArena->IsValid()) ? *inputs.GeometryArena : m_FallbackZeroUIntBuf;
        const auto& deformBuf = (inputs.DeformedArena && inputs.DeformedArena->IsValid()) ? *inputs.DeformedArena : m_FallbackZeroUIntBuf;
        const auto& vgPoolBuf = (inputs.VGPagePool && inputs.VGPagePool->IsValid()) ? *inputs.VGPagePool : arenaBuf;
        const auto& instBuf = (inputs.Instances && inputs.Instances->IsValid()) ? *inputs.Instances : m_FallbackZeroUIntBuf;
        bool ok = graph.DeclareBuffer(passName, slot.Stage1ExtractCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer);
        if (arenaBuf.IsValid()) ok = ok && graph.DeclareBuffer(passName, arenaBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        if (deformBuf.IsValid() && &deformBuf != &arenaBuf) ok = ok && graph.DeclareBuffer(passName, deformBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        if (vgPoolBuf.IsValid() && &vgPoolBuf != &arenaBuf) ok = ok && graph.DeclareBuffer(passName, vgPoolBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        if (instBuf.IsValid()) ok = ok && graph.DeclareBuffer(passName, instBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        if (recBuf.IsValid()) ok = ok && graph.DeclareBuffer(passName, recBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        if (!inputs.WPOExtractDispatches.empty()) {
            if (inputs.WindCBV) {
                ok = ok && graph.DeclareRead(passName, inputs.WindCBV);
            } else if (slot.WindCB.IsValid()) {
                ok = ok && graph.DeclareBuffer(passName, slot.WindCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer);
            }
            if (inputs.Bindless && inputs.Bindless->IsInitialized()) {
                ok = ok && graph.DeclareBuffer(passName, inputs.Bindless->GetMaterialHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
                if (inputs.Bindless->GetMaterialGraphParamHeapBuffer().IsValid()) {
                    ok = ok && graph.DeclareBuffer(passName, inputs.Bindless->GetMaterialGraphParamHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
                }
                if (inputs.Bindless->GetMaterialReliefHeapBuffer().IsValid()) {
                    ok = ok && graph.DeclareBuffer(passName, inputs.Bindless->GetMaterialReliefHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
                }
                for (nri::Descriptor* texSRV : inputs.Bindless->CollectActiveTextureSRVs()) {
                    if (texSRV) ok = ok && graph.DeclareRead(passName, texSRV);
                }
            }
        }
        return ok;
    }

    bool VisibilityBufferPass::RecordStage1Extract(RHI::RHICommandBuffer& commands,
                                                   const VisStage1ExtractDispatchInputs& inputs) {
        if (!IsValid() || !IsStage1ExtractAvailable() || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size() ||
            !inputs.VisBuffer || !inputs.VisBuffer->IsValid() ||
            !inputs.OutReceiverGeometricNormal || !inputs.OutReceiverGeometricNormal->IsValid() ||
            !inputs.OutReceiverLayerMask || !inputs.OutReceiverLayerMask->IsValid() ||
            inputs.Width == 0u || inputs.Height == 0u) {
            return false;
        }
        if (!m_PreparedFrame && !BeginFrame()) return false;
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool || !slot.Stage1ExtractSpace8Set || !slot.Stage1ExtractSpace2Set) return false;

        struct alignas(16) Stage1ExtractCBData {
            glm::mat4 ViewProjection{ 1.0f };
            glm::uvec4 DimsAndCount{ 0u, 0u, 0u, 0u };
            glm::vec4 TimeParams{ 0.0f, 0.0f, 0.0f, 0.0f };
        } cbData{};
        cbData.ViewProjection = inputs.ViewProjection;
        cbData.DimsAndCount = glm::uvec4(inputs.Width, inputs.Height, inputs.DrawRecordCount, 0u);
        cbData.TimeParams = glm::vec4(inputs.TimeSeconds, inputs.TimeSeconds, 0.0f, 0.0f);
        if (!slot.Stage1ExtractCB.UpdateData(&cbData, sizeof(cbData))) {
            return false;
        }

        const auto& recBuf = (inputs.DrawRecords && inputs.DrawRecords->IsValid()) ? *inputs.DrawRecords : slot.DrawRecordsBuffer;
        const auto& arenaBuf = (inputs.GeometryArena && inputs.GeometryArena->IsValid()) ? *inputs.GeometryArena : m_FallbackZeroUIntBuf;
        const auto& deformBuf = (inputs.DeformedArena && inputs.DeformedArena->IsValid()) ? *inputs.DeformedArena : m_FallbackZeroUIntBuf;
        const auto& vgPoolBuf = (inputs.VGPagePool && inputs.VGPagePool->IsValid()) ? *inputs.VGPagePool : arenaBuf;
        const auto& instBuf = (inputs.Instances && inputs.Instances->IsValid()) ? *inputs.Instances : m_FallbackZeroUIntBuf;
        const std::array<nri::Descriptor*, 1> space8TexSRVs = { inputs.VisBuffer->GetSRV() };
        const std::array<nri::Descriptor*, 5> space8BufSRVs = { arenaBuf.GetSRV(), instBuf.GetSRV(), recBuf.GetSRV(), deformBuf.GetSRV(), vgPoolBuf.GetSRV() };
        const std::array<nri::Descriptor*, 2> space2UAVs = {
            inputs.OutReceiverGeometricNormal->GetUAV(),
            inputs.OutReceiverLayerMask->GetUAV()
        };
        if (!pool->UpdateTextureRange(slot.Stage1ExtractSpace8Set, 0u, 0u, space8TexSRVs) ||
            !pool->UpdateBufferRange(slot.Stage1ExtractSpace8Set, 1u, 0u, space8BufSRVs) ||
            !pool->UpdateTextureRange(slot.Stage1ExtractSpace2Set, 0u, 0u, space2UAVs)) {
            return false;
        }

        commands.KeepAlive(slot.Stage1ExtractCB.AcquireLease());
        commands.KeepAlive(arenaBuf.AcquireLease());
        commands.KeepAlive(deformBuf.AcquireLease());
        commands.KeepAlive(vgPoolBuf.AcquireLease());
        commands.KeepAlive(instBuf.AcquireLease());
        commands.KeepAlive(recBuf.AcquireLease());

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Stage1ExtractLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Stage1ExtractSpace8Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Stage1ExtractSpace2Set, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(0u, slot.Stage1ExtractCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
        commands.SetPipeline(m_Stage1ExtractPSO);
        const uint32_t gx = (inputs.Width + 7u) / 8u;
        const uint32_t gy = (inputs.Height + 7u) / 8u;
        commands.Dispatch(gx, gy, 1u);

        if (!inputs.WPOExtractDispatches.empty() && IsStage1ExtractWPOAvailable() &&
            inputs.Bindless && inputs.Bindless->IsInitialized() &&
            slot.Stage1ExtractWPOSpace8Set && slot.Stage1ExtractWPOSpace2Set && slot.Stage1ExtractWPOSpace9Set) {
            bool hasLiveWPOPipeline = false;
            for (const auto& wpo : inputs.WPOExtractDispatches) {
                if (wpo.Pipeline && wpo.LayoutHash32 != 0u) {
                    hasLiveWPOPipeline = true;
                    break;
                }
            }
            if (hasLiveWPOPipeline) {
                if (!pool->UpdateTextureRange(slot.Stage1ExtractWPOSpace8Set, 0u, 0u, space8TexSRVs) ||
                    !pool->UpdateBufferRange(slot.Stage1ExtractWPOSpace8Set, 1u, 0u, space8BufSRVs) ||
                    !pool->UpdateTextureRange(slot.Stage1ExtractWPOSpace2Set, 0u, 0u, space2UAVs) ||
                    !inputs.Bindless->PopulateSpace9DescriptorSet(*pool, slot.Stage1ExtractWPOSpace9Set)) {
                    return false;
                }

                commands.TransitionTexture(inputs.OutReceiverGeometricNormal->GetNative(),
                                           RHI::RHIResourceLayout::ShaderResourceStorage,
                                           RHI::RHIResourceLayout::ShaderResourceStorage);
                commands.TransitionTexture(inputs.OutReceiverLayerMask->GetNative(),
                                           RHI::RHIResourceLayout::ShaderResourceStorage,
                                           RHI::RHIResourceLayout::ShaderResourceStorage);

                commands.KeepAlive(inputs.Bindless->GetMaterialHeapBuffer().AcquireLease());
                if (inputs.Bindless->GetMaterialGraphParamHeapBuffer().IsValid()) {
                    commands.KeepAlive(inputs.Bindless->GetMaterialGraphParamHeapBuffer().AcquireLease());
                }
                if (inputs.Bindless->GetMaterialReliefHeapBuffer().IsValid()) {
                    commands.KeepAlive(inputs.Bindless->GetMaterialReliefHeapBuffer().AcquireLease());
                }
                if (!inputs.WindCBV && slot.WindCB.IsValid()) {
                    commands.KeepAlive(slot.WindCB.AcquireLease());
                }

                commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Stage1ExtractWPOLayout);
                pool->Bind(commands.GetNative());
                RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Stage1ExtractWPOSpace8Set, nri::BindPoint::COMPUTE);
                RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Stage1ExtractWPOSpace2Set, nri::BindPoint::COMPUTE);
                RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 2u, slot.Stage1ExtractWPOSpace9Set, nri::BindPoint::COMPUTE);
                commands.SetRootDescriptor(0u, slot.Stage1ExtractCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
                commands.SetRootDescriptor(1u, inputs.WindCBV ? inputs.WindCBV : slot.WindCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);

                for (const auto& wpo : inputs.WPOExtractDispatches) {
                    if (!wpo.Pipeline || wpo.LayoutHash32 == 0u) continue;
                    const uint32_t wpoPush[4] = { wpo.LayoutHash32, 0u, 0u, 0u };
                    commands.KeepAlive(wpo.PipelineLease);
                    commands.SetPipeline(wpo.Pipeline);
                    commands.SetRootConstants(0u, wpoPush, sizeof(wpoPush), nri::BindPoint::COMPUTE);
                    commands.Dispatch(gx, gy, 1u);
                }
            }
        }
        return commands.IsRecording();
    }

} // namespace Kite
