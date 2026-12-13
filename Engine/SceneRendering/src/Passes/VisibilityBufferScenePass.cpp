#include "VisibilityBufferScenePassInternal.hpp"
#include <bit>

namespace Kite::Passes {
    using namespace Kite::RHI;
    using namespace Kite::Passes::Detail;


    VisibilityBufferScenePass::VisibilityBufferScenePass()
        : m_DAGSelectStage(*this),
          m_Phase1CullStage(*this),
          m_RasterStage(*this),
          m_HiZMaxStage(*this),
          m_Phase2RetestStage(*this),
          m_Phase2RasterStage(*this),
          m_SWRasterStage(*this),
          m_DepthExportStage(*this),
          m_Stage1ExtractStage(*this),
          m_BinClassifyStage(*this),
          m_MaterialEvaluateStage(*this),
          m_DeferredTileClassifyStage(*this),
          m_DeferredLightingStage(*this),
          m_CompositeStage(*this),
          m_NaniteVisualizeStage(*this) {}

    VisibilityBufferScenePass::~VisibilityBufferScenePass() {
        Shutdown();
    }

    bool VisibilityBufferScenePass::EnsureCullerInitialized(uint32_t cullIdx) {
        if (cullIdx >= m_Cullers.size()) return false;
        const uint32_t cap = std::max(32768u, m_DAGSelector.GetMaxOutputClusters());
        if (m_Cullers[cullIdx].IsValid()) return m_Cullers[cullIdx].EnsureCapacity(cap, cap);
        GPUClusterCullerDesc cullerDesc{};
        cullerDesc.MaxCandidates = cap;
        cullerDesc.MaxDrawCount = cap;
        cullerDesc.RequestedCountMode = RHIIndirectCountMode::Auto;
        cullerDesc.FrameSlotCount = 3u;
        cullerDesc.DebugName = "SceneVisClusterCuller_" + std::to_string(cullIdx);
        return m_Cullers[cullIdx].Init(cullerDesc);
    }

    bool VisibilityBufferScenePass::EnsureWPOCullerInitialized(uint32_t wpoIdx) {
        if (wpoIdx >= m_WPOCullers.size()) return false;
        const uint32_t cap = std::max(32768u, m_DAGSelector.GetMaxOutputClusters());
        if (m_WPOCullers[wpoIdx].IsValid()) return m_WPOCullers[wpoIdx].EnsureCapacity(cap, cap);
        GPUClusterCullerDesc cullerDesc{};
        cullerDesc.MaxCandidates = cap;
        cullerDesc.MaxDrawCount = cap;
        cullerDesc.RequestedCountMode = RHIIndirectCountMode::Auto;
        cullerDesc.FrameSlotCount = 3u;
        cullerDesc.DebugName = "SceneVisWPOCuller_" + std::to_string(wpoIdx);
        return m_WPOCullers[wpoIdx].Init(cullerDesc);
    }

    bool VisibilityBufferScenePass::EnsureDeformedCullerInitialized(uint32_t deformIdx) {
        if (deformIdx >= m_DeformedCullers.size()) return false;
        const uint32_t cap = std::max(32768u, m_DAGSelector.GetMaxOutputClusters());
        if (m_DeformedCullers[deformIdx].IsValid()) return m_DeformedCullers[deformIdx].EnsureCapacity(cap, cap);
        GPUClusterCullerDesc cullerDesc{};
        cullerDesc.MaxCandidates = cap;
        cullerDesc.MaxDrawCount = cap;
        cullerDesc.RequestedCountMode = RHIIndirectCountMode::Auto;
        cullerDesc.FrameSlotCount = 3u;
        cullerDesc.DebugName = "SceneVisDeformedCuller_" + std::to_string(deformIdx);
        return m_DeformedCullers[deformIdx].Init(cullerDesc);
    }

    bool VisibilityBufferScenePass::Init() {
        Shutdown();
        auto& device = RHIDevice::Get();
        if (!device.CanCreateResources()) {
            return false;
        }
        m_DeviceEpoch = device.GetEpoch();
        if (!m_Pass.Init({ 3u, 32768u, "SceneVisibilityBufferPass", true })) {
            Shutdown();
            return false;
        }
        GPUClusterDAGSelectorDesc dagDesc{};
        dagDesc.MaxInstances = 8192u;
        dagDesc.MaxOutputClusters = 32768u;
        dagDesc.RequestedCountMode = RHIIndirectCountMode::Auto;
        dagDesc.FrameSlotCount = 3u;
        dagDesc.DebugName = "SceneVisDAGSelector";
        if (!m_DAGSelector.Init(dagDesc)) {
            Shutdown();
            return false;
        }
        if (!EnsureCullerInitialized(1u)) {
            Shutdown();
            return false;
        }
        if (!InitCompositeResources()) {
            Shutdown();
            return false;
        }

        const auto& caps = device.GetCapabilities();
        if (caps.SupportsShaderModel66 &&
            (caps.SupportsInt64BufferAtomics || (caps.SupportsInt64ImageAtomics && caps.SupportsR64UIntStorageTexture))) {
            const std::vector<uint8_t> zeros(sizeof(GPUInstanceData), 0u);
            if (!m_SWRasterDummyBuffer.Init(RHIBufferDesc::Structured(
                    1u, static_cast<uint32_t>(sizeof(GPUInstanceData)), false, RHIMemoryLocation::HostUpload,
                    "SceneVisSWRasterDummy"), zeros.data())) {
                Shutdown();
                return false;
            }
            VisBufferSWRasterizerDesc swDesc{};
            swDesc.FrameSlotCount = 3u;
            swDesc.PreferredPath = VisBuffer64StoragePath::Auto;
            swDesc.EnableStats = true;
            swDesc.DebugName = "SceneVisSWRasterizer";
            m_SWRasterAvailable = m_SWRasterizer.Init(swDesc) && m_SWRasterizer.HasDepthExportPipelines();
            if (!m_SWRasterAvailable) {
                KITE_CORE_WARN("VisibilityBufferScenePass: SW Rasterizer64 disabled ({0})", m_SWRasterizer.GetDiagnostic());
                m_SWRasterizer.Shutdown();
            }
        }
        m_NaniteVisualizeAvailable = m_NaniteVisualizePass.Init({ 3u, "SceneNaniteVisualize" });
        if (!m_NaniteVisualizeAvailable) {
            KITE_CORE_WARN("VisibilityBufferScenePass: NaniteVisualizePass disabled ({0})", m_NaniteVisualizePass.GetDiagnostic());
            m_NaniteVisualizePass.Shutdown();
        }
        return true;
    }

