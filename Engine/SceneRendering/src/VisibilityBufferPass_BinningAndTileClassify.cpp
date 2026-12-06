#include "VisibilityBufferPassInternal.hpp"

namespace Kite {
    using namespace Kite::Detail;

    bool VisibilityBufferPass::DeclareBinClassifyReads(RenderGraph& graph,
                                                       std::string_view classifyPassName,
                                                       const VisResolveDispatchInputs& inputs) const {
        if (!IsValid() || !m_BinningAvailable || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.BinArgsBuffer.IsValid() || !slot.BinTileListBuffer.IsValid() || !slot.BinTelemetryBuffer.IsValid()) {
            return false;
        }
        const auto& recordsBuf = inputs.DrawRecords ? *inputs.DrawRecords : slot.DrawRecordsBuffer;
        bool ok = graph.RequirePassFeatures(classifyPassName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::VisibilityResolve)) &&
                  graph.DeclareBuffer(classifyPassName, recordsBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
                  graph.DeclareBuffer(classifyPassName, slot.BinCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer) &&
                  graph.DeclareBuffer(classifyPassName, slot.BinArgsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisBinArgs") &&
                  graph.DeclareBuffer(classifyPassName, slot.BinTileListBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisBinTileList") &&
                  graph.DeclareBuffer(classifyPassName, slot.BinTelemetryBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisBinTelemetry") &&
                  graph.DeclareBuffer(classifyPassName, slot.WaveTelemetryBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisWaveTelemetry");
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (bindless.IsInitialized()) {
            ok = ok && graph.DeclareBuffer(classifyPassName, bindless.GetMaterialHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        return ok;
    }

    bool VisibilityBufferPass::DeclareBinnedIndirectBufferReads(RenderGraph& graph,
                                                                std::string_view passName) const {
        if (!IsValid() || !m_BinningAvailable || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        return graph.DeclareBuffer(passName, slot.BinArgsBuffer.AcquireLease(), RHI::RHIAccess::ArgumentBuffer,
                                   RenderGraph::Access::Read, true, "VisBinArgs") &&
               graph.DeclareBuffer(passName, slot.BinTileListBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                   RenderGraph::Access::Read, true, "VisBinTileList") &&
               graph.DeclareBuffer(passName, slot.BinTelemetryBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                   RenderGraph::Access::Read, true, "VisBinTelemetry");
    }

    bool VisibilityBufferPass::PrepareBinnedResolve(const VisResolveDispatchInputs& inputs,
                                                    uint32_t specializedBinCap,
                                                    uint32_t tileCapacityOverride,
                                                    uint32_t resolveBinModeFlags) {
        if (!IsValid() || !EnsureBinnedResolveInitialized()) {
            return false;
        }
        if (!m_PreparedFrame && !BeginFrame()) {
            return false;
        }
        if (m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];

        const uint32_t w = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.x));
        const uint32_t h = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.y));
        const uint32_t tileX = (w + kVisBinTileSize - 1u) / kVisBinTileSize;
        const uint32_t tileY = (h + kVisBinTileSize - 1u) / kVisBinTileSize;
        const uint32_t totalTiles = std::max(1u, tileX * tileY);
        const uint32_t effectiveTileCap = (tileCapacityOverride > 0u)
            ? tileCapacityOverride
            : std::max(m_Desc.BinningTileCapacity, totalTiles);

        if (!EnsureBinningSlotBuffers(slot, m_ActiveSlot, effectiveTileCap)) {
            return false;
        }

        const uint32_t resolveFlags = inputs.ResolveConstants.ConfigParams.y;
        uint32_t binFlags = 0u;
        if ((resolveFlags & kVisResolveFlagWriteReceiverOutputs) != 0u) {
            binFlags |= kVisBinClassifyFlagWriteEmptyClear;
        }
        if ((resolveFlags & kVisResolveFlagHasPrevCorrespondence) != 0u) {
            binFlags |= kVisBinClassifyFlagHasPrevCorr;
        }
        if ((resolveFlags & kVisResolveFlagWriteScratchAlphaMask) != 0u) {
            binFlags |= kVisBinClassifyFlagScratchAlpha;
        }
        if ((resolveFlags & kVisResolveFlagDepthOwnerCheck) != 0u) {
            binFlags |= kVisBinClassifyFlagDepthOwnerCheck;
        }
        if ((resolveFlags & kVisResolveFlagWriteReflectionOutputs) != 0u) {
            binFlags |= kVisBinClassifyFlagWriteReflection;
        }

        VisBinConstants binCB{};
        binCB.Width = w;
        binCB.Height = h;
        binCB.TileCountX = tileX;
        binCB.TileCountY = tileY;
        binCB.DrawRecordCount = inputs.ResolveConstants.ConfigParams.x;
        binCB.SpecializedBinCap = (specializedBinCap > 0u) ? specializedBinCap : effectiveTileCap;
        binCB.TotalTileCapacity = effectiveTileCap;
        binCB.Flags = binFlags;
        if (!slot.BinCB.UpdateData(&binCB, sizeof(binCB))) {
            m_BinningDiagnostic = "VIS_BINNING_PREPARE: failed uploading VisBinConstants.";
            return false;
        }

        uint32_t effectiveModeFlags = resolveBinModeFlags | kVisResolveBinFlagBinnedDispatch;
        if (!RHI::RHIDevice::Get().GetCapabilities().SupportsWaveOpsCompute) {
            effectiveModeFlags &= ~kVisResolveBinFlagEnableWave;
        }
        m_PreparedBinTileCapacity = effectiveTileCap;
        m_PreparedBinModeFlags = effectiveModeFlags;
        m_PreparedBinning = true;
        return true;
    }

    bool VisibilityBufferPass::RecordBinClassify(RHI::RHICommandBuffer& commands,
                                                 const VisResolveDispatchInputs& inputs,
                                                 RHI::RHIBindlessRegistry& bindless) {
        if (!IsValid() || !m_BinningAvailable || !m_PreparedBinning || !commands.IsRecording() ||
            m_ActiveSlot >= m_Slots.size() || !inputs.VisBuffer || !inputs.OutHDRColor || !bindless.IsInitialized()) {
            m_BinningDiagnostic = "VIS_BIN_CLASSIFY: missing initialized binning state or inputs.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        const auto& recBuf = inputs.DrawRecords ? *inputs.DrawRecords : slot.DrawRecordsBuffer;

        const std::array<nri::Descriptor*, 1> waveClearUAVs = { slot.WaveTelemetryBuffer.GetUAV() };
        if (!pool->UpdateBufferRange(slot.WaveClearSpace2Set, 0u, 0u, waveClearUAVs)) {
            m_BinningDiagnostic = "VIS_BIN_CLASSIFY: failed updating wave telemetry clear descriptor.";
            return false;
        }

        const std::array<nri::Descriptor*, 5> binSpace2UAVs = {
            inputs.OutHDRColor->GetUAV(),
            (inputs.OutReceiverNormal && inputs.OutReceiverNormal->IsValid()) ? inputs.OutReceiverNormal->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReceiverMaterial && inputs.OutReceiverMaterial->IsValid()) ? inputs.OutReceiverMaterial->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReceiverMotionValidity && inputs.OutReceiverMotionValidity->IsValid()) ? inputs.OutReceiverMotionValidity->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutCorrespondenceID && inputs.OutCorrespondenceID->IsValid()) ? inputs.OutCorrespondenceID->GetUAV() : m_FallbackUIntUAV.GetUAV()
        };
        const std::array<nri::Descriptor*, 3> binSpace2UAVBufs = {
            slot.BinArgsBuffer.GetUAV(),
            slot.BinTileListBuffer.GetUAV(),
            slot.BinTelemetryBuffer.GetUAV()
        };
        const std::array<nri::Descriptor*, 2> binSpace2ReflUAVs = {
            (inputs.OutReflectionEnvironment && inputs.OutReflectionEnvironment->IsValid()) ? inputs.OutReflectionEnvironment->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReflectionResponse && inputs.OutReflectionResponse->IsValid()) ? inputs.OutReflectionResponse->GetUAV() : m_FallbackFloatUAV.GetUAV()
        };
        const std::array<nri::Descriptor*, 1> binSpace2GBuf2UAVs = {
            (inputs.GBuffer[2] && inputs.GBuffer[2]->IsValid()) ? inputs.GBuffer[2]->GetUAV() : m_FallbackFloatUAV.GetUAV()
        };
        const std::array<nri::Descriptor*, 1> binSpace8Tex = { inputs.VisBuffer->GetSRV() };
        const std::array<nri::Descriptor*, 1> binSpace8Buf = { recBuf.GetSRV() };

        if (!pool->UpdateTextureRange(slot.BinningSpace2Set, 0u, 0u, binSpace2UAVs) ||
            !pool->UpdateBufferRange(slot.BinningSpace2Set, 1u, 0u, binSpace2UAVBufs) ||
            !pool->UpdateTextureRange(slot.BinningSpace2Set, 2u, 0u, binSpace2ReflUAVs) ||
            !pool->UpdateTextureRange(slot.BinningSpace2Set, 3u, 0u, binSpace2GBuf2UAVs) ||
            !pool->UpdateTextureRange(slot.BinningSpace8Set, 0u, 0u, binSpace8Tex) ||
            !pool->UpdateBufferRange(slot.BinningSpace8Set, 1u, 0u, binSpace8Buf) ||
            !pool->UpdateStructuredBuffer(slot.BinningSpace9Set, 0u, 0u, bindless.GetMaterialHeapBuffer().GetSRV())) {
            m_BinningDiagnostic = "VIS_BIN_CLASSIFY: failed updating binning descriptor sets.";
            return false;
        }

        commands.KeepAlive(slot.WaveTelemetryBuffer.AcquireLease());
        commands.KeepAlive(slot.BinCB.AcquireLease());
        commands.KeepAlive(slot.BinArgsBuffer.AcquireLease());
        commands.KeepAlive(slot.BinTileListBuffer.AcquireLease());
        commands.KeepAlive(slot.BinTelemetryBuffer.AcquireLease());
        commands.KeepAlive(recBuf.AcquireLease());
        commands.KeepAlive(bindless.GetMaterialHeapBuffer().AcquireLease());

        // Clear wave telemetry buffer first
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_WaveClearLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.WaveClearSpace2Set, nri::BindPoint::COMPUTE);
        commands.SetPipeline(m_WaveClearPSO);
        commands.Dispatch(1u, 1u, 1u);

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_BinningLayout);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.BinningSpace2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.BinningSpace8Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 2u, slot.BinningSpace9Set, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(0u, slot.BinCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);

        // 1. CSBinClear
        commands.SetPipeline(m_BinClearPSO);
        commands.Dispatch(1u, 1u, 1u);

        commands.TransitionBuffer(slot.BinArgsBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.BinTelemetryBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.BinTileListBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);

        // 2. CSBinClassify
        const uint32_t w = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.x));
        const uint32_t h = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.y));
        const uint32_t tileX = (w + kVisBinTileSize - 1u) / kVisBinTileSize;
        const uint32_t tileY = (h + kVisBinTileSize - 1u) / kVisBinTileSize;
        commands.SetPipeline(m_BinClassifyPSO);
        commands.Dispatch(tileX, tileY, 1u);

        commands.TransitionBuffer(slot.BinArgsBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.BinTelemetryBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.BinTileListBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);

        // 3. CSBinFinalize
        commands.SetPipeline(m_BinFinalizePSO);
        commands.Dispatch(1u, 1u, 1u);
        return true;
    }

    // =========================================================================
    // M37B-A0.1: VisDeferredLighting 8x8 Shading-Tile Classifier
    // =========================================================================
    bool VisibilityBufferPass::PrepareDeferredTileBinning(const VisResolveDispatchInputs& inputs,
                                                          uint32_t classifyFeatureFlags,
                                                          uint32_t tileCapacityOverride) {
        if (!IsValid() || !EnsureDeferredTileBinningInitialized()) {
            return false;
        }
        if (!m_PreparedFrame && !BeginFrame()) {
            return false;
        }
        if (m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];

        const uint32_t w = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.x));
        const uint32_t h = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.y));
        const uint32_t tileX = (w + kVisBinTileSize - 1u) / kVisBinTileSize;
        const uint32_t tileY = (h + kVisBinTileSize - 1u) / kVisBinTileSize;
        const uint32_t totalTiles = std::max(1u, tileX * tileY);
        const uint32_t effectiveTileCap = (tileCapacityOverride > 0u)
            ? tileCapacityOverride
            : std::max(m_Desc.BinningTileCapacity, totalTiles);

        if (!EnsureDeferredBinSlotBuffers(slot, m_ActiveSlot, effectiveTileCap)) {
            return false;
        }

        const uint32_t resolveFlags = inputs.ResolveConstants.ConfigParams.y;
        uint32_t defFlags = classifyFeatureFlags &
                            (kVisDeferredClassifyFlagForceExtendedGlobal |
                             kVisDeferredClassifyFlagCheckInstanceChannels);
        if ((resolveFlags & kVisResolveFlagWriteReceiverOutputs) != 0u) {
            defFlags |= kVisDeferredClassifyFlagWriteEmptyClear;
        }
        if ((resolveFlags & kVisResolveFlagWriteScratchAlphaMask) != 0u) {
            defFlags |= kVisDeferredClassifyFlagScratchAlpha;
        }
        if ((resolveFlags & kVisResolveFlagDepthOwnerCheck) != 0u) {
            defFlags |= kVisDeferredClassifyFlagDepthOwnerCheck;
        }
        if ((resolveFlags & kVisResolveFlagWriteReflectionOutputs) != 0u) {
            defFlags |= kVisDeferredClassifyFlagWriteReflection;
        }

        VisDeferredBinConstants cb{};
        cb.Width = w;
        cb.Height = h;
        cb.TileCountX = tileX;
        cb.TileCountY = tileY;
        cb.DrawRecordCount = inputs.ResolveConstants.ConfigParams.x;
        cb.TotalTileCapacity = effectiveTileCap;
        cb.Flags = defFlags;
        if (!slot.DeferredBinCB.UpdateData(&cb, sizeof(cb))) {
            m_DeferredBinningDiagnostic = "VIS_DEFERRED_BIN_PREPARE: failed uploading VisDeferredBinConstants.";
            return false;
        }

        m_PreparedDeferredTileCapacity = effectiveTileCap;
        m_PreparedDeferredBinning = true;
        return true;
    }

    bool VisibilityBufferPass::DeclareDeferredTileClassifyReads(RenderGraph& graph,
                                                                    std::string_view classifyPassName,
                                                                    const VisResolveDispatchInputs& inputs) const {
        if (!IsValid() || !m_DeferredBinningAvailable || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.DeferredBinArgsBuffer.IsValid() || !slot.DeferredBinTileListBuffer.IsValid() ||
            !slot.DeferredBinTelemetryBuffer.IsValid()) {
            return false;
        }
        const auto& instBuf = (inputs.Instances && inputs.Instances->IsValid()) ? *inputs.Instances : m_FallbackZeroUIntBuf;
        const auto& recBuf = (inputs.DrawRecords && inputs.DrawRecords->IsValid()) ? *inputs.DrawRecords : slot.DrawRecordsBuffer;
        bool ok = graph.RequirePassFeatures(classifyPassName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::VisibilityResolve)) &&
                  graph.DeclareBuffer(classifyPassName, slot.DeferredBinCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer) &&
                  graph.DeclareBuffer(classifyPassName, slot.DeferredBinArgsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisDefBinArgs") &&
                  graph.DeclareBuffer(classifyPassName, slot.DeferredBinTileListBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                      RenderGraph::Access::Write, false, "VisDefBinTileList") &&
                  graph.DeclareBuffer(classifyPassName, slot.DeferredBinTelemetryBuffer.AcquireLease(),
                                      RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::CopySource,
                                      RenderGraph::Access::Write, false, "VisDefBinTelemetry");
        if (slot.DeferredBinTelemetryReadback.IsValid()) {
            ok = ok && graph.DeclareBuffer(classifyPassName, slot.DeferredBinTelemetryReadback.AcquireLease(),
                                           RHI::RHIAccess::CopyDest, RenderGraph::Access::Write, false, "VisDefBinTelemetryRB");
        }
        if (instBuf.IsValid()) {
            ok = ok && graph.DeclareBuffer(classifyPassName, instBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        if (recBuf.IsValid()) {
            ok = ok && graph.DeclareBuffer(classifyPassName, recBuf.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        if (!inputs.VisBuffer || !inputs.VisBuffer->IsValid()) {
            ok = ok && graph.DeclareRead(classifyPassName, m_FallbackUIntSRV.GetSRV());
        }
        return ok;
    }

    bool VisibilityBufferPass::DeclareDeferredBinnedIndirectReads(RenderGraph& graph,
                                                                     std::string_view passName) const {
        if (!IsValid() || !m_DeferredBinningAvailable || m_ActiveSlot >= m_Slots.size()) {
            return false;
        }
        const auto& slot = m_Slots[m_ActiveSlot];
        return graph.DeclareBuffer(passName, slot.DeferredBinArgsBuffer.AcquireLease(), RHI::RHIAccess::ArgumentBuffer,
                                   RenderGraph::Access::Read, true, "VisDefBinArgs") &&
               graph.DeclareBuffer(passName, slot.DeferredBinTileListBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                   RenderGraph::Access::Read, true, "VisDefBinTileList") &&
               graph.DeclareBuffer(passName, slot.DeferredBinTelemetryBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                   RenderGraph::Access::Read, true, "VisDefBinTelemetry");
    }

    bool VisibilityBufferPass::RecordDeferredTileClassify(RHI::RHICommandBuffer& commands,
                                                          const VisResolveDispatchInputs& inputs) {
        if (!IsValid() || !m_DeferredBinningAvailable || !m_PreparedDeferredBinning || !commands.IsRecording() ||
            m_ActiveSlot >= m_Slots.size() || !inputs.OutHDRColor || !inputs.GBuffer[2] || !inputs.GBuffer[2]->IsValid()) {
            m_DeferredBinningDiagnostic = "VIS_DEFERRED_CLASSIFY: missing initialized binning state or inputs.";
            return false;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool || !slot.DeferredClassifySpace2Set || !slot.DeferredClassifySpace8Set) {
            return false;
        }

        const auto& instBuf = (inputs.Instances && inputs.Instances->IsValid()) ? *inputs.Instances : m_FallbackZeroUIntBuf;
        const auto& recBuf = (inputs.DrawRecords && inputs.DrawRecords->IsValid()) ? *inputs.DrawRecords : slot.DrawRecordsBuffer;

        const std::array<nri::Descriptor*, 1> dcHdrUAV = { inputs.OutHDRColor->GetUAV() };
        const std::array<nri::Descriptor*, 2> dcReflUAVs = {
            (inputs.OutReflectionEnvironment && inputs.OutReflectionEnvironment->IsValid()) ? inputs.OutReflectionEnvironment->GetUAV() : m_FallbackFloatUAV.GetUAV(),
            (inputs.OutReflectionResponse && inputs.OutReflectionResponse->IsValid()) ? inputs.OutReflectionResponse->GetUAV() : m_FallbackFloatUAV.GetUAV()
        };
        const std::array<nri::Descriptor*, 3> dcBinUAVs = {
            slot.DeferredBinArgsBuffer.GetUAV(),
            slot.DeferredBinTileListBuffer.GetUAV(),
            slot.DeferredBinTelemetryBuffer.GetUAV()
        };
        const std::array<nri::Descriptor*, 1> dcGBuf2SRV = { inputs.GBuffer[2]->GetSRV() };
        const std::array<nri::Descriptor*, 1> dcVisTex = {
            (inputs.VisBuffer && inputs.VisBuffer->IsValid()) ? inputs.VisBuffer->GetSRV() : m_FallbackUIntSRV.GetSRV()
        };
        const std::array<nri::Descriptor*, 2> dcSpace8Bufs = {
            instBuf.GetSRV(),
            recBuf.GetSRV()
        };

        if (!pool->UpdateTextureRange(slot.DeferredClassifySpace2Set, 0u, 0u, dcHdrUAV) ||
            !pool->UpdateTextureRange(slot.DeferredClassifySpace2Set, 1u, 0u, dcReflUAVs) ||
            !pool->UpdateBufferRange(slot.DeferredClassifySpace2Set, 2u, 0u, dcBinUAVs) ||
            !pool->UpdateTextureRange(slot.DeferredClassifySpace2Set, 3u, 0u, dcGBuf2SRV) ||
            !pool->UpdateTextureRange(slot.DeferredClassifySpace8Set, 0u, 0u, dcVisTex) ||
            !pool->UpdateBufferRange(slot.DeferredClassifySpace8Set, 1u, 0u, dcSpace8Bufs)) {
            m_DeferredBinningDiagnostic = "VIS_DEFERRED_CLASSIFY: failed updating descriptor sets.";
            return false;
        }

        commands.KeepAlive(slot.DeferredBinCB.AcquireLease());
        commands.KeepAlive(slot.DeferredBinArgsBuffer.AcquireLease());
        commands.KeepAlive(slot.DeferredBinTileListBuffer.AcquireLease());
        commands.KeepAlive(slot.DeferredBinTelemetryBuffer.AcquireLease());
        if (slot.DeferredBinTelemetryReadback.IsValid()) {
            commands.KeepAlive(slot.DeferredBinTelemetryReadback.AcquireLease());
        }
        commands.KeepAlive(instBuf.AcquireLease());
        commands.KeepAlive(recBuf.AcquireLease());

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_DeferredTileClassifyLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.DeferredClassifySpace2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.DeferredClassifySpace8Set, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(0u, slot.DeferredBinCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);

        // 1. CSDefBinClear
        commands.SetPipeline(m_DefBinClearPSO);
        commands.Dispatch(1u, 1u, 1u);

        commands.TransitionBuffer(slot.DeferredBinArgsBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.DeferredBinTelemetryBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.DeferredBinTileListBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);

        // 2. CSDefBinClassify
        const uint32_t w = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.x));
        const uint32_t h = std::max(1u, static_cast<uint32_t>(inputs.ResolveConstants.ViewportParams.y));
        const uint32_t tileX = (w + kVisBinTileSize - 1u) / kVisBinTileSize;
        const uint32_t tileY = (h + kVisBinTileSize - 1u) / kVisBinTileSize;
        commands.SetPipeline(m_DefBinClassifyPSO);
        commands.Dispatch(tileX, tileY, 1u);

        commands.TransitionBuffer(slot.DeferredBinArgsBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.DeferredBinTelemetryBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
        commands.TransitionBuffer(slot.DeferredBinTileListBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);

        // 3. CSDefBinFinalize
        commands.SetPipeline(m_DefBinFinalizePSO);
        commands.Dispatch(1u, 1u, 1u);

        if (slot.DeferredBinTelemetryReadback.IsValid()) {
            commands.TransitionBuffer(slot.DeferredBinTelemetryBuffer.GetNative(),
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIAccess::CopySource,
                                      RHI::RHIPipelineStage::ComputeShader,
                                      RHI::RHIPipelineStage::Copy);
            commands.CopyBuffer(*slot.DeferredBinTelemetryReadback.GetNative(), 0ull,
                                *slot.DeferredBinTelemetryBuffer.GetNative(), 0ull,
                                sizeof(VisDeferredTileTelemetry));
            commands.TransitionBuffer(slot.DeferredBinTelemetryBuffer.GetNative(),
                                      RHI::RHIAccess::CopySource,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::Copy,
                                      RHI::RHIPipelineStage::ComputeShader);
            slot.HasPendingDeferredTelemetryCopy = true;
        }
        return true;
    }

} // namespace Kite
