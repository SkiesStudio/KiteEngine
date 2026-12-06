#include <Kite/ClusterLightCuller.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <algorithm>
#include <cstring>

namespace Kite {

    bool ClusterLightCuller::Init(const ClusterLightCullerDesc& desc) {
        Shutdown();
        m_Desc = desc;
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources()) {
            m_Diagnostic = "CLUSTER_LIGHT_CULLER_INIT: RHI device unavailable.";
            return false;
        }

        const uint32_t slots = std::max(2u, desc.SlotCount);

        // Compute pipeline layout matching ClusterLightCull.hlsl
        // Set 0 (space2): u0..u6 StorageStructuredBuffers, t7..t8 StructuredBuffers, t9 Depth Texture
        nri::RootConstantDesc pushConst{ 0u, sizeof(PushConstants), nri::StageBits::COMPUTE_SHADER };
        nri::DescriptorRangeDesc space2Ranges[3]{};
        space2Ranges[0] = { 0u, 7u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER };
        space2Ranges[1] = { 7u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER };
        space2Ranges[2] = { 9u, 1u, nri::DescriptorType::TEXTURE, nri::StageBits::COMPUTE_SHADER,
                            nri::DescriptorRangeBits::PARTIALLY_BOUND };

        nri::DescriptorSetDesc space2Set{ 2u, space2Ranges, 3u };
        nri::PipelineLayoutDesc plDesc{};
        plDesc.rootRegisterSpace = 0u;
        plDesc.rootConstants = &pushConst;
        plDesc.rootConstantNum = 1u;
        plDesc.descriptorSets = &space2Set;
        plDesc.descriptorSetNum = 1u;
        plDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        if (!m_ComputeLayout.Init(plDesc)) {
            Shutdown();
            m_Diagnostic = "CLUSTER_LIGHT_CULLER_INIT: compute pipeline layout creation failed.";
            return false;
        }