    bool VisibilityBufferScenePass::InitCompositeResources() {
        auto& device = RHIDevice::Get();
        auto& compiler = RHIShaderCompiler::Get();
        if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) return false;
        const auto fmt = (device.GetBackend() == RHIType::Vulkan)
            ? RHIShaderFormat::SPIRV
            : RHIShaderFormat::DXIL;

        RHIShaderCompileDesc cd{};
        cd.Source = kVisCompositeShaderHLSL;
        cd.SourcePath = "VisBufferComposite.hlsl";
        cd.Format = fmt;
        cd.Stage = RHIShaderStage::Vertex;
        cd.EntryPoint = "VSMain";
        const auto vs = compiler.Compile(cd);
        cd.Stage = RHIShaderStage::Fragment;
        cd.EntryPoint = "PSMain";
        const auto ps = compiler.Compile(cd);
        if (!vs.Success || !ps.Success || !vs.Bytecode.IsValid() || !ps.Bytecode.IsValid()) {
            return false;
        }
        m_CompositeVS = vs.Bytecode;
        m_CompositePS = ps.Bytecode;

        if (!m_CompositeSampler.Init(RHISamplerDesc::Point(RHIAddressMode::ClampToEdge))) {
            return false;
        }
        nri::DescriptorRangeDesc ranges[2]{};
        ranges[0] = { 0u, 1u, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };
        ranges[1] = { 0u, 1u, nri::DescriptorType::SAMPLER, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };
        nri::DescriptorSetDesc setDesc{ 1u, ranges, 2u };
        nri::PipelineLayoutDesc plDesc{};
        plDesc.rootRegisterSpace = 0u;
        plDesc.descriptorSets = &setDesc;
        plDesc.descriptorSetNum = 1u;
        plDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        if (!m_CompositeLayout.Init(plDesc)) {
            return false;
        }