        auto& compiler = RHI::RHIShaderCompiler::Get();
        if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) {
            Shutdown();
            m_Diagnostic = "CLUSTER_LIGHT_CULLER_INIT: shader compiler init failed.";
            return false;
        }
        const RHI::RHIShaderFormat fmt = (device.GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;

        RHI::LoadedShaderSource loaded;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("ClusterLightCull.hlsl", loaded, &loadErr)) {
            Shutdown();
            m_Diagnostic = "CLUSTER_LIGHT_CULLER_INIT: failed to load ClusterLightCull.hlsl: " + loadErr;
            return false;
        }

        auto compileCS = [&](const char* entry, RHI::RHIShaderBytecode& outBC) -> bool {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = loaded.Source;
            cd.SourcePath = loaded.VirtualPath;
            cd.IncludeDirs = loaded.IncludeDirs;
            cd.EntryPoint = entry;
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            const auto res = compiler.Compile(cd);
            if (!res.Success) {
                m_Diagnostic = "CLUSTER_LIGHT_CULLER_INIT: shader " + std::string(entry) + " failed: " + res.ErrorMessage;
                return false;
            }
            outBC = res.Bytecode;
            return true;
        };

        RHI::RHIShaderBytecode clearMaskBC, markMaskBC, countBC, scanBC, writeBC;
        if (!compileCS("ClusterClearActiveMaskCS", clearMaskBC) ||
            !compileCS("ClusterMarkActiveCS", markMaskBC) ||
            !compileCS("ClusterLightCountCS", countBC) ||
            !compileCS("ClusterLightScanBlocksCS", scanBC) ||
            !compileCS("ClusterLightWriteCS", writeBC)) {
            Shutdown();
            return false;
        }

        RHI::RHIComputePipelineDesc cp{};
        cp.Layout = &m_ComputeLayout;
        cp.ComputeShader = clearMaskBC;
        m_ClearMaskPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cp);
        cp.ComputeShader = markMaskBC;
        m_MarkMaskPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cp);
        cp.ComputeShader = countBC;
        m_CountPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cp);
        cp.ComputeShader = scanBC;
        m_ScanPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cp);
        cp.ComputeShader = writeBC;
        m_WritePSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(cp);
        if (!m_ClearMaskPSO || !m_MarkMaskPSO || !m_CountPSO || !m_ScanPSO || !m_WritePSO) {
            Shutdown();
            m_Diagnostic = "CLUSTER_LIGHT_CULLER_INIT: compute PSO creation failed.";
            return false;
        }

        RHI::RHIDescriptorRingDesc ringDesc{};
        ringDesc.PoolDesc.MaxDescriptorSets = 4u;
        ringDesc.PoolDesc.MaxTextures = 4u;
        ringDesc.PoolDesc.MaxStructuredBuffers = 8u;
        ringDesc.PoolDesc.MaxStorageStructuredBuffers = 16u;
        ringDesc.MinSlots = slots;
        ringDesc.MaxSlots = std::max(16u, slots);
        ringDesc.DebugName = desc.DebugName + "_Ring";
        if (!m_DescriptorRing.Init(ringDesc, [](RHI::RHIDescriptorPool&, std::vector<nri::DescriptorSet*>& setsOut) {
                setsOut.clear();
                return true;
            })) {
            Shutdown();
            m_Diagnostic = "CLUSTER_LIGHT_CULLER_INIT: descriptor ring init failed.";
            return false;
        }

        const ClusterLightHeader disabledHdr{};
        const uint32_t zeroCell[4]{ 0u, 0u, kClusterNoOverflow, 0u };
        const uint32_t zeroIndex = 0u;
        const ClusteredLightRecord zeroLight{};
        if (!m_DisabledHeaderBuffer.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(ClusterLightHeader), false, RHI::RHIMemoryLocation::HostUpload, desc.DebugName + "_DisHdr")) ||
            !m_DisabledGridBuffer.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(ClusterGridCell), false, RHI::RHIMemoryLocation::HostUpload, desc.DebugName + "_DisGrid")) ||
            !m_DisabledIndicesBuffer.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(uint32_t), false, RHI::RHIMemoryLocation::HostUpload, desc.DebugName + "_DisIdx")) ||
            !m_DisabledLightsBuffer.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(ClusteredLightRecord), false, RHI::RHIMemoryLocation::HostUpload, desc.DebugName + "_DisLights")) ||
            !m_DisabledHeaderBuffer.UpdateData(&disabledHdr, sizeof(disabledHdr)) ||
            !m_DisabledGridBuffer.UpdateData(zeroCell, sizeof(zeroCell)) ||
            !m_DisabledIndicesBuffer.UpdateData(&zeroIndex, sizeof(zeroIndex)) ||
            !m_DisabledLightsBuffer.UpdateData(&zeroLight, sizeof(zeroLight))) {
            Shutdown();
            m_Diagnostic = "CLUSTER_LIGHT_CULLER_INIT: disabled fallback buffer init failed.";
            return false;
        }

        {
            RHI::RHITextureDesc fbDepthDesc{};
            fbDepthDesc.Width = 1u;
            fbDepthDesc.Height = 1u;
            fbDepthDesc.Format = RHI::RHITextureFormat::R32_FLOAT;
            fbDepthDesc.Usage = RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopyDest;
            fbDepthDesc.DebugName = desc.DebugName + "_FallbackDepth";
            const float oneDepth = 1.0f;
            nri::TextureSubresourceUploadDesc sub{};
            sub.slices = &oneDepth;
            sub.sliceNum = 1u;
            sub.rowPitch = sizeof(float);
            sub.slicePitch = sizeof(float);
            nri::TextureUploadDesc up{};
            if (!m_FallbackDepthTex.Init(fbDepthDesc)) {
                Shutdown();
                return false;
            }
            up.texture = m_FallbackDepthTex.GetNative();
            up.subresources = &sub;
            up.planes = nri::PlaneBits::COLOR;
            up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::COMPUTE_SHADER };
            if (device.UploadData(&up, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
                Shutdown();
                return false;
            }
        }

        m_SlotScratch.resize(slots);
        const uint32_t initialClusters = 1920u / kClusterTileSizePx * (1080u / kClusterTileSizePx + 1u) * kClusterDepthSlices;
        const uint32_t initialIndices = std::max(4096u, desc.MaxTotalIndices);
        const uint32_t initialLights = std::min(std::max(64u, desc.MaxLights), kClusterMaxLights);
        for (size_t i = 0u; i < m_SlotScratch.size(); ++i) {
            if (!EnsureSlotCapacity(i, initialClusters, initialIndices, initialLights, desc.MaxLightsPerCluster)) {
                Shutdown();
                return false;
            }
        }

        m_Initialized = true;
        return true;
    }

    void ClusterLightCuller::Shutdown() {
        for (auto& sc : m_SlotScratch) {
            sc.HeaderBuffer.Shutdown();
            sc.LightsBuffer.Shutdown();
            sc.GridBuffer.Shutdown();
            sc.IndicesBuffer.Shutdown();
            sc.ScratchCountsBuffer.Shutdown();
            sc.BlockSumsBuffer.Shutdown();
            sc.TelemetryBuffer.Shutdown();
            sc.ScratchIndicesBuffer.Shutdown();
            sc.ActiveClusterMaskBuffer.Shutdown();
            sc.Space2Set = nullptr;
            sc.ClusterCapacity = 0u;
            sc.IndexCapacity = 0u;
            sc.LightCapacity = 0u;
            sc.ScratchIndexCapacity = 0u;
            sc.MaskWordCapacity = 0u;
        }
        m_SlotScratch.clear();
        m_DisabledHeaderBuffer.Shutdown();
        m_DisabledGridBuffer.Shutdown();
        m_DisabledIndicesBuffer.Shutdown();
        m_DisabledLightsBuffer.Shutdown();
        m_FallbackDepthTex.Shutdown();
        m_DescriptorRing.Shutdown();
        m_ClearMaskPSO = nullptr;
        m_MarkMaskPSO = nullptr;
        m_CountPSO = nullptr;
        m_ScanPSO = nullptr;
        m_WritePSO = nullptr;
        m_ComputeLayout.Shutdown();
        m_LastLights.clear();
        m_DepthTexture = nullptr;
        m_DepthGraphResource = UINT32_MAX;
        m_DepthWidth = 0u;
        m_DepthHeight = 0u;
        m_ActiveSlot = 0u;
        m_GridGeneration = 0u;
        m_ActiveClusterCount = 0u;
        m_ActiveBlockCount = 0u;
        m_Prepared = false;
        m_Initialized = false;
    }

    bool ClusterLightCuller::EnsureSlotCapacity(size_t slotIdx, uint32_t clusterCount, uint32_t indexCount,
                                                uint32_t lightCount, uint32_t maxPerCluster) {
        if (slotIdx >= m_SlotScratch.size()) return false;
        SlotScratch& sc = m_SlotScratch[slotIdx];
        const uint32_t reqClusters = std::clamp(clusterCount, 256u, kClusterMaxClusters);
        const uint32_t reqIndices = std::max(1024u, indexCount);
        const uint32_t reqLights = std::max(64u, lightCount);
        const uint32_t reqScratchIndices = std::max(1024u, reqClusters * std::max(1u, maxPerCluster));
        const uint32_t reqMaskWords = std::max(8u, (reqClusters + 31u) / 32u);

        if (!sc.HeaderBuffer.IsValid()) {
            if (!sc.HeaderBuffer.Init(RHI::RHIBufferDesc::Structured(
                    1u, sizeof(ClusterLightHeader), false, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_Hdr_" + std::to_string(slotIdx)))) {
                return false;
            }
        }
        if (!sc.BlockSumsBuffer.IsValid()) {
            if (!sc.BlockSumsBuffer.Init(RHI::RHIBufferDesc::Structured(
                    256u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_Blk_" + std::to_string(slotIdx)))) {
                return false;
            }
        }
        if (!sc.TelemetryBuffer.IsValid()) {
            if (!sc.TelemetryBuffer.Init(RHI::RHIBufferDesc::Structured(
                    8u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_Tel_" + std::to_string(slotIdx)))) {
                return false;
            }
        }
        if (sc.LightCapacity < reqLights) {
            const uint32_t newCap = std::max(reqLights, sc.LightCapacity * 2u);
            if (!sc.LightsBuffer.Init(RHI::RHIBufferDesc::Structured(
                    newCap, sizeof(ClusteredLightRecord), false, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_Lights_" + std::to_string(slotIdx)))) {
                return false;
            }
            sc.LightCapacity = newCap;
        }
        if (sc.ClusterCapacity < reqClusters) {
            const uint32_t newCap = std::min(kClusterMaxClusters, std::max(reqClusters, sc.ClusterCapacity * 2u));
            if (!sc.GridBuffer.Init(RHI::RHIBufferDesc::Structured(
                    newCap, sizeof(ClusterGridCell), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_Grid_" + std::to_string(slotIdx))) ||
                !sc.ScratchCountsBuffer.Init(RHI::RHIBufferDesc::Structured(
                    newCap, sizeof(uint32_t) * 4u, true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_Scr_" + std::to_string(slotIdx)))) {
                return false;
            }
            sc.ClusterCapacity = newCap;
        }
        if (sc.IndexCapacity < reqIndices) {
            const uint32_t newCap = std::max(reqIndices, sc.IndexCapacity * 2u);
            if (!sc.IndicesBuffer.Init(RHI::RHIBufferDesc::Structured(
                    newCap, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_Idx_" + std::to_string(slotIdx)))) {
                return false;
            }
            sc.IndexCapacity = newCap;
        }
        if (sc.ScratchIndexCapacity < reqScratchIndices) {
            const uint32_t newCap = std::max(reqScratchIndices, sc.ScratchIndexCapacity * 2u);
            if (!sc.ScratchIndicesBuffer.Init(RHI::RHIBufferDesc::Structured(
                    newCap, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_ScrIdx_" + std::to_string(slotIdx)))) {
                return false;
            }
            sc.ScratchIndexCapacity = newCap;
        }
        if (sc.MaskWordCapacity < reqMaskWords) {
            const uint32_t newCap = std::max(reqMaskWords, sc.MaskWordCapacity * 2u);
            if (!sc.ActiveClusterMaskBuffer.Init(RHI::RHIBufferDesc::Structured(
                    newCap, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_Mask_" + std::to_string(slotIdx)))) {
                return false;
            }
            sc.MaskWordCapacity = newCap;
        }
        return true;
    }

    bool ClusterLightCuller::PrepareFromWorld(const RenderWorld& world,
                                              const glm::mat4& viewMatrix,
                                              const glm::mat4& projMatrixZO,
                                              uint32_t width,
                                              uint32_t height,
                                              float nearClip,
                                              float farClip,
                                              bool enabled,
                                              float viewportOriginX,
                                              float viewportOriginY,
                                              std::optional<uint32_t> overrideMaxPerCluster,
                                              std::optional<uint32_t> overrideMaxTotalIndices,
                                              const LightProfileResolver* profileResolver) {
        if (!IsValid()) return false;
        uint32_t globalDirCount = 0u;
        m_LastLights = PackClusteredLightsFromWorld(world, viewMatrix, globalDirCount, m_Desc.MaxLights, profileResolver);
        const uint32_t gen = ++m_GridGeneration;
        const uint32_t maxPerCluster = overrideMaxPerCluster.value_or(m_Desc.MaxLightsPerCluster);
        const uint32_t maxTotal = overrideMaxTotalIndices.value_or(m_Desc.MaxTotalIndices);
        ClusterLightHeader hdr = BuildClusterLightHeader(
            viewMatrix, projMatrixZO, width, height, nearClip, farClip,
            static_cast<uint32_t>(m_LastLights.size()), globalDirCount, gen, enabled,
            m_Desc.TileSizePx, m_Desc.DepthSlices, maxPerCluster, maxTotal,
            viewportOriginX, viewportOriginY);
        return PrepareFromLights(hdr, m_LastLights);
    }

    bool ClusterLightCuller::PrepareFromLights(const ClusterLightHeader& header,
                                               std::span<const ClusteredLightRecord> lights) {
        if (!IsValid()) return false;
        if (!m_DescriptorRing.EnsureIdleSlot(false)) {
            m_Diagnostic = "CLUSTER_LIGHT_CULLER_PREPARE: no idle ring slot.";
            return false;
        }

        const size_t slotIdx = m_DescriptorRing.GetActiveSlotIndex();
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;
        if (slotIdx >= m_SlotScratch.size()) {
            m_SlotScratch.resize(slotIdx + 1u);
        }

        const uint32_t totalClusters = std::clamp(
            header.GridDims.x * header.GridDims.y * header.GridDims.z, 1u, kClusterMaxClusters);
        const uint32_t maxPerCluster = std::max(1u, header.CapacityParams.x);
        const uint32_t maxTotalIndices = std::max(1u, header.CapacityParams.y);
        const uint32_t lightCount = std::min(static_cast<uint32_t>(lights.size()), m_Desc.MaxLights);

        if (!EnsureSlotCapacity(slotIdx, totalClusters, maxTotalIndices, std::max(1u, lightCount), maxPerCluster)) {
            m_Diagnostic = "CLUSTER_LIGHT_CULLER_PREPARE: failed resizing slot buffers.";
            return false;
        }

        SlotScratch& sc = m_SlotScratch[slotIdx];
        m_ActiveHeader = header;
        m_ActiveHeader.LightAndMode.x = lightCount;
        m_ActiveHeader.CapacityParams.w = totalClusters;
        if ((m_ActiveHeader.LightAndMode.y & kClusterModeEnabled) != 0u) {
            if (m_DepthTexture && m_DepthTexture->IsValid() && m_DepthTexture->GetSRV()) {
                m_ActiveHeader.LightAndMode.y |= kClusterModeDepthActiveMask;
                m_DepthWidth = m_DepthTexture->GetWidth();
                m_DepthHeight = m_DepthTexture->GetHeight();
            } else {
                m_ActiveHeader.LightAndMode.y &= ~kClusterModeDepthActiveMask;
                m_DepthWidth = 0u;
                m_DepthHeight = 0u;
            }
            if (!m_EnableTelemetry) {
                m_ActiveHeader.LightAndMode.y |= kClusterModeDisableTelemetry;
            } else {
                m_ActiveHeader.LightAndMode.y &= ~kClusterModeDisableTelemetry;
            }
        }
        if (m_ActiveHeader.LightAndMode.w == 0u) {
            m_ActiveHeader.LightAndMode.w = ++m_GridGeneration;
        }

        if (!sc.HeaderBuffer.UpdateData(&m_ActiveHeader, sizeof(m_ActiveHeader))) return false;
        if (lightCount > 0u) {
            if (!sc.LightsBuffer.UpdateData(lights.data(), static_cast<uint64_t>(lightCount) * sizeof(ClusteredLightRecord))) {
                return false;
            }
        } else {
            const ClusteredLightRecord zero{};
            if (!sc.LightsBuffer.UpdateData(&zero, sizeof(zero))) return false;
        }

        if (!sc.Space2Set) sc.Space2Set = pool->AllocateDescriptorSet(m_ComputeLayout, 0u);
        if (!sc.Space2Set) return false;

        nri::Descriptor* depthSRV = (m_DepthTexture && m_DepthTexture->IsValid() && m_DepthTexture->GetSRV())
            ? m_DepthTexture->GetSRV()
            : m_FallbackDepthTex.GetSRV();
        const bool updOk =
            pool->UpdateBufferRange(sc.Space2Set, 0u, 0u, {
                sc.GridBuffer.GetUAV(),
                sc.IndicesBuffer.GetUAV(),
                sc.ScratchCountsBuffer.GetUAV(),
                sc.BlockSumsBuffer.GetUAV(),
                sc.TelemetryBuffer.GetUAV(),
                sc.ScratchIndicesBuffer.GetUAV(),
                sc.ActiveClusterMaskBuffer.GetUAV()
            }) &&
            pool->UpdateBufferRange(sc.Space2Set, 1u, 0u, {
                sc.HeaderBuffer.GetSRV(),
                sc.LightsBuffer.GetSRV()
            }) &&
            pool->UpdateTexture(sc.Space2Set, 2u, 0u, depthSRV);
        if (!updOk) {
            m_Diagnostic = "CLUSTER_LIGHT_CULLER_PREPARE: descriptor update failed.";
            return false;
        }

        m_ActiveSlot = slotIdx;
        m_ActiveClusterCount = totalClusters;
        m_ActiveBlockCount = std::max(1u, (totalClusters + 255u) / 256u);
        m_Prepared = true;
        return true;
    }

    bool ClusterLightCuller::DeclareCullPass(RenderGraph& graph, std::string_view passName) const {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        const SlotScratch& sc = m_SlotScratch[m_ActiveSlot];
        std::vector<RenderGraph::Use> texUses;
        nri::Descriptor* depthSRV = nullptr;
        if ((m_ActiveHeader.LightAndMode.y & kClusterModeDepthActiveMask) != 0u &&
            m_DepthGraphResource != UINT32_MAX) {
            texUses.push_back({m_DepthGraphResource, RHI::RHIResourceLayout::ShaderResource});
        } else {
            depthSRV = (m_DepthTexture && m_DepthTexture->IsValid() && m_DepthTexture->GetSRV())
                ? m_DepthTexture->GetSRV()
                : m_FallbackDepthTex.GetSRV();
        }
        graph.AddPass(std::string(passName), RenderGraph::PassQueue::AsyncCompute, std::move(texUses));
        if (depthSRV && !graph.DeclareRead(passName, depthSRV)) {
            return false;
        }
        return
            graph.RequirePassFeatures(passName,
                M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::ClusterLightCulling)) &&
            graph.DeclareBuffer(passName, sc.HeaderBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
            graph.DeclareBuffer(passName, sc.LightsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::ClusterGridOffsetsCounts,
                                                sc.GridBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                                RenderGraph::Access::Write, false) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::ClusterLightIndices,
                                                sc.IndicesBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                                RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.ScratchCountsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.BlockSumsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.TelemetryBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.ScratchIndicesBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                RenderGraph::Access::Write, false) &&
            graph.DeclareBuffer(passName, sc.ActiveClusterMaskBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage,
                                RenderGraph::Access::Write, false);
    }

    bool ClusterLightCuller::DeclareConsumerReads(RenderGraph& graph, std::string_view passName, bool activeClustered) const {
        if (!IsValid()) return false;
        if (!activeClustered) {
            return graph.DeclareBuffer(passName, m_DisabledHeaderBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
                   graph.DeclareBuffer(passName, m_DisabledGridBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
                   graph.DeclareBuffer(passName, m_DisabledIndicesBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
                   graph.DeclareBuffer(passName, m_DisabledLightsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        }
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        const SlotScratch& sc = m_SlotScratch[m_ActiveSlot];
        return
            graph.DeclareBuffer(passName, sc.HeaderBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::ClusterGridOffsetsCounts,
                                                sc.GridBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                RenderGraph::Access::Read, true) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::ClusterLightIndices,
                                                sc.IndicesBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                RenderGraph::Access::Read, true) &&
            graph.DeclareBuffer(passName, sc.LightsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
    }

    bool ClusterLightCuller::RecordCull(RHI::RHICommandBuffer& commands) {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        auto* pool = m_DescriptorRing.GetActivePool();
        const SlotScratch& sc = m_SlotScratch[m_ActiveSlot];
        if (!pool || !sc.Space2Set) return false;

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_ComputeLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, sc.Space2Set, nri::BindPoint::COMPUTE);

        PushConstants push{};
        push.TotalClusters = m_ActiveClusterCount;
        push.BlockCount = m_ActiveBlockCount;
        push.ModeFlags = m_ActiveHeader.LightAndMode.y;
        commands.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);

        RHI::RHIBarrierGroup uavBarrier;
        uavBarrier.AddGlobal({ RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                               RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader });

        if ((push.ModeFlags & kClusterModeDepthActiveMask) != 0u && m_DepthWidth > 0u && m_DepthHeight > 0u) {
            const uint32_t maskWords = std::max(1u, (m_ActiveClusterCount + 31u) / 32u);
            commands.SetPipeline(m_ClearMaskPSO);
            commands.Dispatch((maskWords + 255u) / 256u, 1u, 1u);
            commands.PipelineBarrier(uavBarrier);

            commands.SetPipeline(m_MarkMaskPSO);
            commands.Dispatch((m_DepthWidth + 7u) / 8u, (m_DepthHeight + 7u) / 8u, 1u);
            commands.PipelineBarrier(uavBarrier);
        }

        commands.SetPipeline(m_CountPSO);
        commands.Dispatch(m_ActiveBlockCount, 1u, 1u);
        commands.PipelineBarrier(uavBarrier);

        commands.SetPipeline(m_ScanPSO);
        commands.Dispatch(1u, 1u, 1u);
        commands.PipelineBarrier(uavBarrier);

        commands.SetPipeline(m_WritePSO);
        commands.Dispatch(m_ActiveBlockCount, 1u, 1u);

        RHI::RHIBarrierGroup postCullBarrier;
        postCullBarrier.AddGlobal({
            RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIAccess::ShaderResourceRead | RHI::RHIAccess::CopySource,
            RHI::RHIPipelineStage::ComputeShader,
            RHI::RHIPipelineStage::FragmentShader | RHI::RHIPipelineStage::ComputeShader | RHI::RHIPipelineStage::Copy
        });
        commands.PipelineBarrier(postCullBarrier);
        return commands.IsRecording();
    }

    void ClusterLightCuller::StampCompletion(RHI::RHICompletionToken token) {
        m_DescriptorRing.StampActiveCompletion(token);
        m_DepthTexture = nullptr;
        m_DepthGraphResource = UINT32_MAX;
        m_DepthWidth = 0u;
        m_DepthHeight = 0u;
        m_Prepared = false;
    }

    const RHI::RHIBuffer* ClusterLightCuller::GetActiveClusterMaskBuffer() const {
        return (m_ActiveSlot < m_SlotScratch.size()) ? &m_SlotScratch[m_ActiveSlot].ActiveClusterMaskBuffer : nullptr;
    }

    nri::Descriptor* ClusterLightCuller::GetActiveHeaderSRV() const {
        return (m_Prepared && m_ActiveSlot < m_SlotScratch.size()) ? m_SlotScratch[m_ActiveSlot].HeaderBuffer.GetSRV() : nullptr;
    }
    nri::Descriptor* ClusterLightCuller::GetActiveGridSRV() const {
        return (m_Prepared && m_ActiveSlot < m_SlotScratch.size()) ? m_SlotScratch[m_ActiveSlot].GridBuffer.GetSRV() : nullptr;
    }
    nri::Descriptor* ClusterLightCuller::GetActiveIndicesSRV() const {
        return (m_Prepared && m_ActiveSlot < m_SlotScratch.size()) ? m_SlotScratch[m_ActiveSlot].IndicesBuffer.GetSRV() : nullptr;
    }
    nri::Descriptor* ClusterLightCuller::GetActiveLightsSRV() const {
        return (m_Prepared && m_ActiveSlot < m_SlotScratch.size()) ? m_SlotScratch[m_ActiveSlot].LightsBuffer.GetSRV() : nullptr;
    }
    const RHI::RHIBuffer* ClusterLightCuller::GetActiveGridBuffer() const {
        return (m_ActiveSlot < m_SlotScratch.size()) ? &m_SlotScratch[m_ActiveSlot].GridBuffer : nullptr;
    }
    const RHI::RHIBuffer* ClusterLightCuller::GetActiveIndicesBuffer() const {
        return (m_ActiveSlot < m_SlotScratch.size()) ? &m_SlotScratch[m_ActiveSlot].IndicesBuffer : nullptr;
    }
    const RHI::RHIBuffer* ClusterLightCuller::GetActiveTelemetryBuffer() const {
        return (m_ActiveSlot < m_SlotScratch.size()) ? &m_SlotScratch[m_ActiveSlot].TelemetryBuffer : nullptr;
    }

} // namespace Kite