        RHIDescriptorRingDesc ringDesc{};
        ringDesc.MinSlots = 3u;
        ringDesc.MaxSlots = 6u;
        ringDesc.PoolDesc.MaxDescriptorSets = 8u;
        ringDesc.PoolDesc.MaxTextures = 8u;
        ringDesc.PoolDesc.MaxSamplers = 8u;
        ringDesc.DebugName = "VisCompositeDescRing";
        if (!m_CompositeRing.Init(ringDesc)) {
            return false;
        }
        m_CompositeSets.resize(m_CompositeRing.GetSlotCount(), nullptr);
        for (size_t i = 0u; i < m_CompositeSets.size(); ++i) {
            if (!m_CompositeRing.EnsureIdleSlot(i > 0u)) return false;
            auto* pool = m_CompositeRing.GetActivePool();
            const size_t idx = m_CompositeRing.GetActiveSlotIndex();
            m_CompositeSets[idx] = pool ? pool->AllocateDescriptorSet(m_CompositeLayout, 0u) : nullptr;
            if (!m_CompositeSets[idx] || !pool->UpdateSampler(m_CompositeSets[idx], 1u, 0u, m_CompositeSampler.GetNative())) {
                return false;
            }
        }
        m_CompositeReady = true;
        return true;
    }

    nri::Pipeline* VisibilityBufferScenePass::GetOrCreateCompositePipeline(nri::Format colorFormat) {
        if (!m_CompositeReady) return nullptr;
        const uint32_t key = static_cast<uint32_t>(colorFormat);
        if (auto it = m_CompositePSOs.find(key); it != m_CompositePSOs.end()) {
            return it->second;
        }
        RHIGraphicsPipelineDesc gfx{};
        gfx.Layout = &m_CompositeLayout;
        gfx.Shaders = { m_CompositeVS, m_CompositePS };
        gfx.Rasterizer.CullMode = nri::CullMode::NONE;
        gfx.DepthStencil.DepthTestEnable = false;
        gfx.DepthStencil.DepthWriteEnable = false;
        gfx.ColorAttachments = { RHIBlendAttachmentDesc::AlphaBlend() };
        gfx.ColorAttachmentFormats = { colorFormat };
        gfx.SampleCount = 1u;
        nri::Pipeline* pso = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
        if (pso) {
            m_CompositePSOs.emplace(key, pso);
        }
        return pso;
    }

    void VisibilityBufferScenePass::ClearBindlessCaches(RHICompletionToken retirementToken, bool registryAlive) {
        if (registryAlive) {
            auto& reg = RHIBindlessRegistry::Get();
            if (reg.IsInitialized() && reg.GetInitGeneration() == m_BindlessInitGeneration) {
                for (auto& [hash, bucket] : m_MaterialCache) {
                    (void)hash;
                    for (const auto& entry : bucket) {
                        if (entry.Handle.IsValid() && entry.Handle.Index >= 1u) {
                            reg.UnregisterMaterialRecord(entry.Handle, retirementToken);
                        }
                    }
                }
                for (auto& [texPtr, entry] : m_TextureCache) {
                    (void)texPtr;
                    if (entry.Handle.IsValid() && entry.Handle.Index >= 4u) {
                        reg.UnregisterTextureDeferred(entry.Handle, retirementToken);
                    }
                }
                for (const auto& h : m_PendingMaterialRetirements) {
                    if (h.IsValid() && h.Index >= 1u) {
                        reg.UnregisterMaterialRecord(h, retirementToken);
                    }
                }
                for (auto& [hash, bucket] : m_GraphParamCache) {
                    (void)hash;
                    for (const auto& entry : bucket) {
                        if (entry.MatHandle.IsValid() && entry.MatHandle.Index >= 1u) {
                            reg.UnregisterMaterialRecord(entry.MatHandle, retirementToken);
                        }
                        if (entry.ParamHandle.IsValid()) {
                            reg.FreeMaterialGraphParamBlock(entry.ParamHandle, retirementToken);
                        }
                    }
                }
                for (const auto& h : m_PendingParamRetirements) {
                    if (h.IsValid()) {
                        reg.FreeMaterialGraphParamBlock(h, retirementToken);
                    }
                }
                for (const auto& h : m_PendingTextureRetirements) {
                    if (h.IsValid() && h.Index >= 4u) {
                        reg.UnregisterTextureDeferred(h, retirementToken);
                    }
                }
                if (m_GrassBendBindlessHandle.IsValid()) {
                    (void)reg.UnregisterTextureDeferred(m_GrassBendBindlessHandle, retirementToken);
                }
            }
        }
        m_GrassBendBindlessHandle = {};
        m_GrassBendBoundTexPtr = nullptr;
        m_GrassBendBoundSRV = nullptr;
        m_GrassBendSpace9TexIndex = UINT32_MAX;
        m_GrassBendBindlessEpoch = 0ull;
        m_MaterialCache.clear();
        m_GraphParamCache.clear();
        m_ActiveGraphEvaluators.clear();
        m_TextureCache.clear();
        m_PendingMaterialRetirements.clear();
        m_PendingParamRetirements.clear();
        m_PendingTextureRetirements.clear();
        m_ActiveCachedMaterials = 0u;
        m_BindlessInitGeneration = 0ull;
    }

    uint32_t VisibilityBufferScenePass::SyncGrassBendBindlessTexture(const RenderGrassBendMapState& bendMap) {
        if (!bendMap.Texture || !bendMap.Texture->IsValid() || bendMap.CoverageMeters <= 0.0f) {
            return UINT32_MAX;
        }
        auto& bindless = RHIBindlessRegistry::Get();
        if (!bindless.IsInitialized()) {
            return UINT32_MAX;
        }
        const uint64_t epoch = RHIDevice::Get().GetEpoch();
        if (m_GrassBendBindlessEpoch != epoch) {
            m_GrassBendBindlessHandle = {};
            m_GrassBendBoundTexPtr = nullptr;
            m_GrassBendBoundSRV = nullptr;
            m_GrassBendSpace9TexIndex = UINT32_MAX;
            m_GrassBendBindlessEpoch = epoch;
        }
        nri::Descriptor* srv = bendMap.Texture->GetSRV();
        if (!srv) {
            return UINT32_MAX;
        }
        if (!m_GrassBendBindlessHandle.IsValid()) {
            m_GrassBendBindlessHandle = bindless.RegisterTextureHandle(srv);
            m_GrassBendBoundTexPtr = bendMap.Texture.get();
            m_GrassBendBoundSRV = srv;
            m_GrassBendSpace9TexIndex = bindless.ResolveTexture2DIndex(m_GrassBendBindlessHandle);
        } else if (m_GrassBendBoundTexPtr != bendMap.Texture.get() || m_GrassBendBoundSRV != srv) {
            if (bindless.UpdateTextureSRV(m_GrassBendBindlessHandle, srv)) {
                m_GrassBendBoundTexPtr = bendMap.Texture.get();
                m_GrassBendBoundSRV = srv;
                m_GrassBendSpace9TexIndex = bindless.ResolveTexture2DIndex(m_GrassBendBindlessHandle);
            }
        }
        return m_GrassBendSpace9TexIndex;
    }

    void VisibilityBufferScenePass::PruneBindlessCaches(RHIBindlessRegistry& reg, uint32_t reserveSlots) {
        const uint32_t maxMats = reg.GetTierBudget().MaxMaterials;
        const size_t softLimit = (maxMats > reserveSlots + 64u) ? static_cast<size_t>(maxMats - reserveSlots) : 32u;
        const uint64_t ttlFrames = (m_ActiveCachedMaterials > softLimit) ? 4ull : 16ull;
        if (m_ActiveCachedMaterials > softLimit || m_GraphParamCache.size() > 8u || m_MaterialCache.size() > 16u) {
            for (auto mapIt = m_GraphParamCache.begin(); mapIt != m_GraphParamCache.end(); ) {
                auto& bucket = mapIt->second;
                for (auto it = bucket.begin(); it != bucket.end(); ) {
                    if (m_CacheFrameCounter > it->LastUsedFrame &&
                        (m_CacheFrameCounter - it->LastUsedFrame) >= ttlFrames) {
                        if (it->MatHandle.IsValid() && it->MatHandle.Index >= 1u) {
                            m_PendingMaterialRetirements.push_back(it->MatHandle);
                        }
                        if (it->ParamHandle.IsValid()) {
                            m_PendingParamRetirements.push_back(it->ParamHandle);
                        }
                        if (m_ActiveCachedMaterials > 0u) --m_ActiveCachedMaterials;
                        it = bucket.erase(it);
                    } else {
                        ++it;
                    }
                }
                if (bucket.empty()) {
                    mapIt = m_GraphParamCache.erase(mapIt);
                } else {
                    ++mapIt;
                }
            }
            for (auto mapIt = m_MaterialCache.begin(); mapIt != m_MaterialCache.end(); ) {
                auto& bucket = mapIt->second;
                for (auto it = bucket.begin(); it != bucket.end(); ) {
                    if (m_CacheFrameCounter > it->LastUsedFrame &&
                        (m_CacheFrameCounter - it->LastUsedFrame) >= ttlFrames) {
                        if (it->Handle.IsValid() && it->Handle.Index >= 1u) {
                            m_PendingMaterialRetirements.push_back(it->Handle);
                        }
                        if (m_ActiveCachedMaterials > 0u) --m_ActiveCachedMaterials;
                        it = bucket.erase(it);
                    } else {
                        ++it;
                    }
                }
                if (bucket.empty()) {
                    mapIt = m_MaterialCache.erase(mapIt);
                } else {
                    ++mapIt;
                }
            }
        }

        const uint32_t maxTex = reg.GetTierBudget().MaxTextures2D;
        const size_t texSoftLimit = (maxTex > 64u) ? static_cast<size_t>(maxTex - 32u) : 16u;
        const uint64_t texTTL = (m_TextureCache.size() > texSoftLimit) ? 4ull : 32ull;
        if (m_TextureCache.size() > texSoftLimit || m_TextureCache.size() > 16u) {
            for (auto it = m_TextureCache.begin(); it != m_TextureCache.end(); ) {
                if (m_CacheFrameCounter > it->second.LastUsedFrame &&
                    (m_CacheFrameCounter - it->second.LastUsedFrame) >= texTTL) {
                    if (it->second.Handle.IsValid() && it->second.Handle.Index >= 4u) {
                        m_PendingTextureRetirements.push_back(it->second.Handle);
                    }
                    it = m_TextureCache.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

    void VisibilityBufferScenePass::Shutdown() {
        ClearBindlessCaches({}, true);
        m_ViewResources.clear();
        m_Binding.reset();
        m_ActiveViewRes = nullptr;
        m_FramePrepared = false;
        m_HasEligibleDraws = false;
        m_UseMeshShaderForFrame = false;
        m_SWRasterAvailable = false;
        m_SWRasterActiveForFrame = false;
        m_NaniteVisualizeAvailable = false;
        m_BinnedResolveActive = false;
        m_DeferredTileBinningActive = false;
        m_LastUsedDeferredTileBinning = false;
        m_DeclaredCullMask = 0u;
        m_ActiveCullMask = 0u;
        m_DeclaredWPOMask = 0u;
        m_ActiveWPOMask = 0u;
        m_DeclaredDeformedCullMask = 0u;
        m_ActiveDeformedCullMask = 0u;
        for (auto& s : m_ActiveWPOSlots) s = {};
        m_PreparedEligibleCount = 0u;

        m_CompositePSOs.clear();
        m_CompositeSets.clear();
        m_CompositeRing.Shutdown();
        m_CompositeLayout.Shutdown();
        m_CompositeSampler.Shutdown();
        m_CompositeVS = {};
        m_CompositePS = {};
        m_CompositeReady = false;

        m_LastVisBufferTex = nullptr;
        m_LastRecNormalTex = nullptr;
        m_LastRecMatTex = nullptr;
        m_LastRecMotionTex = nullptr;
        m_LastCorrTex = nullptr;
        m_DeviceEpoch = 0ull;

        for (auto& culler : m_Cullers) {
            culler.Shutdown();
        }
        for (auto& culler : m_WPOCullers) {
            culler.Shutdown();
        }
        for (auto& culler : m_DeformedCullers) {
            culler.Shutdown();
        }
        m_DAGSelector.Shutdown();
        m_NaniteVisualizePass.Shutdown();
        m_SWRasterizer.Shutdown();
        m_SWRasterDummyBuffer.Shutdown();
        m_Pass.Shutdown();
    }

    bool VisibilityBufferScenePass::IsValid() const {
        return m_Pass.IsValid() && m_CompositeReady &&
               m_DAGSelector.IsValid() && m_Cullers[1].IsValid();
    }

    ViewVisibilityResources* VisibilityBufferScenePass::EnsureViewResources(uint64_t viewKey, uint32_t width, uint32_t height, uint64_t deviceEpoch) {
        if (width == 0u || height == 0u || deviceEpoch == 0ull) return nullptr;
        if (auto it = m_ViewResources.find(viewKey); it != m_ViewResources.end() && it->second.IsValidFor(width, height, deviceEpoch)) {
            return &it->second;
        }
        m_ViewResources.erase(viewKey);
        auto& res = m_ViewResources[viewKey];

        RHITextureDesc visD = RHITextureDesc::RenderTarget2D(width, height, kVisBufferFormat, "SceneVisBuffer_" + std::to_string(viewKey));
        visD.Usage = RHITextureUsage::ColorAttachment | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;

        RHITextureDesc colD = RHITextureDesc::StorageTexture2D(width, height, RHITextureFormat::RGBA16_FLOAT, "SceneVisResolveScratch_" + std::to_string(viewKey));
        colD.Usage = RHITextureUsage::Storage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;

        RHITextureDesc recD = RHITextureDesc::StorageTexture2D(width, height, RHITextureFormat::RGBA16_FLOAT, "SceneRec_" + std::to_string(viewKey));
        recD.Usage = RHITextureUsage::Storage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;

        RHITextureDesc corD = RHITextureDesc::StorageTexture2D(width, height, RHITextureFormat::R32_UINT, "SceneCorr_" + std::to_string(viewKey));
        corD.Usage = RHITextureUsage::Storage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;

        if (!res.VisBuffer.Init(visD) ||
            !res.ResolveColor.Init(colD) ||
            !res.ReceiverNormal.Init(recD) ||
            !res.ReceiverMaterial.Init(recD) ||
            !res.ReceiverMotionValidity.Init(recD) ||
            !res.Correspondence[0].Init(corD) ||
            !res.Correspondence[1].Init(corD) ||
            !res.OcclusionHiZ.EnsureResolution(width, height, viewKey, 1ull)) {
            m_ViewResources.erase(viewKey);
            return nullptr;
        }
        res.Width = width;
        res.Height = height;
        res.DeviceEpoch = deviceEpoch;
        res.CorrespondenceSlot = 0u;
        res.HasPrevCorrespondence = false;
        res.HasPrevViewProj = false;
        res.HasPrevUnjitteredViewProj = false;
        res.PrevViewOriginD = glm::dvec3(0.0);
        res.HasPrevViewOrigin = false;
        res.ActiveRouteEpoch = 0u;
        res.HiZTargetGeneration = 1ull;
        for (auto& gbuf : res.FallbackGBuffer) {
            gbuf.Shutdown();
        }
        return &res;
    }

    bool VisibilityBufferScenePass::EnsureFallbackGBuffer(ViewVisibilityResources& res) {
        if (res.Width == 0u || res.Height == 0u) return false;
        const std::array<RHI::RHITextureFormat, 4> fmts = {
            kVisGBuffer0Format, kVisGBuffer1Format, kVisGBuffer2Format, kVisGBuffer3Format
        };
        for (size_t i = 0u; i < 4u; ++i) {
            auto& tex = res.FallbackGBuffer[i];
            if (tex.IsValid() && tex.GetWidth() == res.Width && tex.GetHeight() == res.Height &&
                tex.GetFormat() == fmts[i] && tex.GetHandle().Epoch == res.DeviceEpoch) {
                continue;
            }
            tex.Shutdown();
            auto desc = RHITextureDesc::StorageTexture2D(
                res.Width, res.Height, fmts[i],
                "SceneVisGBufferFallback" + std::to_string(i));
            desc.Usage = RHITextureUsage::Storage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
            if (!tex.Init(desc)) {
                return false;
            }
        }
        return true;
    }

    bool VisibilityBufferScenePass::EnsureFallbackVisBuffer64(ViewVisibilityResources& res, bool forceBufferFallback) {
        if (res.Width == 0u || res.Height == 0u || !IsSWRasterAvailable()) return false;
        const bool wantBuf = forceBufferFallback || m_SWRasterizer.UsesBufferFallbackByDefault();
        if (res.FallbackVis64Width == res.Width &&
            res.FallbackVis64Height == res.Height &&
            res.FallbackVis64Epoch == res.DeviceEpoch &&
            res.FallbackVis64UseBuffer == wantBuf &&
            (wantBuf ? res.FallbackVisBuffer64Buffer.IsValid() : res.FallbackVisBuffer64Image.IsValid())) {
            return true;
        }
        res.FallbackVisBuffer64Image.Shutdown();
        res.FallbackVisBuffer64Buffer.Shutdown();
        if (wantBuf) {
            if (!res.FallbackVisBuffer64Buffer.Init(VisBufferSWRasterizer::MakeTransientBufferDesc(
                    res.Width, res.Height, "SceneVis64FallbackBuf"))) {
                return false;
            }
        } else {
            if (!res.FallbackVisBuffer64Image.Init(VisBufferSWRasterizer::MakeTransientImageDesc(
                    res.Width, res.Height, "SceneVis64FallbackImg"))) {
                return false;
            }
        }
        res.FallbackVis64Width = res.Width;
        res.FallbackVis64Height = res.Height;
        res.FallbackVis64Epoch = res.DeviceEpoch;
        res.FallbackVis64UseBuffer = wantBuf;
        return true;
    }

    void VisibilityBufferScenePass::ResetViewHistory(uint64_t viewKey) {
        auto it = m_ViewResources.find(viewKey);
        if (it != m_ViewResources.end()) {
            it->second.HasPrevCorrespondence = false;
            it->second.HasPrevViewProj = false;
            it->second.HasPrevUnjitteredViewProj = false;
            it->second.HasPrevViewOrigin = false;
            it->second.OcclusionHiZ.InvalidateHistory();
        }
    }

    void VisibilityBufferScenePass::RetireView(uint64_t viewKey) {
        m_ViewResources.erase(viewKey);
    }

    void VisibilityBufferScenePass::SetFrameInputs(const VisibilityBufferSceneBinding& binding) {
        m_Binding = binding;
        m_FramePrepared = false;
        m_HasEligibleDraws = false;
        m_SWRasterActiveForFrame = false;
        m_BinnedResolveActive = false;
        m_DeferredTileBinningActive = false;
        m_DeclaredCullMask = 0u;
        m_ActiveCullMask = 0u;
        m_DeclaredWPOMask = 0u;
        m_ActiveWPOMask = 0u;
        m_DeclaredDeformedCullMask = 0u;
        m_ActiveDeformedCullMask = 0u;
        for (auto& s : m_ActiveWPOSlots) s = {};
        m_PreparedEligibleCount = 0u;
        m_ActiveViewRes = nullptr;
        if (binding.Enabled) {
            auto it = m_ViewResources.find(binding.ViewKey);
            if (it != m_ViewResources.end()) {
                m_ActiveViewRes = &it->second;
            }
        }
    }

    void VisibilityBufferScenePass::ClearFrameInputs() {
        if (m_DAGSelector.IsPrepared()) {
            m_DAGSelector.StampCompletion({});
        }
        m_NaniteVisualizePass.StampCompletion({});
        m_SWRasterizer.StampCompletion({});
        for (auto& culler : m_Cullers) {
            if (culler.IsPrepared()) {
                culler.StampCompletion({});
            }
        }
        for (auto& culler : m_WPOCullers) {
            if (culler.IsPrepared()) {
                culler.StampCompletion({});
            }
        }
        for (auto& culler : m_DeformedCullers) {
            if (culler.IsPrepared()) {
                culler.StampCompletion({});
            }
        }
        if ((!m_PendingMaterialRetirements.empty() || !m_PendingParamRetirements.empty() || !m_PendingTextureRetirements.empty()) &&
            RHIBindlessRegistry::Get().IsInitialized() &&
            RHIBindlessRegistry::Get().GetInitGeneration() == m_BindlessInitGeneration) {
            auto& reg = RHIBindlessRegistry::Get();
            for (const auto& h : m_PendingMaterialRetirements) {
                reg.UnregisterMaterialRecord(h, {});
            }
            for (const auto& h : m_PendingParamRetirements) {
                reg.FreeMaterialGraphParamBlock(h, {});
            }
            for (const auto& h : m_PendingTextureRetirements) {
                if (h.IsValid() && h.Index >= 4u) {
                    reg.UnregisterTextureDeferred(h, {});
                }
            }
        }
        m_PendingMaterialRetirements.clear();
        m_PendingParamRetirements.clear();
        m_PendingTextureRetirements.clear();
        m_ActiveGraphEvaluators.clear();
        m_Binding.reset();
        m_ActiveViewRes = nullptr;
        m_FramePrepared = false;
        m_HasEligibleDraws = false;
        m_SWRasterActiveForFrame = false;
        m_BinnedResolveActive = false;
        m_DeferredTileBinningActive = false;
        m_DeclaredCullMask = 0u;
        m_ActiveCullMask = 0u;
        m_DeclaredWPOMask = 0u;
        m_ActiveWPOMask = 0u;
        m_DeclaredDeformedCullMask = 0u;
        m_ActiveDeformedCullMask = 0u;
        m_PreparedEligibleCount = 0u;
    }

    VisResolveDispatchInputs VisibilityBufferScenePass::BuildResolveInputs(const PerspectiveCamera& camera) {
        auto& b = *m_Binding;
        auto& fs = *b.FrameState;
        auto& viewRes = *m_ActiveViewRes;

        const uint32_t currSlot = viewRes.CorrespondenceSlot & 1u;
        const uint32_t prevSlot = currSlot ^ 1u;
        const glm::mat4 rawPrevVP = viewRes.HasPrevViewProj ? viewRes.PrevViewProj : b.ViewProjectionZO;
        const glm::mat4 rawPrevUnjitteredVP = viewRes.HasPrevUnjitteredViewProj ? viewRes.PrevUnjitteredViewProj : b.UnjitteredViewProjectionZO;
        const glm::mat4 prevVP = (viewRes.HasPrevViewProj && viewRes.HasPrevViewOrigin)
            ? LWCContract::RebaseViewProjectionForOriginShift(rawPrevVP, viewRes.PrevViewOriginD, b.ViewOriginD)
            : rawPrevVP;
        const glm::mat4 prevUnjitteredVP = (viewRes.HasPrevUnjitteredViewProj && viewRes.HasPrevViewOrigin)
            ? LWCContract::RebaseViewProjectionForOriginShift(rawPrevUnjitteredVP, viewRes.PrevViewOriginD, b.ViewOriginD)
            : rawPrevUnjitteredVP;
        const uint32_t routeTag = static_cast<uint32_t>(b.EffectiveRoute->GeometryRoute) + 1u;
        uint32_t resolveFlags = kVisResolveFlagDepthOwnerCheck |
                                kVisResolveFlagWriteReceiverOutputs |
                                kVisResolveFlagHasUnjitteredMatrices;
        if (viewRes.HasPrevCorrespondence) {
            resolveFlags |= kVisResolveFlagHasPrevCorrespondence;
        }
        if (!b.ResolveInPlace) {
            resolveFlags |= kVisResolveFlagWriteScratchAlphaMask;
        }

        VisResolveDispatchInputs in{};
        in.ResolveConstants.ViewProjection = b.ViewProjectionZO;
        in.ResolveConstants.PrevViewProjection = prevVP;
        in.ResolveConstants.Projection = camera.GetProjectionMatrixZO();
        in.ResolveConstants.CameraPosAndHDR = glm::vec4(camera.GetPosition(), b.LinearHDROutput ? 1.0f : 0.0f);
        in.ResolveConstants.ViewportParams = {
            static_cast<float>(b.Width),
            static_cast<float>(b.Height),
            1.0f / static_cast<float>(std::max(1u, b.Width)),
            1.0f / static_cast<float>(std::max(1u, b.Height))
        };
        in.ResolveConstants.ConfigParams = {
            m_HasEligibleDraws ? m_DAGSelector.GetMaxOutputClusters() : 0u,
            resolveFlags,
            m_FrameSeed++,
            routeTag
        };
        in.ResolveConstants.InvViewProjection = glm::inverse(b.ViewProjectionZO);
        in.ResolveConstants.TimeParams = b.TimeParams;
        in.ResolveConstants.TimeParams.w = std::bit_cast<float>(viewRes.PackedTessFade);
        in.ResolveConstants.UnjitteredViewProjection = b.UnjitteredViewProjectionZO;
        in.ResolveConstants.PrevUnjitteredViewProjection = prevUnjitteredVP;
        in.VisBuffer = &viewRes.VisBuffer;
        in.SceneDepth = b.DepthTextureWrapper;
        in.PrevCorrespondence = viewRes.HasPrevCorrespondence ? &viewRes.Correspondence[prevSlot] : nullptr;
        in.GeometryArena = fs.GeometryArena->GetBuffer();
        in.DeformedArena = fs.DeformedSkinSlice.DeformedArenaBuffer;
        in.VGPagePool = b.VGBindings.Active ? b.VGBindings.PagePool : nullptr;
        in.FoliageMeta = fs.InstanceSlice.FoliageMetaBuffer;
        in.Instances = fs.InstanceSlice.Buffer;
        in.DrawRecords = m_HasEligibleDraws ? m_DAGSelector.GetVisDrawRecordsBuffer() : nullptr;
        in.OutHDRColor = b.ResolveInPlace ? b.ForwardOutTextureWrapper : &viewRes.ResolveColor;
        in.GBuffer = b.GBuffer;
        in.OutReceiverNormal = &viewRes.ReceiverNormal;
        in.OutReceiverMaterial = &viewRes.ReceiverMaterial;
        in.OutReceiverMotionValidity = &viewRes.ReceiverMotionValidity;
        in.OutCorrespondenceID = &viewRes.Correspondence[currSlot];
        if ((fs.UseSSR || fs.UsePlanarResolve) &&
            b.ReflectionEnvironmentTex && b.ReflectionEnvironmentTex->IsValid() && b.ReflectionEnvironmentTex->GetUAV() != nullptr &&
            b.ReflectionResponseTex && b.ReflectionResponseTex->IsValid() && b.ReflectionResponseTex->GetUAV() != nullptr) {
            in.ResolveConstants.ConfigParams.y |= kVisResolveFlagWriteReflectionOutputs;
            in.OutReflectionEnvironment = b.ReflectionEnvironmentTex;
            in.OutReflectionResponse = b.ReflectionResponseTex;
        }

        in.SceneCBV = fs.ForwardPass->GetSceneConstantBuffer().GetCBV();
        in.MultiLightCBV = fs.ForwardPass->GetLightBuffer().GetCBV();
        in.CascadeReceiverCBV = fs.ShadowsPass->GetCascadedShadows().GetConstantsCBV();
        in.LocalShadowCBV = fs.ShadowsPass->GetLocalShadows().GetConstantsCBV();
        in.ReflectionProbeCBV = fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV();
        in.FroxelFogCBV = fs.ForwardPass->GetOpaqueFogConstantBuffer().GetCBV();
        in.DDGICBV = fs.ActiveForwardDDGICBV;
        in.WindCBV = nullptr; // VisBufferPass::SetWindEnvironment updates slot.WindCB with GrassBendMap metadata
        in.CloudShadowSRV = (fs.Atmosphere && fs.Atmosphere->UseCloudShadows &&
                             fs.Atmosphere->CloudShadowMapTex && fs.Atmosphere->CloudShadowMapTex->IsValid())
            ? fs.Atmosphere->CloudShadowMapTex->GetSRV() : nullptr;
        in.IrradianceSRV = fs.EnvCoordinator->ActiveIrradiance() ? fs.EnvCoordinator->ActiveIrradiance()->GetSRV() : nullptr;
        in.PrefilterSRV = fs.EnvCoordinator->ActivePrefilter() ? fs.EnvCoordinator->ActivePrefilter()->GetSRV() : nullptr;
        in.BRDFLUTSRV = fs.EnvCoordinator->ActiveBRDF() ? fs.EnvCoordinator->ActiveBRDF()->GetSRV() : nullptr;
        in.CascadeDepthSRV = fs.ShadowsPass->GetCascadedShadows().GetSRV();
        in.LocalShadowDepthSRV = fs.ShadowsPass->GetLocalShadows().GetSRV();
        in.ClusterHeaderSRV = fs.ClusterHeaderSRV;
        in.ClusterGridSRV = fs.ClusterGridSRV;
        in.ClusterIndicesSRV = fs.ClusterIndicesSRV;
        in.ClusteredLightsSRV = fs.ClusterLightsSRV;
        if (fs.UseGTAO && fs.ViewTargets && fs.ViewTargets->GetGTAOResolved() && fs.ViewTargets->GetGTAOResolved()->IsValid() &&
            fs.OpaqueSceneDepth && fs.OpaqueSceneDepth->IsValid()) {
            in.ForwardOcclusionSRV = fs.ViewTargets->GetGTAOResolved()->GetSRV();
            in.ForwardOcclusionDepthSRV = fs.OpaqueSceneDepth->GetSRV();
        }
        if (fs.UseRTShadows && fs.RTShadowMaskSRV) {
            in.RTShadowMaskSRV = fs.RTShadowMaskSRV;
        }
        const auto& activeProbes = fs.EnvCoordinator->GetActiveProbePrefilters();
        const auto& activeOctProbes = fs.EnvCoordinator->GetActiveProbeOctahedrals();
        for (uint32_t slot = 0u; slot < 4u; ++slot) {
            const auto& probeTex = activeProbes[slot];
            if (probeTex && probeTex->IsValid() && !fs.EnvCoordinator->IsCaptureFeedbackTexture(*probeTex)) {
                in.ReflectionProbeCubeSRVs[slot] = probeTex->GetSRV();
            }
            const auto& octTex = activeOctProbes[slot];
            if (octTex && octTex->IsValid() && !fs.EnvCoordinator->IsCaptureFeedbackTexture(*octTex)) {
                in.ReflectionProbeOctSRVs[slot] = octTex->GetSRV();
            }
        }
        in.AreaLightLTCSRV = fs.ForwardPass->GetAreaLightLTC().IsValid() ? fs.ForwardPass->GetAreaLightLTC().GetSRV() : nullptr;
        if (fs.UseDDGI) {
            in.DDGIIrradianceSRV = (fs.DDGIIrradTex && fs.DDGIIrradTex->IsValid()) ? fs.DDGIIrradTex->GetSRV() : nullptr;
            in.DDGIDistanceSRV = (fs.DDGIDistTex && fs.DDGIDistTex->IsValid()) ? fs.DDGIDistTex->GetSRV() : nullptr;
        }
        if (fs.UseDecals) {
            in.DecalDBufferBaseColorSRV = (b.DecalDBufferBaseColorTex && b.DecalDBufferBaseColorTex->IsValid()) ? b.DecalDBufferBaseColorTex->GetSRV() : nullptr;
            in.DecalDBufferNormalSRV = (b.DecalDBufferNormalTex && b.DecalDBufferNormalTex->IsValid()) ? b.DecalDBufferNormalTex->GetSRV() : nullptr;
            in.DecalDBufferRoughMetalSRV = (b.DecalDBufferRoughMetalTex && b.DecalDBufferRoughMetalTex->IsValid()) ? b.DecalDBufferRoughMetalTex->GetSRV() : nullptr;
        }
        in.DecalCorrespondenceHash = (b.DecalCorrespondenceHashTex && b.DecalCorrespondenceHashTex->IsValid())
            ? b.DecalCorrespondenceHashTex : nullptr;
        if (fs.UseVSM && fs.ActiveVSMManager && fs.ActiveVSMManager->IsInitialized()) {
            in.UseVSM = true;
            in.VSMPhysicalPages = &fs.ActiveVSMManager->GetPhysicalPagePoolTexture();
            in.VSMPageTable = &fs.ActiveVSMManager->GetVirtualPageTableBuffer();
            in.VSMViewDescs = &fs.ActiveVSMManager->GetActiveSlot().ViewDescUploadBuffer;
            in.VSMReceiverCBV = fs.ActiveVSMManager->GetActiveSlot().ReceiverConstantsBuffer.GetCBV();
        }

        in.MaterialGraphDispatches.clear();
        if (!m_ActiveGraphEvaluators.empty() && m_Pass.IsTwoStageMaterialEvalAvailable()) {
            auto& resources = RHIDevice::Get().GetResources();
            for (const auto& ev : m_ActiveGraphEvaluators) {
                nri::Pipeline* pso = m_Pass.GetOrCreateMaterialGraphPipeline(ev.LayoutHash, ev.ComputeBytecode);
                if (!pso) continue;
                RHIResourceLease lease = resources.AcquireNative(pso);
                if (!lease.IsLive()) continue;
                in.MaterialGraphDispatches.push_back({ ev.LayoutHash32, pso, std::move(lease) });
            }
        }
        return in;
    }

} // namespace Kite::Passes
