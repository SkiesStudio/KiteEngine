#include "VisibilityBufferScenePass.hpp"
#include "EnvironmentCoordinator.hpp"
#include "ForwardOpaquePass.hpp"
#include "ShadowPass.hpp"
#include <Kite/ClusterLightCuller.hpp>
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/LODSelection.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/VisBufferInlineShaders.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/ViewContext.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>

#include <algorithm>
#include <cmath>

namespace Kite::Passes {
    using namespace Kite::RHI;

    namespace {
        uint32_t BucketIndexForSurfaceAndCull(SurfaceType surf, CullMode cull) {
            const uint32_t cullIdx = (cull == CullMode::Back) ? 1u : ((cull == CullMode::Front) ? 2u : 0u);
            return (surf == SurfaceType::Cutout) ? (3u + cullIdx) : cullIdx;
        }

        bool IsCutoutBucket(uint32_t bucketIdx) {
            return bucketIdx >= 3u;
        }

        CullMode CullModeForBucketIndex(uint32_t idx) {
            const uint32_t c = idx % 3u;
            if (c == 1u) return CullMode::Back;
            if (c == 2u) return CullMode::Front;
            return CullMode::None;
        }

        uint64_t HashBindlessMaterialContent(const GPUBindlessMaterialRecord& rec) {
            // Hash first 124 bytes (excluding TextureIndices1AndMeta.w which carries slot generation).
            const auto* bytes = reinterpret_cast<const uint8_t*>(&rec);
            uint64_t h = 14695981039346656037ull;
            for (size_t i = 0u; i < 124u; ++i) {
                h ^= bytes[i];
                h *= 1099511628211ull;
            }
            return h;
        }

        bool BindlessMaterialContentEquals(const GPUBindlessMaterialRecord& a,
                                           const GPUBindlessMaterialRecord& b) {
            return std::memcmp(&a, &b, 124u) == 0;
        }

        uint64_t HashGraphParamContent(uint32_t layoutHash32, std::span<const uint8_t> bytes) {
            uint64_t h = 14695981039346656037ull ^ static_cast<uint64_t>(layoutHash32);
            for (uint8_t b : bytes) {
                h ^= b;
                h *= 1099511628211ull;
            }
            return h;
        }
    } // namespace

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
          m_ResolveStage(*this),
          m_MaterialEvaluateStage(*this),
          m_DeferredLightingStage(*this),
          m_CompositeStage(*this),
          m_NaniteVisualizeStage(*this) {}

    VisibilityBufferScenePass::~VisibilityBufferScenePass() {
        Shutdown();
    }

    bool VisibilityBufferScenePass::EnsureCullerInitialized(uint32_t cullIdx) {
        if (cullIdx >= m_Cullers.size()) return false;
        if (m_Cullers[cullIdx].IsValid()) return true;
        GPUClusterCullerDesc cullerDesc{};
        cullerDesc.MaxCandidates = 32768u;
        cullerDesc.MaxDrawCount = 32768u;
        cullerDesc.RequestedCountMode = RHIIndirectCountMode::Auto;
        cullerDesc.FrameSlotCount = 3u;
        cullerDesc.DebugName = "SceneVisClusterCuller_" + std::to_string(cullIdx);
        return m_Cullers[cullIdx].Init(cullerDesc);
    }

    bool VisibilityBufferScenePass::EnsureWPOCullerInitialized(uint32_t wpoIdx) {
        if (wpoIdx >= m_WPOCullers.size()) return false;
        if (m_WPOCullers[wpoIdx].IsValid()) return true;
        GPUClusterCullerDesc cullerDesc{};
        cullerDesc.MaxCandidates = 32768u;
        cullerDesc.MaxDrawCount = 32768u;
        cullerDesc.RequestedCountMode = RHIIndirectCountMode::Auto;
        cullerDesc.FrameSlotCount = 3u;
        cullerDesc.DebugName = "SceneVisWPOCuller_" + std::to_string(wpoIdx);
        return m_WPOCullers[wpoIdx].Init(cullerDesc);
    }

    bool VisibilityBufferScenePass::EnsureDeformedCullerInitialized(uint32_t deformIdx) {
        if (deformIdx >= m_DeformedCullers.size()) return false;
        if (m_DeformedCullers[deformIdx].IsValid()) return true;
        GPUClusterCullerDesc cullerDesc{};
        cullerDesc.MaxCandidates = 32768u;
        cullerDesc.MaxDrawCount = 32768u;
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
            }
        }
        m_MaterialCache.clear();
        m_GraphParamCache.clear();
        m_ActiveGraphEvaluators.clear();
        m_TextureCache.clear();
        m_PendingMaterialRetirements.clear();
        m_PendingParamRetirements.clear();
        m_ActiveCachedMaterials = 0u;
        m_BindlessInitGeneration = 0ull;
    }

    void VisibilityBufferScenePass::PruneBindlessCaches(RHIBindlessRegistry& reg, uint32_t reserveSlots) {
        const uint32_t maxMats = reg.GetTierBudget().MaxMaterials;
        const size_t softLimit = (maxMats > reserveSlots + 64u) ? static_cast<size_t>(maxMats - reserveSlots) : 32u;
        if (m_ActiveCachedMaterials > softLimit) {
            for (auto& [hash, bucket] : m_MaterialCache) {
                (void)hash;
                (void)bucket;
            }
            for (auto mapIt = m_GraphParamCache.begin(); mapIt != m_GraphParamCache.end(); ) {
                auto& bucket = mapIt->second;
                for (auto it = bucket.begin(); it != bucket.end(); ) {
                    if (m_CacheFrameCounter > it->LastUsedFrame &&
                        (m_CacheFrameCounter - it->LastUsedFrame) >= 120ull) {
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
                        (m_CacheFrameCounter - it->LastUsedFrame) >= 120ull) {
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
        if (m_TextureCache.size() > texSoftLimit) {
            for (auto it = m_TextureCache.begin(); it != m_TextureCache.end(); ) {
                if (m_CacheFrameCounter > it->second.LastUsedFrame &&
                    (m_CacheFrameCounter - it->second.LastUsedFrame) >= 120ull) {
                    if (it->second.Handle.IsValid() && it->second.Handle.Index >= 4u) {
                        reg.UnregisterTextureDeferred(it->second.Handle, {});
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
        if ((!m_PendingMaterialRetirements.empty() || !m_PendingParamRetirements.empty()) &&
            RHIBindlessRegistry::Get().IsInitialized() &&
            RHIBindlessRegistry::Get().GetInitGeneration() == m_BindlessInitGeneration) {
            auto& reg = RHIBindlessRegistry::Get();
            for (const auto& h : m_PendingMaterialRetirements) {
                reg.UnregisterMaterialRecord(h, {});
            }
            for (const auto& h : m_PendingParamRetirements) {
                reg.FreeMaterialGraphParamBlock(h, {});
            }
        }
        m_PendingMaterialRetirements.clear();
        m_PendingParamRetirements.clear();
        m_ActiveGraphEvaluators.clear();
        m_Binding.reset();
        m_ActiveViewRes = nullptr;
        m_FramePrepared = false;
        m_HasEligibleDraws = false;
        m_SWRasterActiveForFrame = false;
        m_BinnedResolveActive = false;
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
        const glm::mat4 prevVP = viewRes.HasPrevViewProj ? viewRes.PrevViewProj : b.ViewProjectionZO;
        const glm::mat4 prevUnjitteredVP = viewRes.HasPrevUnjitteredViewProj ? viewRes.PrevUnjitteredViewProj : b.UnjitteredViewProjectionZO;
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
        in.ResolveConstants.UnjitteredViewProjection = b.UnjitteredViewProjectionZO;
        in.ResolveConstants.PrevUnjitteredViewProjection = prevUnjitteredVP;
        in.VisBuffer = &viewRes.VisBuffer;
        in.SceneDepth = b.DepthTextureWrapper;
        in.PrevCorrespondence = viewRes.HasPrevCorrespondence ? &viewRes.Correspondence[prevSlot] : nullptr;
        in.GeometryArena = fs.GeometryArena->GetBuffer();
        in.DeformedArena = fs.DeformedSkinSlice.DeformedArenaBuffer;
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
        in.DDGICBV = fs.ActiveForwardDDGICBV;
        in.WindCBV = fs.ForwardPass ? fs.ForwardPass->GetWindConstantBuffer().GetCBV() : nullptr;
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

    // -------------------------------------------------------------------------
    // DAGSelectStagePass ("VisBufferDAGSelect")
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::DAGSelectStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled) {
            return { RenderPassStatus::Disabled, "VisBufferDAGSelect: disabled" };
        }
        if (!m_Owner->IsValid() || !m_Owner->m_ActiveViewRes || !m_Owner->m_Binding->FrameState ||
            !context.World || !context.Camera || !context.Settings) {
            return RenderPassResult::Failed("VisBufferDAGSelect: invalid pass or view resources");
        }
        auto& b = *m_Owner->m_Binding;
        auto& viewRes = *m_Owner->m_ActiveViewRes;
        const uint64_t depthGen = std::max<uint64_t>(1ull, b.DepthTargetGeneration);
        if (depthGen != viewRes.HiZTargetGeneration) {
            viewRes.OcclusionHiZ.InvalidateHistory();
            viewRes.HiZTargetGeneration = depthGen;
        }
        viewRes.OcclusionHiZ.EnsureResolution(b.Width, b.Height, b.ViewKey, depthGen);

        m_Owner->m_DeclaredCullMask = 0u;
        m_Owner->m_ActiveCullMask = 0u;
        m_Owner->m_DeclaredWPOMask = 0u;
        m_Owner->m_ActiveWPOMask = 0u;
        m_Owner->m_DeclaredDeformedCullMask = 0u;
        m_Owner->m_ActiveDeformedCullMask = 0u;
        for (auto& s : m_Owner->m_ActiveWPOSlots) s = {};
        m_Owner->m_HasEligibleDraws = false;
        m_Owner->m_LastUsedBinnedResolve = false;
        m_Owner->m_LastUsedTwoPhaseHiZ = false;
        m_Owner->m_HiZBuilderIdx = 1u;

        auto& dev = RHIDevice::Get();
        std::unordered_map<std::string, std::string> tmpGraphFingerprints;
        for (const auto& mi : context.World->Meshes) {
            if (!mi.NativeView || !mi.NativeView->IsValid()) continue;
            if (mi.Material.UseCustomShader && !mi.Material.UseMaterialGraph) continue;
            SurfaceType surf = SurfaceType::Opaque;
            CullMode cull = CullMode::None;
            std::shared_ptr<const MaterialGraphReadyGeneration> mgGen;
            if (mi.Material.UseMaterialGraph) {
                if (b.FrameState->ViewOverrides && b.FrameState->ViewOverrides->MaterialGraphGenerationOverride) {
                    mgGen = std::static_pointer_cast<const MaterialGraphReadyGeneration>(
                        b.FrameState->ViewOverrides->MaterialGraphGenerationOverride);
                } else if (b.FrameState->ProgramCache && !mi.Material.MaterialPath.empty()) {
                    mgGen = b.FrameState->ProgramCache->SelectMaterialGraph(mi.Material.MaterialPath, dev, tmpGraphFingerprints).Generation;
                }
                if (mgGen && mgGen->DeviceEpoch == dev.GetEpoch() && mgGen->Native) {
                    surf = (mgGen->Program.SurfaceType == "Cutout" || mgGen->Program.SurfaceType == "AlphaCutout") ? SurfaceType::Cutout
                        : (mgGen->Program.SurfaceType == "Transparent") ? SurfaceType::Transparent
                        : (mgGen->Program.SurfaceType == "Additive") ? SurfaceType::Additive
                        : SurfaceType::Opaque;
                    if (mgGen->Program.Graph.Warnings.empty() && mgGen->Resources.Warnings.empty()) {
                        cull = (mgGen->Program.CullMode == "Back") ? CullMode::Back
                            : (mgGen->Program.CullMode == "Front") ? CullMode::Front
                            : CullMode::None;
                    }
                }
            } else {
                const auto& mat = mi.Material.RHIMaterialAsset;
                surf = mat ? mat->GetSurfaceType() : SurfaceType::Opaque;
                cull = mat ? mat->GetDesc().CullMode : CullMode::None;
            }
            if (surf != SurfaceType::Opaque && !(surf == SurfaceType::Cutout && !mi.Material.UseMaterialGraph)) continue;
            if (surf == SurfaceType::Opaque && mi.Material.UseMaterialGraph &&
                mgGen && mgGen->DeviceEpoch == dev.GetEpoch() && mgGen->Native &&
                mgGen->Native->HasVisMaterialEvalPass && mgGen->Native->HasVisWPOPass &&
                mgGen->Native->VisWPORasterVSBytecode.IsValid() &&
                mgGen->Program.Graph.Warnings.empty() && mgGen->Resources.Warnings.empty()) {
                const uint32_t h32 = mgGen->Native->VisMaterialEvalLayoutHash32;
                uint32_t slot = UINT32_MAX;
                for (uint32_t w = 0u; w < kMaxActiveWPOPassSlots; ++w) {
                    if ((m_Owner->m_DeclaredWPOMask & (1u << w)) != 0u) {
                        if (m_Owner->m_ActiveWPOSlots[w].LayoutHash32 == h32 &&
                            m_Owner->m_ActiveWPOSlots[w].Cull == cull) {
                            slot = w;
                            break;
                        }
                    } else if (slot == UINT32_MAX) {
                        slot = w;
                    }
                }
                if (slot != UINT32_MAX) {
                    if (!m_Owner->EnsureWPOCullerInitialized(slot)) {
                        return RenderPassResult::Failed("VisBufferDAGSelect: failed initializing WPO cluster culler");
                    }
                    m_Owner->m_ActiveWPOSlots[slot] = {
                        h32, cull, mgGen->Native->VisWPORasterVSBytecode, mgGen->Native->VisWPOMeshMSBytecode
                    };
                    m_Owner->m_DeclaredWPOMask |= (1u << slot);
                }
                continue;
            }
            const uint32_t cullIdx = BucketIndexForSurfaceAndCull(surf, cull);
            if (!m_Owner->EnsureCullerInitialized(cullIdx)) {
                return RenderPassResult::Failed("VisBufferDAGSelect: failed initializing cluster culler for cull mode");
            }
            m_Owner->m_DeclaredCullMask |= (1u << cullIdx);
        }
        for (size_t skinIdx = 0u; skinIdx < context.World->Skins.size(); ++skinIdx) {
            if (!b.FrameState || skinIdx >= b.FrameState->DeformedSkinSlice.SkinAllocations.size() ||
                !b.FrameState->DeformedSkinSlice.SkinAllocations[skinIdx].Valid) {
                continue;
            }
            const auto& skin = context.World->Skins[skinIdx];
            if (!skin.Visible || !skin.NativeView || !skin.NativeView->IsValid()) continue;
            SurfaceType surf = SurfaceType::Opaque;
            CullMode cull = CullMode::None;
            if (!skin.SubmeshMaterials.empty()) {
                const auto& matDesc = skin.SubmeshMaterials[0];
                if (matDesc.UseCustomShader && !matDesc.UseMaterialGraph) continue;
                if (const auto& rhiMat = matDesc.RHIMaterialAsset) {
                    surf = rhiMat->GetSurfaceType();
                    cull = rhiMat->GetDesc().CullMode;
                }
            }
            if (surf != SurfaceType::Opaque) continue;
            const uint32_t cullIdx = BucketIndexForSurfaceAndCull(SurfaceType::Opaque, cull);
            if (!m_Owner->EnsureDeformedCullerInitialized(cullIdx)) {
                return RenderPassResult::Failed("VisBufferDAGSelect: failed initializing deformed cluster culler");
            }
            m_Owner->m_DeclaredDeformedCullMask |= (1u << cullIdx);
        }
        if (m_Owner->m_DeclaredCullMask != 0u) {
            for (uint32_t c = 0u; c < 6u; ++c) {
                if ((m_Owner->m_DeclaredCullMask & (1u << c)) != 0u) {
                    m_Owner->m_HiZBuilderIdx = c;
                    break;
                }
            }
        } else if (m_Owner->m_DeclaredWPOMask != 0u || m_Owner->m_DeclaredDeformedCullMask != 0u) {
            if (!m_Owner->EnsureCullerInitialized(0u)) {
                return RenderPassResult::Failed("VisBufferDAGSelect: failed initializing HiZ builder cluster culler");
            }
            m_Owner->m_HiZBuilderIdx = 0u;
        }
        return {};
    }

    void VisibilityBufferScenePass::DAGSelectStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes) return;
        graph.AddPass(GetName(), {});
    }

    RenderPassResult VisibilityBufferScenePass::DAGSelectStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes) {
            return RenderPassResult::Failed("VisBufferDAGSelect: missing active binding");
        }
        m_Recorder.Reset(&context);
        auto& b = *m_Owner->m_Binding;
        auto& fs = *b.FrameState;
        auto& viewRes = *m_Owner->m_ActiveViewRes;

        if (!fs.PrepareSceneQueues(*context.Graph)) {
            return RenderPassResult::Failed(fs.QueuesPrepareError.empty()
                ? "VisBufferDAGSelect: PrepareSceneQueues failed" : fs.QueuesPrepareError);
        }
        if (!fs.GeometryArena || !fs.GeometryArena->IsValid() || !fs.InstanceSlice.Valid || !fs.InstanceSlice.Buffer) {
            return RenderPassResult::Failed("VisBufferDAGSelect: UnifiedGeometryArena or GPUInstanceStreamSlice unavailable");
        }

        auto& device = RHIDevice::Get();
        auto& reg = RHIBindlessRegistry::Get();
        if (!reg.IsInitialized() || reg.GetMaterialHeapBuffer().GetHandle().Epoch != device.GetEpoch()) {
            if (!reg.InitWithDesc({})) {
                return RenderPassResult::Failed("VisBufferDAGSelect: failed initializing RHIBindlessRegistry space9 tables");
            }
        }
        reg.ReclaimRetiredSlots();
        if (m_Owner->m_BindlessInitGeneration != reg.GetInitGeneration()) {
            m_Owner->ClearBindlessCaches({}, false);
            m_Owner->m_BindlessInitGeneration = reg.GetInitGeneration();
        }
        ++m_Owner->m_CacheFrameCounter;
        m_Owner->PruneBindlessCaches(reg, 64u);

        m_Owner->m_UseMeshShaderForFrame = false;
        m_Owner->m_HasEligibleDraws = false;
        m_Owner->m_ActiveCullMask = 0u;
        m_Owner->m_ActiveWPOMask = 0u;
        m_Owner->m_ActiveDeformedCullMask = 0u;
        m_Owner->m_ActiveGraphEvaluators.clear();

        std::vector<uint8_t> isMultiSubmeshInstance(std::max<size_t>(1u, fs.InstanceSlice.InstanceCount), 0u);
        std::vector<uint32_t> firstSubmeshForInstance(std::max<size_t>(1u, fs.InstanceSlice.InstanceCount), UINT32_MAX);
        for (const auto& item : fs.DrawList.OpaqueQueue) {
            uint32_t instIdx = UINT32_MAX;
            if (item.IsSkinned) {
                if (item.SkinIndex < fs.InstanceSlice.WorldSkinToInstanceIndex.size()) {
                    instIdx = fs.InstanceSlice.WorldSkinToInstanceIndex[item.SkinIndex];
                }
            } else if (item.WorldMeshIndex < fs.InstanceSlice.WorldMeshToInstanceIndex.size()) {
                instIdx = fs.InstanceSlice.WorldMeshToInstanceIndex[item.WorldMeshIndex];
            }
            if (instIdx >= fs.InstanceSlice.InstanceCount) continue;
            if (item.SubmeshIndex > 0u) {
                isMultiSubmeshInstance[instIdx] = 1u;
            }
            if (firstSubmeshForInstance[instIdx] == UINT32_MAX) {
                firstSubmeshForInstance[instIdx] = item.SubmeshIndex;
            } else if (firstSubmeshForInstance[instIdx] != item.SubmeshIndex) {
                isMultiSubmeshInstance[instIdx] = 1u;
            }
        }

        std::vector<DAGInstanceInput> dagInputs;
        std::vector<GPUInstanceBucketPatch> bucketPatches(fs.InstanceSlice.InstanceCount);
        std::unordered_map<uint64_t, uint8_t> seenInstanceSubmesh;
        seenInstanceSubmesh.reserve(fs.DrawList.OpaqueQueue.size());
        const uint32_t maxInstances = m_Owner->m_DAGSelector.GetMaxInstances();

        const bool wantsMeshShader = b.EffectiveRoute &&
            (b.EffectiveRoute->GeometryRoute == EffectiveGeometryRoute::VisibilityTaskMesh);
        if (wantsMeshShader && !m_Owner->m_Pass.HasMeshShaderPipeline()) {
            if (context.View) {
                context.View->Diagnostics().AddFallback(
                    "visibility_mesh_shader_downgraded: " + m_Owner->m_Pass.GetMeshShaderDiagnostic());
            }
        }
        const bool useMeshShaderForFrame = wantsMeshShader && m_Owner->m_Pass.HasMeshShaderPipeline();
        const bool cutoutRasterReady = m_Owner->m_Pass.HasCutoutRasterPipelines() &&
            (!useMeshShaderForFrame || m_Owner->m_Pass.HasCutoutMeshRasterPipelines());

        uint32_t eligibleCount = 0u;
        uint32_t fallbackCount = 0u;
        uint32_t skeletalCount = 0u;
        uint32_t visBindlessGraphCount = 0u;
        uint32_t visGraphFallbackCount = 0u;

        for (auto& item : fs.DrawList.OpaqueQueue) {
            const bool itemIsSSS = fs.UseSSS && item.Surface.SubsurfaceEnabled && item.Surface.SubsurfaceRadius > 0.0f;
            const bool itemDualCoatAndSheen =
                ((item.Surface.ClearcoatStrength > 0.001f) || (std::abs(item.Surface.AnisotropyStrength) > 0.001f)) &&
                item.Surface.SheenEnabled;
            const bool isMaterialGraph = (item.Surface.Evaluation == SurfaceEvaluation::MaterialGraph);
            const bool isSupportedBindlessGraph =
                isMaterialGraph &&
                item.CustomGeneration &&
                item.CustomGeneration->HasVisMaterialEvalPass &&
                item.CustomGeneration->VisMaterialEvalCSBytecode.IsValid() &&
                item.CustomGeneration->VisMaterialEvalLayoutHash32 != 0u &&
                item.CustomGeneration->BindlessMinRequiredTier <= reg.GetTierBudget().Tier &&
                m_Owner->m_Pass.IsTwoStageResolveAvailable();
            const bool isDeformedSkin = item.IsSkinned &&
                item.SkinIndex < fs.DeformedSkinSlice.SkinAllocations.size() &&
                fs.DeformedSkinSlice.SkinAllocations[item.SkinIndex].Valid &&
                fs.DeformedSkinSlice.DeformedArenaBuffer &&
                fs.DeformedSkinSlice.DeformedArenaBuffer->IsValid();
            const auto elig = ClassifyMaterialVisibilityEligibility(
                *b.EffectiveRoute, item.SurfaceType, item.IsSkinned,
                item.UseCustomShader, isMaterialGraph, isSupportedBindlessGraph, itemIsSSS, isDeformedSkin);
            const bool isCutoutEligible = (elig == MaterialVisibilityEligibility::EligibleBuiltInCutout) && cutoutRasterReady;
            uint32_t wpoSlot = UINT32_MAX;
            const bool itemHasWPO =
                (elig == MaterialVisibilityEligibility::EligibleSupportedMaterialGraph) &&
                item.CustomGeneration && item.CustomGeneration->HasVisWPOPass;
            if (itemHasWPO) {
                const uint32_t h32 = item.CustomGeneration->VisMaterialEvalLayoutHash32;
                const bool wpoReady = m_Owner->m_Pass.HasWPORasterPipelines() &&
                    (!useMeshShaderForFrame || (m_Owner->m_Pass.HasWPOMeshRasterPipelines() &&
                                                item.CustomGeneration->VisWPOMeshMSBytecode.IsValid()));
                if (wpoReady) {
                    for (uint32_t w = 0u; w < kMaxActiveWPOPassSlots; ++w) {
                        if ((m_Owner->m_DeclaredWPOMask & (1u << w)) != 0u &&
                            m_Owner->m_ActiveWPOSlots[w].LayoutHash32 == h32 &&
                            m_Owner->m_ActiveWPOSlots[w].Cull == item.CullMode) {
                            wpoSlot = w;
                            break;
                        }
                    }
                }
            }
            if ((elig != MaterialVisibilityEligibility::EligibleBuiltInOpaque &&
                 elig != MaterialVisibilityEligibility::EligibleSupportedMaterialGraph &&
                 !isCutoutEligible) ||
                (!isMaterialGraph && itemDualCoatAndSheen) ||
                (itemHasWPO && wpoSlot == UINT32_MAX)) {
                if (elig == MaterialVisibilityEligibility::FallbackForwardSkeletal) {
                    ++skeletalCount;
                } else {
                    if (isMaterialGraph && b.EffectiveRoute->VisibilityBufferActive &&
                        b.EffectiveRoute->MaterialRoute == EffectiveMaterialBindingRoute::BindlessSpace9) {
                        ++visGraphFallbackCount;
                    }
                    ++fallbackCount;
                }
                continue;
            }
            uint32_t instIdx = UINT32_MAX;
            uint32_t drawIndexCount = 0u;
            if (isDeformedSkin) {
                if (item.SkinIndex >= fs.InstanceSlice.WorldSkinToInstanceIndex.size()) {
                    ++skeletalCount;
                    continue;
                }
                instIdx = fs.InstanceSlice.WorldSkinToInstanceIndex[item.SkinIndex];
                drawIndexCount = fs.DeformedSkinSlice.SkinAllocations[item.SkinIndex].TotalIndexCount;
                if (instIdx == UINT32_MAX || instIdx >= fs.InstanceSlice.InstanceCount || drawIndexCount == 0u) {
                    ++skeletalCount;
                    continue;
                }
            } else {
                if (item.WorldMeshIndex >= fs.InstanceSlice.WorldMeshToInstanceIndex.size() ||
                    item.WorldMeshIndex >= fs.InstanceSlice.WorldMeshArenaHandles.size() ||
                    !item.Mesh || !item.Mesh->IsValid()) {
                    ++fallbackCount;
                    continue;
                }
                instIdx = fs.InstanceSlice.WorldMeshToInstanceIndex[item.WorldMeshIndex];
                const ArenaGeometryHandle& geo = fs.InstanceSlice.WorldMeshArenaHandles[item.WorldMeshIndex];
                if (instIdx == UINT32_MAX || instIdx >= fs.InstanceSlice.InstanceCount || !geo.Valid || geo.IndexCount == 0u) {
                    ++fallbackCount;
                    continue;
                }
                drawIndexCount = geo.IndexCount;
                const auto& slices = item.Mesh->GetLODSlices();
                if (item.LODIndex < slices.size()) {
                    drawIndexCount = slices[item.LODIndex].IndexCount;
                }
            }
            const uint32_t cullIdx = BucketIndexForSurfaceAndCull(item.SurfaceType, item.CullMode);
            if (isDeformedSkin) {
                if (wpoSlot != UINT32_MAX || item.SurfaceType != SurfaceType::Opaque ||
                    cullIdx >= 3u || (m_Owner->m_DeclaredDeformedCullMask & (1u << cullIdx)) == 0u) {
                    ++skeletalCount;
                    continue;
                }
            } else if (wpoSlot == UINT32_MAX && (m_Owner->m_DeclaredCullMask & (1u << cullIdx)) == 0u) {
                ++fallbackCount;
                continue;
            }
            const uint64_t submeshKey = (static_cast<uint64_t>(instIdx) << 32u) |
                                        (static_cast<uint64_t>(item.SubmeshIndex & 0xFFFFu) << 16u) |
                                        static_cast<uint64_t>(item.LODIndex & 0xFFFFu);
            if (auto seenIt = seenInstanceSubmesh.find(submeshKey); seenIt != seenInstanceSubmesh.end()) {
                if (seenIt->second != 0u) {
                    item.HandledByVisibilityBuffer = true;
                } else {
                    ++fallbackCount;
                }
                continue;
            }
            seenInstanceSubmesh.emplace(submeshKey, 0u);

            if (drawIndexCount == 0u || dagInputs.size() >= maxInstances) {
                if (isDeformedSkin) {
                    ++skeletalCount;
                } else {
                    ++fallbackCount;
                }
                continue;
            }

            // Pack space9 GPUBindlessMaterialRecord (either MaterialGraph ParamHeap or built-in PBR)
            BindlessResourceHandle matHandle{};
            uint32_t texFlags = (item.CullMode == CullMode::None) ? kVisMaterialFlagTwoSided : 0u;
            uint32_t dagMatFlags = texFlags;

            if (elig == MaterialVisibilityEligibility::EligibleSupportedMaterialGraph) {
                const auto& gen = *item.CustomGeneration;
                const uint32_t payloadBytes = std::max(64u, gen.VisMaterialEvalParamPayloadBytes);
                std::vector<uint8_t> paramBlock(payloadBytes, 0u);
                auto* header = reinterpret_cast<uint32_t*>(paramBlock.data());
                for (size_t s = 0u; s < 8u; ++s) {
                    header[s] = reg.GetFallbackWhiteIndex();
                    header[8u + s] = RHIBindlessRegistry::SamplerAniso16xIndex;
                }

                for (size_t ti = 0u; ti < item.TextureRequests.size() && ti < 8u; ++ti) {
                    const auto& req = item.TextureRequests[ti];
                    const uint32_t slot = std::min<uint32_t>(req.Address.RegisterIndex, 7u);
                    if (req.Native && req.Native->IsValid()) {
                        const RHITexture* tex = req.Native.get();
                        const auto texH = tex->GetHandle();
                        const uint64_t slotAndGen = (static_cast<uint64_t>(texH.Slot) << 32u) |
                                                    static_cast<uint64_t>(texH.Generation);
                        auto cacheIt = m_Owner->m_TextureCache.find(tex);
                        if (cacheIt != m_Owner->m_TextureCache.end() &&
                            cacheIt->second.SRV == tex->GetSRV() &&
                            cacheIt->second.SlotAndGen == slotAndGen &&
                            cacheIt->second.Handle.IsValid()) {
                            cacheIt->second.LastUsedFrame = m_Owner->m_CacheFrameCounter;
                            header[slot] = cacheIt->second.Handle.Index;
                        } else {
                            const auto h = reg.RegisterTextureHandle(*tex);
                            if (h.IsValid()) {
                                m_Owner->m_TextureCache[tex] = {
                                    h, tex->GetSRV(), slotAndGen, m_Owner->m_CacheFrameCounter
                                };
                                header[slot] = h.Index;
                            }
                        }
                    }
                    uint32_t smpIdx = RHIBindlessRegistry::SamplerAniso16xIndex;
                    for (const auto& sp : gen.BindingPlan.Samplers) {
                        if (sp.Address == ShaderAddress{ 1u, req.Address.RegisterIndex }) {
                            switch (sp.Policy) {
                                case ShaderSamplerPolicy::LinearClamp:  smpIdx = RHIBindlessRegistry::SamplerLinearClampIndex; break;
                                case ShaderSamplerPolicy::LinearRepeat: smpIdx = RHIBindlessRegistry::SamplerLinearRepeatIndex; break;
                                case ShaderSamplerPolicy::PointClamp:   smpIdx = RHIBindlessRegistry::SamplerPointClampIndex; break;
                                case ShaderSamplerPolicy::PointRepeat:  smpIdx = RHIBindlessRegistry::SamplerPointRepeatIndex; break;
                                default:                                smpIdx = RHIBindlessRegistry::SamplerAniso16xIndex; break;
                            }
                            break;
                        }
                    }
                    header[8u + slot] = smpIdx;
                }

                for (const auto& cb : item.PackedConstants.Buffers) {
                    if (cb.Address == ShaderAddress{ 0u, 2u } && !cb.Bytes.empty() && payloadBytes > 64u) {
                        const size_t copyBytes = std::min<size_t>(cb.Bytes.size(), payloadBytes - 64u);
                        std::memcpy(paramBlock.data() + 64u, cb.Bytes.data(), copyBytes);
                        break;
                    }
                }

                const uint64_t paramHash = HashGraphParamContent(gen.VisMaterialEvalLayoutHash32, paramBlock);
                auto& gBucket = m_Owner->m_GraphParamCache[paramHash];
                for (auto& cached : gBucket) {
                    if (cached.LayoutHash32 == gen.VisMaterialEvalLayoutHash32 &&
                        cached.ParamBytes == paramBlock &&
                        cached.MatHandle.IsValid() && cached.ParamHandle.IsValid()) {
                        cached.LastUsedFrame = m_Owner->m_CacheFrameCounter;
                        matHandle = cached.MatHandle;
                        break;
                    }
                }
                if (!matHandle.IsValid()) {
                    const auto paramHandle = reg.AllocateMaterialGraphParamBlock(paramBlock.data(), payloadBytes);
                    if (!paramHandle.IsValid()) {
                        ++fallbackCount;
                        ++visGraphFallbackCount;
                        continue;
                    }
                    GPUBindlessMaterialRecord matRec{};
                    matRec.TextureIndices1AndMeta = {
                        paramHandle.Index,
                        gen.VisMaterialEvalLayoutHash32,
                        PackBindlessMaterialMeta(RHIBindlessRegistry::SamplerAniso16xIndex, 0u, static_cast<uint16_t>(texFlags)),
                        1u
                    };
                    matHandle = reg.RegisterMaterialRecord(matRec);
                    if (!matHandle.IsValid()) {
                        reg.FreeMaterialGraphParamBlock(paramHandle, {});
                        ++fallbackCount;
                        ++visGraphFallbackCount;
                        continue;
                    }
                    if (matHandle.Index >= 1u) {
                        gBucket.push_back({
                            gen.VisMaterialEvalLayoutHash32,
                            std::move(paramBlock),
                            paramHandle,
                            matHandle,
                            m_Owner->m_CacheFrameCounter
                        });
                        ++m_Owner->m_ActiveCachedMaterials;
                    }
                }

                const bool alreadyRegistered = std::any_of(
                    m_Owner->m_ActiveGraphEvaluators.begin(),
                    m_Owner->m_ActiveGraphEvaluators.end(),
                    [&](const auto& ev) { return ev.LayoutHash == gen.VisMaterialEvalLayoutHash; });
                if (!alreadyRegistered) {
                    m_Owner->m_ActiveGraphEvaluators.push_back({
                        gen.VisMaterialEvalLayoutHash,
                        gen.VisMaterialEvalLayoutHash32,
                        gen.VisMaterialEvalCSBytecode,
                        gen.HasVisWPOPass ? gen.VisStage1ExtractWPOCSBytecode : RHI::RHIShaderBytecode{}
                    });
                }
                dagMatFlags = kVisMaterialFlagMaterialGraph | texFlags;
                ++visBindlessGraphCount;
            } else {
                const uint32_t shadingMode = static_cast<uint32_t>(
                    std::clamp(static_cast<int>(std::lround(item.PushConsts.Params.y)), 0, 6));
                const auto& surf = item.Surface;
                auto regSlot = [&](RHITextureSlot slot, uint32_t flagBit, uint32_t fallbackIdx) -> uint32_t {
                    const size_t idx = static_cast<size_t>(slot);
                    if ((surf.TextureFlags & (1u << idx)) != 0u &&
                        idx < surf.Textures.size() && surf.Textures[idx].Native && surf.Textures[idx].Native->IsValid()) {
                        const RHITexture* tex = surf.Textures[idx].Native.get();
                        const auto texH = tex->GetHandle();
                        const uint64_t slotAndGen = (static_cast<uint64_t>(texH.Slot) << 32u) |
                                                    static_cast<uint64_t>(texH.Generation);
                        auto cacheIt = m_Owner->m_TextureCache.find(tex);
                        if (cacheIt != m_Owner->m_TextureCache.end() &&
                            cacheIt->second.SRV == tex->GetSRV() &&
                            cacheIt->second.SlotAndGen == slotAndGen &&
                            cacheIt->second.Handle.IsValid()) {
                            cacheIt->second.LastUsedFrame = m_Owner->m_CacheFrameCounter;
                            texFlags |= flagBit;
                            return cacheIt->second.Handle.Index;
                        }
                        const auto h = reg.RegisterTextureHandle(*tex);
                        if (h.IsValid()) {
                            m_Owner->m_TextureCache[tex] = {
                                h, tex->GetSRV(), slotAndGen, m_Owner->m_CacheFrameCounter
                            };
                            texFlags |= flagBit;
                            return h.Index;
                        }
                    }
                    return fallbackIdx;
                };
                const uint32_t albedoIdx   = regSlot(RHITextureSlot::Albedo,    kVisMaterialFlagHasAlbedoTex,   reg.GetFallbackWhiteIndex());
                const uint32_t normalIdx   = regSlot(RHITextureSlot::Normal,    kVisMaterialFlagHasNormalTex,   reg.GetFallbackFlatNormalIndex());
                const uint32_t roughIdx    = regSlot(RHITextureSlot::Roughness, kVisMaterialFlagHasRoughTex,    reg.GetFallbackHalfRoughnessIndex());
                const uint32_t metalIdx    = regSlot(RHITextureSlot::Metallic,  kVisMaterialFlagHasMetalTex,    reg.GetFallbackBlackIndex());
                const uint32_t aoIdx       = regSlot(RHITextureSlot::AO,        kVisMaterialFlagHasAOTex,       reg.GetFallbackWhiteIndex());
                const uint32_t emissiveIdx = regSlot(RHITextureSlot::Emissive,  kVisMaterialFlagHasEmissiveTex, reg.GetFallbackBlackIndex());
                if (shadingMode == 6u && (texFlags & kVisMaterialFlagHasRoughTex) != 0u) {
                    texFlags |= kVisMaterialFlagPackedORM;
                }
                if (item.SurfaceType == SurfaceType::Cutout) {
                    texFlags |= kVisMaterialFlagCutout;
                }

                GPUBindlessMaterialRecord matRec{};
                matRec.BaseColor = item.PushConsts.ColorPrimary;
                matRec.SecondaryColor = (shadingMode == 3u || shadingMode >= 5u)
                    ? glm::vec4(surf.EmissionColor, surf.EmissionIntensity)
                    : item.PushConsts.ColorSecondary;
                matRec.PBRParams = {
                    item.PushConsts.Params.z,
                    item.PushConsts.Params.w,
                    1.0f,
                    surf.NormalStrength
                };
                matRec.UVAndCoat = (shadingMode < 5u)
                    ? glm::vec4(item.PushConsts.Params.x, item.PushConsts.Params.x, 0.0f, 0.0f)
                    : glm::vec4(surf.UVScale.x, surf.UVScale.y, surf.UVOffset.x, surf.UVOffset.y);
                matRec.ExtraMaterial = {
                    surf.ClearcoatStrength,
                    surf.ClearcoatRoughness,
                    surf.AnisotropyStrength,
                    surf.SheenEnabled ? surf.SheenRoughness : -1.0f
                };
                matRec.SheenAndSSS = surf.SheenEnabled ? glm::vec4(surf.SheenColor, 0.0f) : glm::vec4(0.0f);
                if (item.SurfaceType == SurfaceType::Cutout) {
                    matRec.SheenAndSSS.w = std::clamp(surf.AlphaCutoff, 0.0f, 1.0f);
                }
                matRec.TextureIndices0 = { albedoIdx, normalIdx, roughIdx, metalIdx };
                matRec.TextureIndices1AndMeta = {
                    aoIdx,
                    emissiveIdx,
                    PackBindlessMaterialMeta(RHIBindlessRegistry::SamplerAniso16xIndex, shadingMode, texFlags),
                    1u
                };

                const uint64_t matHash = HashBindlessMaterialContent(matRec);
                auto& bucket = m_Owner->m_MaterialCache[matHash];
                for (auto& cached : bucket) {
                    if (cached.Handle.IsValid() && BindlessMaterialContentEquals(cached.Record, matRec)) {
                        cached.LastUsedFrame = m_Owner->m_CacheFrameCounter;
                        matHandle = cached.Handle;
                        break;
                    }
                }
                if (!matHandle.IsValid()) {
                    matHandle = reg.RegisterMaterialRecord(matRec);
                    if (!matHandle.IsValid()) {
                        ++fallbackCount;
                        continue;
                    }
                    if (matHandle.Index >= 1u) {
                        bucket.push_back({ matRec, matHandle, m_Owner->m_CacheFrameCounter });
                        ++m_Owner->m_ActiveCachedMaterials;
                    }
                }
                dagMatFlags = kVisMaterialFlagBuiltInOpaque | texFlags;
            }

            if (isDeformedSkin) {
                dagMatFlags |= kVisMaterialFlagDeformedArena;
            }

            DAGInstanceInput dagIn{};
            dagIn.InstanceIndex = instIdx;
            dagIn.MaterialIndex = matHandle.Index;
            dagIn.MaterialFlags = dagMatFlags;
            dagIn.PartitionBase = 1u + static_cast<uint32_t>(dagInputs.size());
            dagIn.Reserved0 = 0x80000000u | (item.LODIndex & 0xFFu);
            dagIn.Reserved1 = (isMultiSubmeshInstance[instIdx] != 0u)
                ? (0x80000000u | (item.SubmeshIndex & 0x7FFFFFFFu))
                : 0u;
            dagInputs.push_back(dagIn);
            if (instIdx < bucketPatches.size()) {
                bucketPatches[instIdx] = {
                    (wpoSlot != UINT32_MAX) ? (kGPUPipelineBucketWPOBase + wpoSlot) : cullIdx,
                    static_cast<uint8_t>(item.CullMode == CullMode::None ? 1u : 0u),
                    1u,
                    static_cast<uint8_t>(item.SurfaceType == SurfaceType::Cutout ? 1u : 0u),
                    static_cast<uint8_t>(wpoSlot != UINT32_MAX ? 1u : 0u)
                };
            }

            if (wpoSlot != UINT32_MAX) {
                m_Owner->m_ActiveWPOMask |= (1u << wpoSlot);
            } else if (isDeformedSkin) {
                m_Owner->m_ActiveDeformedCullMask |= (1u << cullIdx);
            } else {
                m_Owner->m_ActiveCullMask |= (1u << cullIdx);
            }
            seenInstanceSubmesh[submeshKey] = 1u;
            item.HandledByVisibilityBuffer = true;
            ++eligibleCount;
        }

        if (!fs.OpaqueBatchesPrepared || eligibleCount > 0u) {
            if (eligibleCount > 0u) {
                SceneDrawListBuilder::SortOpaqueQueue(fs.DrawList);
            }
            if (!fs.DrawListBuilder->PrepareOpaqueBatches(*context.View, fs.DrawList)) {
                return RenderPassResult::Failed("VisBufferDAGSelect: PrepareOpaqueBatches failed");
            }
            fs.OpaqueBatchesPrepared = true;
            ++fs.OpaqueBatchPrepCount;
        }

        if (!reg.FlushMaterialHeap()) {
            return RenderPassResult::Failed("VisBufferDAGSelect: failed flushing space9 material heap");
        }
        if (!m_Owner->m_Pass.BeginFrame()) {
            return RenderPassResult::Failed("VisBufferDAGSelect: VisibilityBufferPass BeginFrame failed");
        }
        if (fs.World && !m_Owner->m_Pass.SetWindEnvironment(fs.World->Wind)) {
            return RenderPassResult::Failed("VisBufferDAGSelect: VisibilityBufferPass SetWindEnvironment failed");
        }

        m_Owner->m_UseMeshShaderForFrame = useMeshShaderForFrame;
        m_Owner->m_PreparedEligibleCount = eligibleCount;
        m_Owner->m_LastDAGInputCount = static_cast<uint32_t>(dagInputs.size());
        m_Owner->m_LastActiveCullMask = m_Owner->m_ActiveCullMask;
        m_Owner->m_LastUsedMeshShader = useMeshShaderForFrame && !dagInputs.empty();
        {
            uint32_t wpoCount = 0u;
            for (uint32_t w = 0u; w < kMaxActiveWPOPassSlots; ++w) {
                if ((m_Owner->m_ActiveWPOMask & (1u << w)) != 0u) ++wpoCount;
            }
            m_Owner->m_LastActiveWPOCount = wpoCount;
        }

        if (!dagInputs.empty()) {
            if (fs.InstanceStream && !fs.InstanceStream->PatchMaterialBuckets(fs.InstanceSlice, bucketPatches)) {
                return RenderPassResult::Failed("VisBufferDAGSelect: PatchMaterialBuckets failed");
            }
            const glm::mat4 projZO = context.Camera->GetProjectionMatrixZO();
            const bool isPersp = std::abs(projZO[2][3]) > 0.5f;
            const float projScalePx = 0.5f * std::abs(projZO[1][1]) * static_cast<float>(std::max(1u, b.Height));
            const LODSelectionPolicy lodPolicy = LODSelectionPolicy::FromSettings(*context.Settings);
            const float biasFactor = std::exp2(std::clamp(lodPolicy.LODBias, -8.0f, 8.0f));
            const float errThresh = std::max(0.1f, lodPolicy.MaxProjectedPixelError / biasFactor);

            const bool histHiZValid = viewRes.OcclusionHiZ.IsHistoryValid(
                viewRes.OcclusionHiZ.GetWidth(), viewRes.OcclusionHiZ.GetHeight(), b.ViewKey, viewRes.HiZTargetGeneration);

            DAGCutConstants cutCB{};
            cutCB.CameraPosAndNear = glm::vec4(context.Camera->GetPosition(), std::max(0.001f, context.Camera->GetNearClip()));
            cutCB.ProjectionParams = glm::vec4(projScalePx, errThresh, static_cast<float>(std::max(1u, b.Height)), isPersp ? 1.0f : 0.0f);
            cutCB.Budgets = glm::uvec4(
                static_cast<uint32_t>(dagInputs.size()),
                m_Owner->m_DAGSelector.GetMaxOutputClusters(),
                512u,
                m_Owner->m_DAGSelector.GetMaxOutputClusters());
            cutCB.FlagsAndArena = glm::uvec4(
                kDAGCutFlagEnableFrustum | kDAGCutFlagEnableNormalCone | kDAGCutFlagEnableQueueRoute,
                static_cast<uint32_t>(fs.GeometryArena->GetBuffer()->GetSize()),
                1u,
                0u);
            PackMatrixColumns(b.ViewProjectionZO, cutCB.ViewProjCol0, cutCB.ViewProjCol1, cutCB.ViewProjCol2, cutCB.ViewProjCol3);
            PackMatrixColumns(
                histHiZValid ? viewRes.OcclusionHiZ.GetHistoryViewProj() : b.ViewProjectionZO,
                cutCB.PrevViewProjCol0, cutCB.PrevViewProjCol1, cutCB.PrevViewProjCol2, cutCB.PrevViewProjCol3);
            PackMatrixColumns(context.Camera->GetViewMatrix(), cutCB.ViewCol0, cutCB.ViewCol1, cutCB.ViewCol2, cutCB.ViewCol3);
            cutCB.HiZParams = glm::vec4(
                static_cast<float>(viewRes.OcclusionHiZ.GetWidth()),
                static_cast<float>(viewRes.OcclusionHiZ.GetHeight()),
                static_cast<float>(viewRes.OcclusionHiZ.GetLevelCount()),
                histHiZValid ? 1.0f : 0.0f);
            cutCB.CullThresholds = glm::vec4(
                1e-4f,
                1e-4f,
                context.Settings->NaniteSWThresholdPx,
                static_cast<float>(std::max(1u, b.Width)));

            if (!m_Owner->m_DAGSelector.Prepare(cutCB, dagInputs, *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer, &viewRes.OcclusionHiZ, fs.DeformedSkinSlice.DeformedArenaBuffer) ||
                !m_Owner->m_DAGSelector.DeclareSelectReads(*context.Graph, GetName(), *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer, fs.DeformedSkinSlice.DeformedArenaBuffer)) {
                return RenderPassResult::Failed("VisBufferDAGSelect: GPUClusterDAGSelector prepare failed: " + m_Owner->m_DAGSelector.GetDiagnostic());
            }

            if (!m_Owner->m_Pass.PrepareIndirectDrawData(
                    b.ViewProjectionZO, context.Camera->GetPosition(),
                    fs.InstanceSlice.Buffer, m_Owner->m_DAGSelector.GetVisDrawRecordsBuffer(), b.TimeParams)) {
                return RenderPassResult::Failed("VisBufferDAGSelect: PrepareIndirectDrawData failed: " + m_Owner->m_Pass.GetDiagnostic());
            }

            GPUClusterCullPrepParams cullParams{};
            cullParams.ViewMatrix = context.Camera->GetViewMatrix();
            cullParams.ProjMatrixZO = projZO;
            cullParams.CameraPosition = context.Camera->GetPosition();
            cullParams.NearClip = context.Camera->GetNearClip();
            cullParams.ViewID = b.ViewKey;
            cullParams.TargetGeneration = viewRes.HiZTargetGeneration;
            cullParams.ModeFlags = kGPUClusterCullEnableFrustum |
                                   kGPUClusterCullEnableNormalCone |
                                   kGPUClusterCullEnableHiZ |
                                   kGPUClusterCullDAGSelectedMode;
            const bool swActive = b.EnableSWRasterAndDepthExport && m_Owner->IsSWRasterAvailable() &&
                                  context.Settings->NaniteSWThresholdPx > 0.0f;
            m_Owner->m_SWRasterActiveForFrame = swActive;
            m_Owner->m_LastSWRasterActive = swActive;
            cullParams.RequiredFlags = kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident;
            cullParams.ExcludedFlags = kGPUInstanceFlagCutout | kGPUInstanceFlagIsSkinned | kGPUInstanceFlagHasWPO;

            for (uint32_t c = 0u; c < 6u; ++c) {
                if ((m_Owner->m_ActiveCullMask & (1u << c)) == 0u) continue;
                const bool isCutout = IsCutoutBucket(c);
                cullParams.RequiredFlags = kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident |
                                           (isCutout ? kGPUInstanceFlagCutout : 0u);
                cullParams.ExcludedFlags = kGPUInstanceFlagIsSkinned | kGPUInstanceFlagHasWPO |
                                           (isCutout ? 0u : kGPUInstanceFlagCutout);
                if (!isCutout && swActive) {
                    cullParams.ModeFlags |= kGPUClusterCullSkipSWRaster;
                } else {
                    cullParams.ModeFlags &= ~kGPUClusterCullSkipSWRaster;
                }
                cullParams.BucketFilter = c;
                if (!m_Owner->m_Cullers[c].PrepareTwoPhaseDAG(
                        fs.InstanceSlice, *fs.GeometryArena,
                        *m_Owner->m_DAGSelector.GetSelectedClustersBuffer(),
                        *m_Owner->m_DAGSelector.GetMeshTaskArgBuffer(),
                        m_Owner->m_DAGSelector.GetMaxOutputClusters(),
                        cullParams, viewRes.OcclusionHiZ)) {
                    return RenderPassResult::Failed("VisBufferDAGSelect: GPUClusterCuller prepare failed: " + m_Owner->m_Cullers[c].GetDiagnostic());
                }
                if (m_Owner->m_UseMeshShaderForFrame) {
                    const auto* p1Arg = m_Owner->m_Cullers[c].GetActivePhase1MeshTaskArgBuffer();
                    const auto* p1Lkp = m_Owner->m_Cullers[c].GetActivePhase1LookupBuffer();
                    const auto* p2Arg = m_Owner->m_Cullers[c].GetActivePhase2MeshTaskArgBuffer();
                    const auto* p2Lkp = m_Owner->m_Cullers[c].GetActivePhase2LookupBuffer();
                    const bool preparedMeshSlots = isCutout
                        ? (m_Owner->m_Pass.PrepareCutoutMeshIndirectSlot(
                               c - 3u, b.ViewProjectionZO, context.Camera->GetPosition(),
                               fs.GeometryArena->GetBuffer(), fs.InstanceSlice.Buffer,
                               m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p1Arg, p1Lkp, b.TimeParams) &&
                           m_Owner->m_Pass.PrepareCutoutMeshIndirectSlot(
                               c, b.ViewProjectionZO, context.Camera->GetPosition(),
                               fs.GeometryArena->GetBuffer(), fs.InstanceSlice.Buffer,
                               m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p2Arg, p2Lkp, b.TimeParams))
                        : (m_Owner->m_Pass.PrepareMeshIndirectSlot(
                               c, b.ViewProjectionZO, context.Camera->GetPosition(),
                               fs.GeometryArena->GetBuffer(), fs.InstanceSlice.Buffer,
                               m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p1Arg, p1Lkp) &&
                           m_Owner->m_Pass.PrepareMeshIndirectSlot(
                               3u + c, b.ViewProjectionZO, context.Camera->GetPosition(),
                               fs.GeometryArena->GetBuffer(), fs.InstanceSlice.Buffer,
                               m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p2Arg, p2Lkp));
                    if (!preparedMeshSlots) {
                        return RenderPassResult::Failed("VisBufferDAGSelect: PrepareMeshIndirectSlot failed: " + m_Owner->m_Pass.GetDiagnostic());
                    }
                }
            }

            cullParams.ModeFlags &= ~kGPUClusterCullSkipSWRaster;
            for (uint32_t w = 0u; w < kMaxActiveWPOPassSlots; ++w) {
                if ((m_Owner->m_ActiveWPOMask & (1u << w)) == 0u) continue;
                cullParams.RequiredFlags = kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident | kGPUInstanceFlagHasWPO;
                cullParams.ExcludedFlags = kGPUInstanceFlagIsSkinned | kGPUInstanceFlagCutout;
                cullParams.BucketFilter = kGPUPipelineBucketWPOBase + w;
                if (!m_Owner->m_WPOCullers[w].PrepareTwoPhaseDAG(
                        fs.InstanceSlice, *fs.GeometryArena,
                        *m_Owner->m_DAGSelector.GetSelectedClustersBuffer(),
                        *m_Owner->m_DAGSelector.GetMeshTaskArgBuffer(),
                        m_Owner->m_DAGSelector.GetMaxOutputClusters(),
                        cullParams, viewRes.OcclusionHiZ)) {
                    return RenderPassResult::Failed("VisBufferDAGSelect: WPO GPUClusterCuller prepare failed: " + m_Owner->m_WPOCullers[w].GetDiagnostic());
                }
                if (m_Owner->m_UseMeshShaderForFrame) {
                    const auto* p1Arg = m_Owner->m_WPOCullers[w].GetActivePhase1MeshTaskArgBuffer();
                    const auto* p1Lkp = m_Owner->m_WPOCullers[w].GetActivePhase1LookupBuffer();
                    const auto* p2Arg = m_Owner->m_WPOCullers[w].GetActivePhase2MeshTaskArgBuffer();
                    const auto* p2Lkp = m_Owner->m_WPOCullers[w].GetActivePhase2LookupBuffer();
                    const bool preparedWPOSlots =
                        m_Owner->m_Pass.PrepareWPOMeshIndirectSlot(
                            w, b.ViewProjectionZO, context.Camera->GetPosition(),
                            fs.GeometryArena->GetBuffer(), fs.InstanceSlice.Buffer,
                            m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p1Arg, p1Lkp, b.TimeParams) &&
                        m_Owner->m_Pass.PrepareWPOMeshIndirectSlot(
                            kMaxActiveWPOPassSlots + w, b.ViewProjectionZO, context.Camera->GetPosition(),
                            fs.GeometryArena->GetBuffer(), fs.InstanceSlice.Buffer,
                            m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p2Arg, p2Lkp, b.TimeParams);
                    if (!preparedWPOSlots) {
                        return RenderPassResult::Failed("VisBufferDAGSelect: PrepareWPOMeshIndirectSlot failed: " + m_Owner->m_Pass.GetDiagnostic());
                    }
                }
            }
            for (uint32_t d = 0u; d < 3u; ++d) {
                if ((m_Owner->m_ActiveDeformedCullMask & (1u << d)) == 0u) continue;
                cullParams.RequiredFlags = kGPUInstanceFlagVisible | kGPUInstanceFlagIsSkinned | kGPUInstanceFlagDeformedArena;
                cullParams.ExcludedFlags = kGPUInstanceFlagCutout | kGPUInstanceFlagHasWPO;
                if (swActive) {
                    cullParams.ModeFlags |= kGPUClusterCullSkipSWRaster;
                } else {
                    cullParams.ModeFlags &= ~kGPUClusterCullSkipSWRaster;
                }
                cullParams.BucketFilter = d;
                if (!m_Owner->m_DeformedCullers[d].PrepareTwoPhaseDAG(
                        fs.InstanceSlice, *fs.GeometryArena,
                        *m_Owner->m_DAGSelector.GetSelectedClustersBuffer(),
                        *m_Owner->m_DAGSelector.GetMeshTaskArgBuffer(),
                        m_Owner->m_DAGSelector.GetMaxOutputClusters(),
                        cullParams, viewRes.OcclusionHiZ,
                        fs.DeformedSkinSlice.DeformedArenaBuffer)) {
                    return RenderPassResult::Failed("VisBufferDAGSelect: Deformed GPUClusterCuller prepare failed: " + m_Owner->m_DeformedCullers[d].GetDiagnostic());
                }
                if (m_Owner->m_UseMeshShaderForFrame) {
                    const auto* p1Arg = m_Owner->m_DeformedCullers[d].GetActivePhase1MeshTaskArgBuffer();
                    const auto* p1Lkp = m_Owner->m_DeformedCullers[d].GetActivePhase1LookupBuffer();
                    const auto* p2Arg = m_Owner->m_DeformedCullers[d].GetActivePhase2MeshTaskArgBuffer();
                    const auto* p2Lkp = m_Owner->m_DeformedCullers[d].GetActivePhase2LookupBuffer();
                    const bool preparedDeformedSlots =
                        m_Owner->m_Pass.PrepareMeshIndirectSlot(
                            6u + d, b.ViewProjectionZO, context.Camera->GetPosition(),
                            fs.GeometryArena->GetBuffer(), fs.InstanceSlice.Buffer,
                            m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p1Arg, p1Lkp,
                            fs.DeformedSkinSlice.DeformedArenaBuffer) &&
                        m_Owner->m_Pass.PrepareMeshIndirectSlot(
                            9u + d, b.ViewProjectionZO, context.Camera->GetPosition(),
                            fs.GeometryArena->GetBuffer(), fs.InstanceSlice.Buffer,
                            m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p2Arg, p2Lkp,
                            fs.DeformedSkinSlice.DeformedArenaBuffer);
                    if (!preparedDeformedSlots) {
                        return RenderPassResult::Failed("VisBufferDAGSelect: PrepareMeshIndirectSlot (Deformed) failed: " + m_Owner->m_Pass.GetDiagnostic());
                    }
                }
            }
            m_Owner->m_HasEligibleDraws = true;
        } else {
            if (!m_Owner->m_Pass.PrepareDrawData(
                    b.ViewProjectionZO, context.Camera->GetPosition(), {}, fs.InstanceSlice.Buffer)) {
                return RenderPassResult::Failed("VisBufferDAGSelect: PrepareDrawData (empty) failed: " + m_Owner->m_Pass.GetDiagnostic());
            }
            m_Owner->m_HasEligibleDraws = false;
            m_Owner->m_LastSWRasterActive = false;
            m_Owner->m_LastUsedMeshShader = false;
        }

        const uint64_t visBytes = static_cast<uint64_t>(b.Width) * b.Height * 8ull;
        const uint64_t recBytes = static_cast<uint64_t>(b.Width) * b.Height * (8ull + 8ull + 8ull + 4ull);
        ReceiverSurfaceStats stats{};
        stats.Width = b.Width;
        stats.Height = b.Height;
        stats.EligibleVisDrawCount = eligibleCount;
        stats.FallbackForwardDrawCount = fallbackCount;
        stats.SkeletalForwardDrawCount = skeletalCount;
        stats.MaterialGraphBindlessDrawCount = fs.BindlessGraphDrawCount + visBindlessGraphCount;
        stats.MaterialGraphFixedFallbackCount = fs.BindlessGraphFallbackCount + visGraphFallbackCount;
        stats.OpaqueBatchPrepCount = fs.OpaqueBatchPrepCount;
        stats.VisBufferBytes = visBytes;
        stats.ReceiverTargetBytes = recBytes;
        stats.ActiveRouteEpoch = viewRes.ActiveRouteEpoch + 1u;
        stats.UsedInPlaceResolve = b.ResolveInPlace;
        stats.Valid = true;
        m_Owner->SetLastStats(stats);

        m_Owner->m_FramePrepared = true;
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::DAGSelectStagePass::Record(const RenderPassContext& context) {
        KITE_PROFILE_SCOPE("VisBufferDAGSelect::Record");
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_ActiveViewRes || !context.Commands) {
            return RenderPassResult::Failed("VisBufferDAGSelect: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisBufferDAGSelect: BeginPass failed");
        }
        if (m_Owner->m_HasEligibleDraws && m_Owner->m_DAGSelector.IsPrepared()) {
            if (!m_Owner->m_DAGSelector.RecordSelect(*context.Commands)) {
                return RenderPassResult::Failed("VisBufferDAGSelect: RecordSelect failed: " + m_Owner->m_DAGSelector.GetDiagnostic());
            }
            if (m_Owner->m_Binding->FrameState) {
                m_Owner->m_Binding->FrameState->DispatchCount += 3u;
            }
        }
        return {};
    }

    void VisibilityBufferScenePass::DAGSelectStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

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
        for (uint32_t d = 0u; d < 3u; ++d) {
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
        for (uint32_t d = 0u; d < 3u; ++d) {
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
        for (uint32_t d = 0u; d < 3u; ++d) {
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
        const auto& fs = *m_Owner->m_Binding->FrameState;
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
                        m_Owner->m_Cullers[c].GetActivePhase1LookupBuffer())) {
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
                        m_Owner->m_WPOCullers[w].GetActivePhase1LookupBuffer())) {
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
        for (uint32_t d = 0u; d < 3u; ++d) {
            if ((m_Owner->m_ActiveDeformedCullMask & (1u << d)) == 0u || !m_Owner->m_DeformedCullers[d].IsPrepared()) continue;
            if (m_Owner->m_UseMeshShaderForFrame) {
                if (!m_Owner->m_Pass.DeclareMeshRasterReads(
                        *context.Graph, GetName(), *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer,
                        m_Owner->m_DAGSelector.GetSelectedClustersBuffer(),
                        m_Owner->m_DeformedCullers[d].GetActivePhase1MeshTaskArgBuffer(),
                        m_Owner->m_DeformedCullers[d].GetActivePhase1LookupBuffer(),
                        fs.DeformedSkinSlice.DeformedArenaBuffer)) {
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
        if (((m_Owner->m_ActiveCullMask & 0x38u) != 0u || m_Owner->m_ActiveWPOMask != 0u) &&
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
        vd.clearValue.depthStencil.depth = 1.0f;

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
                        b.Width, b.Height, RHIBindlessRegistry::Get(), slot.Cull, fs.ReverseWinding, w);
                    if (!recorded) {
                        m_Recorder.EndRendering();
                        return RenderPassResult::Failed("VisBufferRaster: RecordWPOMeshShaderIndirect (Phase 1) failed");
                    }
                } else {
                    const bool recorded = m_Owner->m_Pass.RecordWPOIndirectRaster(
                        slot.LayoutHash32, slot.WPOVS, cmd, b.DepthFormat, m_Owner->m_WPOCullers[w].GetPhase1Batch(),
                        m_Owner->m_WPOCullers[w].GetActiveSlot(), b.Width, b.Height, RHIBindlessRegistry::Get(), slot.Cull, fs.ReverseWinding);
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
                for (uint32_t d = 0u; d < 3u; ++d) {
                    if ((m_Owner->m_ActiveDeformedCullMask & (1u << d)) == 0u || !m_Owner->m_DeformedCullers[d].IsPrepared()) continue;
                    const CullMode cullMode = CullModeForBucketIndex(d);
                    if (m_Owner->m_UseMeshShaderForFrame) {
                        const auto* argBuf = m_Owner->m_DeformedCullers[d].GetActivePhase1MeshTaskArgBuffer();
                        const bool recorded = argBuf && m_Owner->m_Pass.RecordMeshShaderIndirect(
                            cmd, b.DepthFormat, *argBuf, 0ull, b.Width, b.Height, cullMode, fs.ReverseWinding, true, 6u + d);
                        if (!recorded) {
                            m_Recorder.EndRendering();
                            return RenderPassResult::Failed("VisBufferRaster: RecordMeshShaderIndirect (Phase 1 Deformed) failed");
                        }
                    } else {
                        const bool recorded = m_Owner->m_Pass.RecordIndirectRaster(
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
            return RenderPassResult::Failed("VisBufferHiZMax: RecordCurrentMaxHiZ failed");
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
        for (uint32_t d = 0u; d < 3u; ++d) {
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
        for (uint32_t d = 0u; d < 3u; ++d) {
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
        for (uint32_t d = 0u; d < 3u; ++d) {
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
        const auto& fs = *m_Owner->m_Binding->FrameState;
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
                        m_Owner->m_Cullers[c].GetActivePhase2LookupBuffer())) {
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
                        m_Owner->m_WPOCullers[w].GetActivePhase2LookupBuffer())) {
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
        for (uint32_t d = 0u; d < 3u; ++d) {
            if ((m_Owner->m_ActiveDeformedCullMask & (1u << d)) == 0u || !m_Owner->m_DeformedCullers[d].IsPrepared()) continue;
            if (m_Owner->m_UseMeshShaderForFrame) {
                if (!m_Owner->m_Pass.DeclareMeshRasterReads(
                        *context.Graph, GetName(), *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer,
                        m_Owner->m_DAGSelector.GetSelectedClustersBuffer(),
                        m_Owner->m_DeformedCullers[d].GetActivePhase2MeshTaskArgBuffer(),
                        m_Owner->m_DeformedCullers[d].GetActivePhase2LookupBuffer(),
                        fs.DeformedSkinSlice.DeformedArenaBuffer)) {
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
        if (((m_Owner->m_ActiveCullMask & 0x38u) != 0u || m_Owner->m_ActiveWPOMask != 0u) &&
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
                        b.Width, b.Height, RHIBindlessRegistry::Get(), slot.Cull, fs.ReverseWinding, kMaxActiveWPOPassSlots + w);
                    if (!recorded) {
                        m_Recorder.EndRendering();
                        return RenderPassResult::Failed("VisBufferPhase2Raster: RecordWPOMeshShaderIndirect (Phase 2) failed");
                    }
                } else {
                    const bool recorded = m_Owner->m_Pass.RecordWPOIndirectRaster(
                        slot.LayoutHash32, slot.WPOVS, cmd, b.DepthFormat, m_Owner->m_WPOCullers[w].GetPhase2Batch(),
                        m_Owner->m_WPOCullers[w].GetActiveSlot(), b.Width, b.Height, RHIBindlessRegistry::Get(), slot.Cull, fs.ReverseWinding);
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
                for (uint32_t d = 0u; d < 3u; ++d) {
                    if ((m_Owner->m_ActiveDeformedCullMask & (1u << d)) == 0u || !m_Owner->m_DeformedCullers[d].IsPrepared()) continue;
                    const CullMode cullMode = CullModeForBucketIndex(d);
                    if (m_Owner->m_UseMeshShaderForFrame) {
                        const auto* argBuf = m_Owner->m_DeformedCullers[d].GetActivePhase2MeshTaskArgBuffer();
                        const bool recorded = argBuf && m_Owner->m_Pass.RecordMeshShaderIndirect(
                            cmd, b.DepthFormat, *argBuf, 0ull, b.Width, b.Height, cullMode, fs.ReverseWinding, true, 9u + d);
                        if (!recorded) {
                            m_Recorder.EndRendering();
                            return RenderPassResult::Failed("VisBufferPhase2Raster: RecordMeshShaderIndirect (Phase 2 Deformed) failed");
                        }
                    } else {
                        const bool recorded = m_Owner->m_Pass.RecordIndirectRaster(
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

    // -------------------------------------------------------------------------
    // SWRasterStagePass ("VisBufferSWRaster" - M26-D1.1/D1.2)
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::SWRasterStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            !m_Owner->m_Binding->EnableSWRasterAndDepthExport) {
            return { RenderPassStatus::Disabled, "VisBufferSWRaster: disabled" };
        }
        if (!m_Owner->IsSWRasterAvailable() || !m_Owner->m_ActiveViewRes || !m_Owner->m_Binding->FrameState) {
            return { RenderPassStatus::Disabled, "VisBufferSWRaster: unavailable or missing binding" };
        }
        return {};
    }

    void VisibilityBufferScenePass::SWRasterStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            !m_Owner->m_Binding->EnableSWRasterAndDepthExport || !m_Owner->IsSWRasterAvailable()) {
            return;
        }
        const auto& b = *m_Owner->m_Binding;
        if (!b.VisBuffer64UsesBufferFallback && b.VisBuffer64ImageRes != UINT32_MAX) {
            graph.AddPass(GetName(), {
                { b.VisBuffer64ImageRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None }
            });
        } else {
            graph.AddPass(GetName(), {});
        }
    }

    RenderPassResult VisibilityBufferScenePass::SWRasterStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("VisBufferSWRaster: frame not prepared");
        }
        m_Recorder.Reset(&context);
        const auto& b = *m_Owner->m_Binding;
        const auto& fs = *b.FrameState;
        const bool runIndirect = m_Owner->m_HasEligibleDraws && m_Owner->m_SWRasterActiveForFrame &&
                                 fs.GeometryArena && fs.GeometryArena->GetBuffer() && fs.InstanceSlice.Buffer;

        VisBufferSWDispatchInputs swIn{};
        swIn.Target.Width = b.Width;
        swIn.Target.Height = b.Height;
        swIn.Target.UseBufferFallback = b.VisBuffer64UsesBufferFallback;
        swIn.Target.ImageTarget = b.VisBuffer64UsesBufferFallback ? nullptr : b.VisBuffer64ImageTex;
        swIn.Target.BufferTarget = b.VisBuffer64UsesBufferFallback ? b.VisBuffer64Buffer : nullptr;
        swIn.ViewProjection = b.ViewProjectionZO;
        swIn.CameraPosition = context.Camera->GetPosition();
        swIn.NearClip = std::max(0.001f, context.Camera->GetNearClip());
        swIn.Instances = (fs.InstanceSlice.Buffer && fs.InstanceSlice.Buffer->IsValid())
            ? fs.InstanceSlice.Buffer : &m_Owner->m_SWRasterDummyBuffer;
        swIn.SelectedClusters = m_Owner->m_DAGSelector.GetSelectedClustersBuffer();
        swIn.GeometryArena = (fs.GeometryArena && fs.GeometryArena->GetBuffer() && fs.GeometryArena->GetBuffer()->IsValid())
            ? fs.GeometryArena->GetBuffer() : &m_Owner->m_SWRasterDummyBuffer;
        swIn.DeformedArena = fs.DeformedSkinSlice.DeformedArenaBuffer;
        if (runIndirect) {
            swIn.SWClusterQueue = m_Owner->m_DAGSelector.GetSWClusterQueueBuffer();
            swIn.QueueDispatchArgs = m_Owner->m_DAGSelector.GetQueueDispatchArgsBuffer();
            swIn.QueueDispatchArgsOffsetBytes = 3ull * sizeof(GPUBVHDispatchArg);
            swIn.UseIndirectQueue = true;
            swIn.ClusterCount = m_Owner->m_DAGSelector.GetMaxOutputClusters();
        } else {
            swIn.UseIndirectQueue = false;
            swIn.ClusterCount = 0u;
        }
        if (!m_Owner->m_SWRasterizer.Prepare(swIn) ||
            !m_Owner->m_SWRasterizer.DeclareClearAndRasterReads(*context.Graph, GetName(), swIn)) {
            return RenderPassResult::Failed("VisBufferSWRaster: Prepare failed: " + m_Owner->m_SWRasterizer.GetDiagnostic());
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::SWRasterStagePass::Record(const RenderPassContext& context) {
        KITE_PROFILE_SCOPE("VisBufferSWRaster::Record");
        if (!m_Owner->m_Binding.has_value() || !context.Commands) {
            return RenderPassResult::Failed("VisBufferSWRaster: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisBufferSWRaster: BeginPass failed: " + context.Graph->GetError());
        }
        if (!m_Owner->m_SWRasterizer.RecordClearAndRaster(*context.Commands)) {
            return RenderPassResult::Failed("VisBufferSWRaster: RecordClearAndRaster failed");
        }
        if (m_Owner->m_Binding->FrameState && m_Owner->m_Binding->FrameState->DispatchCount) {
            m_Owner->m_Binding->FrameState->DispatchCount += 2u;
        }
        return {};
    }

    void VisibilityBufferScenePass::SWRasterStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // DepthExportStagePass ("VisBufferDepthExport" - M26-D1.2, strict pre-M28 ordering)
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::DepthExportStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            !m_Owner->m_Binding->EnableSWRasterAndDepthExport) {
            return { RenderPassStatus::Disabled, "VisBufferDepthExport: disabled" };
        }
        if (!m_Owner->IsSWRasterAvailable() || !m_Owner->m_ActiveViewRes ||
            !m_Owner->m_Binding->SceneDepthDSV) {
            return { RenderPassStatus::Disabled, "VisBufferDepthExport: unavailable or missing targets" };
        }
        return {};
    }

    void VisibilityBufferScenePass::DepthExportStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            !m_Owner->m_Binding->EnableSWRasterAndDepthExport || !m_Owner->IsSWRasterAvailable()) {
            return;
        }
        const auto& b = *m_Owner->m_Binding;
        std::vector<RenderGraph::Use> uses = {
            { b.VisBufferTarget, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Load },
            { b.SceneDepth, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Load }
        };
        if (!b.VisBuffer64UsesBufferFallback && b.VisBuffer64ImageRes != UINT32_MAX) {
            uses.push_back({ b.VisBuffer64ImageRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None });
        }
        graph.AddPass(GetName(), std::move(uses));
    }

    RenderPassResult VisibilityBufferScenePass::DepthExportStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            !m_Owner->m_ActiveViewRes || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("VisBufferDepthExport: frame not prepared");
        }
        m_Recorder.Reset(&context);
        const auto& b = *m_Owner->m_Binding;
        const auto& viewRes = *m_Owner->m_ActiveViewRes;

        VisBufferDepthExportInputs expIn{};
        expIn.Source64.Width = b.Width;
        expIn.Source64.Height = b.Height;
        expIn.Source64.UseBufferFallback = b.VisBuffer64UsesBufferFallback;
        expIn.Source64.ImageTarget = b.VisBuffer64UsesBufferFallback ? nullptr : b.VisBuffer64ImageTex;
        expIn.Source64.BufferTarget = b.VisBuffer64UsesBufferFallback ? b.VisBuffer64Buffer : nullptr;
        expIn.VisBuffer = &viewRes.VisBuffer;
        expIn.SceneDepth = b.DepthTextureWrapper;
        expIn.SceneDepthDSVOverride = b.SceneDepthDSV;
        expIn.DepthFormat = b.DepthFormat;

        if (!m_Owner->m_SWRasterizer.PrepareDepthExport(expIn, false) ||
            !m_Owner->m_SWRasterizer.DeclareDepthExportReads(*context.Graph, GetName(), expIn)) {
            return RenderPassResult::Failed("VisBufferDepthExport: PrepareDepthExport failed: " + m_Owner->m_SWRasterizer.GetDiagnostic());
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::DepthExportStagePass::Record(const RenderPassContext& context) {
        KITE_PROFILE_SCOPE("VisBufferDepthExport::Record");
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_ActiveViewRes || !context.Commands) {
            return RenderPassResult::Failed("VisBufferDepthExport: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisBufferDepthExport: BeginPass failed: " + context.Graph->GetError());
        }
        const auto& b = *m_Owner->m_Binding;
        const auto& viewRes = *m_Owner->m_ActiveViewRes;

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

        VisBufferDepthExportInputs expIn{};
        expIn.Source64.Width = b.Width;
        expIn.Source64.Height = b.Height;
        expIn.Source64.UseBufferFallback = b.VisBuffer64UsesBufferFallback;
        expIn.Source64.ImageTarget = b.VisBuffer64UsesBufferFallback ? nullptr : b.VisBuffer64ImageTex;
        expIn.Source64.BufferTarget = b.VisBuffer64UsesBufferFallback ? b.VisBuffer64Buffer : nullptr;
        expIn.VisBuffer = &viewRes.VisBuffer;
        expIn.SceneDepth = b.DepthTextureWrapper;
        expIn.SceneDepthDSVOverride = b.SceneDepthDSV;
        expIn.DepthFormat = b.DepthFormat;

        if (!m_Owner->m_SWRasterizer.RecordDepthExport(*context.Commands, expIn, false)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("VisBufferDepthExport: RecordDepthExport failed");
        }
        m_Recorder.EndRendering();
        if (b.FrameState && b.FrameState->DrawCallCount) {
            *b.FrameState->DrawCallCount += 1u;
        }
        return {};
    }

    void VisibilityBufferScenePass::DepthExportStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // Stage1ExtractStagePass ("VisBufferStage1Extract")
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::Stage1ExtractStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_Binding->RunStage1Extract) {
            return { RenderPassStatus::Disabled, "VisBufferStage1Extract: disabled" };
        }
        if (!m_Owner->IsValid() || !m_Owner->m_Pass.IsStage1ExtractAvailable() ||
            !m_Owner->m_ActiveViewRes || !m_Owner->m_Binding->FrameState ||
            !m_Owner->m_Binding->Stage1GeomNormalTex || !m_Owner->m_Binding->Stage1GeomNormalTex->IsValid() ||
            !m_Owner->m_Binding->Stage1LayerMaskTex || !m_Owner->m_Binding->Stage1LayerMaskTex->IsValid()) {
            return RenderPassResult::Failed("VisBufferStage1Extract: missing Stage 1 targets or extract pipeline");
        }
        return {};
    }

    void VisibilityBufferScenePass::Stage1ExtractStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_Binding->RunStage1Extract ||
            !m_Owner->m_ActiveViewRes) {
            return;
        }
        const auto& b = *m_Owner->m_Binding;
        graph.AddPass(GetName(), {
            { b.VisBufferTarget, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.Stage1GeomNormalRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
            { b.Stage1LayerMaskRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None }
        });
    }

    RenderPassResult VisibilityBufferScenePass::Stage1ExtractStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_Binding->RunStage1Extract ||
            !m_Owner->m_ActiveViewRes || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("VisBufferStage1Extract: frame not prepared");
        }
        m_Recorder.Reset(&context);
        const auto& b = *m_Owner->m_Binding;
        const auto& fs = *b.FrameState;
        const auto& viewRes = *m_Owner->m_ActiveViewRes;
        VisStage1ExtractDispatchInputs in{};
        in.ViewProjection = b.ViewProjectionZO;
        in.Width = b.Width;
        in.Height = b.Height;
        in.DrawRecordCount = m_Owner->m_HasEligibleDraws ? m_Owner->m_DAGSelector.GetMaxOutputClusters() : 0u;
        in.TimeSeconds = b.TimeParams.x;
        in.VisBuffer = &viewRes.VisBuffer;
        in.GeometryArena = fs.GeometryArena ? fs.GeometryArena->GetBuffer() : nullptr;
        in.DeformedArena = fs.DeformedSkinSlice.DeformedArenaBuffer;
        in.Instances = fs.InstanceSlice.Buffer;
        in.DrawRecords = m_Owner->m_HasEligibleDraws ? m_Owner->m_DAGSelector.GetVisDrawRecordsBuffer() : nullptr;
        in.WindCBV = fs.ForwardPass ? fs.ForwardPass->GetWindConstantBuffer().GetCBV() : nullptr;
        in.Bindless = &RHIBindlessRegistry::Get();
        in.OutReceiverGeometricNormal = b.Stage1GeomNormalTex;
        in.OutReceiverLayerMask = b.Stage1LayerMaskTex;
        if (!m_Owner->m_ActiveGraphEvaluators.empty() && m_Owner->m_Pass.IsStage1ExtractWPOAvailable()) {
            auto& resources = RHIDevice::Get().GetResources();
            for (const auto& ev : m_Owner->m_ActiveGraphEvaluators) {
                if (!ev.Stage1ExtractWPOBytecode.IsValid()) continue;
                nri::Pipeline* pso = m_Owner->m_Pass.GetOrCreateStage1ExtractWPOPipeline(
                    ev.LayoutHash, ev.Stage1ExtractWPOBytecode);
                if (!pso) continue;
                RHIResourceLease lease = resources.AcquireNative(pso);
                if (!lease.IsLive()) continue;
                in.WPOExtractDispatches.push_back({ ev.LayoutHash32, pso, std::move(lease) });
            }
        }
        if (!m_Owner->m_Pass.DeclareStage1ExtractReads(*context.Graph, GetName(), in)) {
            return RenderPassResult::Failed("VisBufferStage1Extract: DeclareStage1ExtractReads failed");
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::Stage1ExtractStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_Binding->RunStage1Extract ||
            !m_Owner->m_ActiveViewRes || !context.Commands) {
            return RenderPassResult::Failed("VisBufferStage1Extract: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisBufferStage1Extract: BeginPass failed");
        }
        const auto& b = *m_Owner->m_Binding;
        const auto& fs = *b.FrameState;
        const auto& viewRes = *m_Owner->m_ActiveViewRes;
        VisStage1ExtractDispatchInputs in{};
        in.ViewProjection = b.ViewProjectionZO;
        in.Width = b.Width;
        in.Height = b.Height;
        in.DrawRecordCount = m_Owner->m_HasEligibleDraws ? m_Owner->m_DAGSelector.GetMaxOutputClusters() : 0u;
        in.TimeSeconds = b.TimeParams.x;
        in.VisBuffer = &viewRes.VisBuffer;
        in.GeometryArena = fs.GeometryArena ? fs.GeometryArena->GetBuffer() : nullptr;
        in.DeformedArena = fs.DeformedSkinSlice.DeformedArenaBuffer;
        in.Instances = fs.InstanceSlice.Buffer;
        in.DrawRecords = m_Owner->m_HasEligibleDraws ? m_Owner->m_DAGSelector.GetVisDrawRecordsBuffer() : nullptr;
        in.WindCBV = fs.ForwardPass ? fs.ForwardPass->GetWindConstantBuffer().GetCBV() : nullptr;
        in.Bindless = &RHIBindlessRegistry::Get();
        in.OutReceiverGeometricNormal = b.Stage1GeomNormalTex;
        in.OutReceiverLayerMask = b.Stage1LayerMaskTex;
        if (!m_Owner->m_ActiveGraphEvaluators.empty() && m_Owner->m_Pass.IsStage1ExtractWPOAvailable()) {
            auto& resources = RHIDevice::Get().GetResources();
            for (const auto& ev : m_Owner->m_ActiveGraphEvaluators) {
                if (!ev.Stage1ExtractWPOBytecode.IsValid()) continue;
                nri::Pipeline* pso = m_Owner->m_Pass.GetOrCreateStage1ExtractWPOPipeline(
                    ev.LayoutHash, ev.Stage1ExtractWPOBytecode);
                if (!pso) continue;
                RHIResourceLease lease = resources.AcquireNative(pso);
                if (!lease.IsLive()) continue;
                in.WPOExtractDispatches.push_back({ ev.LayoutHash32, pso, std::move(lease) });
            }
        }
        if (!m_Owner->m_Pass.RecordStage1Extract(*context.Commands, in)) {
            return RenderPassResult::Failed("VisBufferStage1Extract: RecordStage1Extract failed");
        }
        if (m_Owner->m_Binding->FrameState) {
            m_Owner->m_Binding->FrameState->DispatchCount += 1u + static_cast<uint32_t>(in.WPOExtractDispatches.size());
        }
        return {};
    }

    void VisibilityBufferScenePass::Stage1ExtractStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // BinClassifyStagePass ("VisBinClassify")
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::BinClassifyStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled) {
            return { RenderPassStatus::Disabled, "VisBinClassify: disabled" };
        }
        if (!m_Owner->m_Pass.EnsureBinnedResolveReady()) {
            return { RenderPassStatus::Disabled, "VisBinClassify: binned resolve unavailable" };
        }
        if (!m_Owner->IsValid() || !m_Owner->m_ActiveViewRes || !m_Owner->m_Binding->FrameState ||
            !m_Owner->m_Binding->DepthTextureWrapper) {
            return RenderPassResult::Failed("VisBinClassify: missing view resources or depth SRV wrapper");
        }
        return {};
    }

    void VisibilityBufferScenePass::BinClassifyStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes ||
            !m_Owner->m_Pass.HasBinnedResolvePipelines()) {
            return;
        }
        const auto& b = *m_Owner->m_Binding;
        const auto hdrRes = b.ResolveInPlace ? b.ForwardOutColor : b.ScratchResolveColor;
        const auto hdrAccess = b.ResolveInPlace ? RenderGraph::Access::ReadWrite : RenderGraph::Access::Write;
        std::vector<RenderGraph::Use> uses = {
            { b.VisBufferTarget, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { hdrRes, RHIResourceLayout::ShaderResourceStorage, hdrAccess, RenderGraph::Load::None },
            { b.ReceiverNormal, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
            { b.ReceiverMaterial, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
            { b.ReceiverMotionValidity, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
            { b.CurrCorrespondence, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None }
        };
        bool addedFallbackFloat = false;
        if (b.FrameState && (b.FrameState->UseSSR || b.FrameState->UsePlanarResolve) &&
            b.ReflectionEnvironmentTex && b.ReflectionEnvironmentTex->IsValid() && b.ReflectionEnvironmentTex->GetUAV() != nullptr &&
            b.ReflectionResponseTex && b.ReflectionResponseTex->IsValid() && b.ReflectionResponseTex->GetUAV() != nullptr) {
            uses.push_back({ b.ReflectionEnvironment, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None });
            uses.push_back({ b.ReflectionResponse, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None });
        } else if (m_Owner->m_Pass.GetFallbackFloatUAVTexture().IsValid()) {
            const auto fbRes = graph.Import("VisFallbackReflUAV", m_Owner->m_Pass.GetFallbackFloatUAVTexture().GetNative(), false);
            uses.push_back({ fbRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None });
            addedFallbackFloat = true;
        }
        if (b.GBufferRes[2] != UINT32_MAX) {
            uses.push_back({ b.GBufferRes[2], RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None });
        } else if (!addedFallbackFloat && m_Owner->m_Pass.GetFallbackFloatUAVTexture().IsValid()) {
            const auto fbRes = graph.Import("VisFallbackGBuf2UAV", m_Owner->m_Pass.GetFallbackFloatUAVTexture().GetNative(), false);
            uses.push_back({ fbRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None });
        }
        graph.AddPass(GetName(), std::move(uses));
    }

    RenderPassResult VisibilityBufferScenePass::BinClassifyStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("VisBinClassify: frame not prepared");
        }
        m_Recorder.Reset(&context);
        if (!m_Owner->m_Pass.HasBinnedResolvePipelines()) {
            m_Owner->m_BinnedResolveActive = false;
            return {};
        }
        auto& b = *m_Owner->m_Binding;
        auto& fs = *b.FrameState;
        m_Owner->m_PreparedResolveInputs = m_Owner->BuildResolveInputs(*context.Camera);

        constexpr uint32_t kDefaultBinModeFlags =
            kVisResolveBinFlagEnableWave |
            kVisResolveBinFlagBinnedDispatch |
            kVisResolveBinFlagRecordWaveStats;
        if (!m_Owner->m_Pass.PrepareBinnedResolve(m_Owner->m_PreparedResolveInputs, 0u, 0u, kDefaultBinModeFlags)) {
            return RenderPassResult::Failed("VisBinClassify: PrepareBinnedResolve failed: " + m_Owner->m_Pass.GetBinnedDiagnostic());
        }
        if (m_Owner->m_Pass.IsTwoStageResolveAvailable()) {
            if (!m_Owner->m_Pass.DeclareBinClassifyReads(*context.Graph, GetName(), m_Owner->m_PreparedResolveInputs)) {
                return RenderPassResult::Failed("VisBinClassify: DeclareBinClassifyReads failed");
            }
        } else {
            if (!m_Owner->m_Pass.DeclareBinnedResolveReads(*context.Graph, GetName(), "VisBufferResolve", m_Owner->m_PreparedResolveInputs)) {
                return RenderPassResult::Failed("VisBinClassify: DeclareBinnedResolveReads failed");
            }
            if (fs.ClusterCuller && !fs.ClusterCuller->DeclareConsumerReads(*context.Graph, "VisBufferResolve", fs.UseClusteredLighting)) {
                return RenderPassResult::Failed("VisBinClassify: DeclareConsumerReads on ClusterLightCuller failed");
            }
        }
        m_Owner->m_BinnedResolveActive = true;
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::BinClassifyStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_ActiveViewRes || !context.Commands) {
            return RenderPassResult::Failed("VisBinClassify: missing record inputs");
        }
        if (!m_Owner->m_BinnedResolveActive) {
            return {};
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisBinClassify: BeginPass failed");
        }
        if (!m_Owner->m_Pass.RecordBinClassify(*context.Commands, m_Owner->m_PreparedResolveInputs, RHIBindlessRegistry::Get())) {
            return RenderPassResult::Failed("VisBinClassify: RecordBinClassify failed: " + m_Owner->m_Pass.GetBinnedDiagnostic());
        }
        if (m_Owner->m_Binding->FrameState) {
            m_Owner->m_Binding->FrameState->DispatchCount += 4u;
        }
        return {};
    }

    void VisibilityBufferScenePass::BinClassifyStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // ResolveStagePass ("VisBufferResolve")
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::ResolveStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled) {
            return { RenderPassStatus::Disabled, "VisBufferResolve: disabled" };
        }
        if (!m_Owner->IsValid() || !m_Owner->m_ActiveViewRes || !m_Owner->m_Binding->FrameState ||
            !m_Owner->m_Binding->DepthTextureWrapper) {
            return RenderPassResult::Failed("VisBufferResolve: missing view resources or depth SRV wrapper");
        }
        return {};
    }

    void VisibilityBufferScenePass::ResolveStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes) return;
        const auto& b = *m_Owner->m_Binding;
        const auto& viewRes = *m_Owner->m_ActiveViewRes;
        const bool preserveBin = m_Owner->m_Pass.HasBinnedResolvePipelines();
        const auto hdrAccess = (b.ResolveInPlace || preserveBin) ? RenderGraph::Access::ReadWrite : RenderGraph::Access::Write;
        const auto recAccess = preserveBin ? RenderGraph::Access::ReadWrite : RenderGraph::Access::Write;
        const auto hdrRes = b.ResolveInPlace ? b.ForwardOutColor : b.ScratchResolveColor;
        std::vector<RenderGraph::Use> uses = {
            { b.VisBufferTarget, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.SceneDepth, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { hdrRes, RHIResourceLayout::ShaderResourceStorage, hdrAccess, RenderGraph::Load::None },
            { b.ReceiverNormal, RHIResourceLayout::ShaderResourceStorage, recAccess, RenderGraph::Load::None },
            { b.ReceiverMaterial, RHIResourceLayout::ShaderResourceStorage, recAccess, RenderGraph::Load::None },
            { b.ReceiverMotionValidity, RHIResourceLayout::ShaderResourceStorage, recAccess, RenderGraph::Load::None },
            { b.CurrCorrespondence, RHIResourceLayout::ShaderResourceStorage, recAccess, RenderGraph::Load::None }
        };
        if (viewRes.HasPrevCorrespondence) {
            uses.push_back({ b.PrevCorrespondence, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
        }
        if (b.FrameState && b.FrameState->UseDecals &&
            b.DecalDBufferBaseColorRes != UINT32_MAX &&
            b.DecalDBufferNormalRes != UINT32_MAX &&
            b.DecalDBufferRoughMetalRes != UINT32_MAX) {
            uses.push_back({ b.DecalDBufferBaseColorRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
            uses.push_back({ b.DecalDBufferNormalRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
            uses.push_back({ b.DecalDBufferRoughMetalRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
        }
        if (b.DecalCorrespondenceHashRes != UINT32_MAX) {
            uses.push_back({ b.DecalCorrespondenceHashRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
        }
        bool addedFallbackFloat = false;
        if (b.FrameState && (b.FrameState->UseSSR || b.FrameState->UsePlanarResolve) &&
            b.ReflectionEnvironmentTex && b.ReflectionEnvironmentTex->IsValid() && b.ReflectionEnvironmentTex->GetUAV() != nullptr &&
            b.ReflectionResponseTex && b.ReflectionResponseTex->IsValid() && b.ReflectionResponseTex->GetUAV() != nullptr) {
            uses.push_back({ b.ReflectionEnvironment, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None });
            uses.push_back({ b.ReflectionResponse, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None });
        } else if (m_Owner->m_Pass.GetFallbackFloatUAVTexture().IsValid()) {
            const auto fbRes = graph.Import("VisFallbackReflUAV", m_Owner->m_Pass.GetFallbackFloatUAVTexture().GetNative(), false);
            uses.push_back({ fbRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None });
            addedFallbackFloat = true;
        }
        if (b.GBufferRes[2] != UINT32_MAX) {
            uses.push_back({ b.GBufferRes[2], RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None });
        } else if (!addedFallbackFloat && m_Owner->m_Pass.GetFallbackFloatUAVTexture().IsValid()) {
            const auto fbRes = graph.Import("VisFallbackGBuf2UAV", m_Owner->m_Pass.GetFallbackFloatUAVTexture().GetNative(), false);
            uses.push_back({ fbRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None });
        }
        if (b.FrameState && b.FrameState->UseVSM && b.FrameState->ActiveVSMManager && b.FrameState->ActiveVSMManager->IsInitialized()) {
            const auto& vsmTex = b.FrameState->ActiveVSMManager->GetPhysicalPagePoolTexture();
            if (vsmTex.IsValid()) {
                const auto vsmRes = graph.Import("VSMPhysicalPagePool", vsmTex.GetNative(), true);
                uses.push_back({ vsmRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
            }
        }
        graph.AddPass(GetName(), std::move(uses));
    }

    RenderPassResult VisibilityBufferScenePass::ResolveStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("VisBufferResolve: frame not prepared");
        }
        m_Recorder.Reset(&context);
        if (m_Owner->m_BinnedResolveActive) {
            // DeclareBinnedResolveReads & ClusterLightCuller reads already registered by BinClassifyStagePass.
            return {};
        }

        auto& fs = *m_Owner->m_Binding->FrameState;
        m_Owner->m_PreparedResolveInputs = m_Owner->BuildResolveInputs(*context.Camera);
        if (!m_Owner->m_Pass.DeclareResolveReads(*context.Graph, GetName(), m_Owner->m_PreparedResolveInputs)) {
            return RenderPassResult::Failed("VisBufferResolve: DeclareResolveReads failed");
        }
        if (fs.ClusterCuller && !fs.ClusterCuller->DeclareConsumerReads(*context.Graph, GetName(), fs.UseClusteredLighting)) {
            return RenderPassResult::Failed("VisBufferResolve: DeclareConsumerReads on ClusterLightCuller failed");
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::ResolveStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_ActiveViewRes || !context.Commands) {
            return RenderPassResult::Failed("VisBufferResolve: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisBufferResolve: BeginPass failed");
        }
        auto& b = *m_Owner->m_Binding;
        auto& viewRes = *m_Owner->m_ActiveViewRes;

        if (m_Owner->m_BinnedResolveActive) {
            if (!m_Owner->m_Pass.RecordBinnedResolveDispatch(*context.Commands, m_Owner->m_PreparedResolveInputs, RHIBindlessRegistry::Get())) {
                return RenderPassResult::Failed("VisBufferResolve: RecordBinnedResolveDispatch failed: " + m_Owner->m_Pass.GetBinnedDiagnostic());
            }
            if (b.FrameState) {
                b.FrameState->DispatchCount += kVisBinTotalDispatchSlots;
            }
            m_Owner->m_LastUsedBinnedResolve = true;
        } else {
            if (!m_Owner->m_Pass.RecordResolve(*context.Commands, m_Owner->m_PreparedResolveInputs, RHIBindlessRegistry::Get())) {
                return RenderPassResult::Failed("VisBufferResolve: RecordResolve failed: " + m_Owner->m_Pass.GetDiagnostic());
            }
            if (b.FrameState) {
                b.FrameState->DispatchCount += 1u;
            }
            m_Owner->m_LastUsedBinnedResolve = false;
        }

        const uint32_t currSlot = viewRes.CorrespondenceSlot & 1u;
        m_Owner->m_LastVisBufferTex = &viewRes.VisBuffer;
        m_Owner->m_LastRecNormalTex = &viewRes.ReceiverNormal;
        m_Owner->m_LastRecMatTex = &viewRes.ReceiverMaterial;
        m_Owner->m_LastRecMotionTex = &viewRes.ReceiverMotionValidity;
        m_Owner->m_LastCorrTex = &viewRes.Correspondence[currSlot];

        viewRes.PrevViewProj = b.ViewProjectionZO;
        viewRes.HasPrevViewProj = true;
        viewRes.PrevUnjitteredViewProj = b.UnjitteredViewProjectionZO;
        viewRes.HasPrevUnjitteredViewProj = true;
        viewRes.HasPrevCorrespondence = true;
        viewRes.CorrespondenceSlot = currSlot ^ 1u;
        viewRes.ActiveRouteEpoch += 1u;
        if ((m_Owner->m_DeclaredCullMask != 0u || m_Owner->m_DeclaredWPOMask != 0u || m_Owner->m_DeclaredDeformedCullMask != 0u) &&
            m_Owner->m_HasEligibleDraws) {
            viewRes.OcclusionHiZ.PromoteCurrentToHistory(b.ViewProjectionZO, b.ViewKey, viewRes.HiZTargetGeneration);
        }
        return {};
    }

    void VisibilityBufferScenePass::ResolveStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // MaterialEvaluateStagePass ("VisMaterialEvaluate")
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::MaterialEvaluateStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled) {
            return { RenderPassStatus::Disabled, "VisMaterialEvaluate: disabled" };
        }
        if (!m_Owner->IsValid() || !m_Owner->m_Pass.IsTwoStageMaterialEvalAvailable() ||
            !m_Owner->m_ActiveViewRes || !m_Owner->m_Binding->FrameState ||
            !m_Owner->m_Binding->DepthTextureWrapper || !m_Owner->m_Binding->GBuffer[0]) {
            return RenderPassResult::Failed("VisMaterialEvaluate: missing view resources, depth, or GBuffer targets");
        }
        return {};
    }

    void VisibilityBufferScenePass::MaterialEvaluateStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes) return;
        const auto& b = *m_Owner->m_Binding;
        const auto& viewRes = *m_Owner->m_ActiveViewRes;
        const bool preserveBin = m_Owner->m_Pass.HasBinnedResolvePipelines();
        const auto recAccess = preserveBin ? RenderGraph::Access::ReadWrite : RenderGraph::Access::Write;

        std::vector<RenderGraph::Use> uses = {
            { b.VisBufferTarget, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.SceneDepth, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.GBufferRes[0], RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
            { b.GBufferRes[1], RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
            { b.GBufferRes[2], RHIResourceLayout::ShaderResourceStorage, recAccess, RenderGraph::Load::None },
            { b.GBufferRes[3], RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
            { b.ReceiverNormal, RHIResourceLayout::ShaderResourceStorage, recAccess, RenderGraph::Load::None },
            { b.ReceiverMaterial, RHIResourceLayout::ShaderResourceStorage, recAccess, RenderGraph::Load::None },
            { b.ReceiverMotionValidity, RHIResourceLayout::ShaderResourceStorage, recAccess, RenderGraph::Load::None },
            { b.CurrCorrespondence, RHIResourceLayout::ShaderResourceStorage, recAccess, RenderGraph::Load::None }
        };
        if (viewRes.HasPrevCorrespondence) {
            uses.push_back({ b.PrevCorrespondence, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
        }
        if (b.FrameState && b.FrameState->UseDecals &&
            b.DecalDBufferBaseColorRes != UINT32_MAX &&
            b.DecalDBufferNormalRes != UINT32_MAX &&
            b.DecalDBufferRoughMetalRes != UINT32_MAX) {
            uses.push_back({ b.DecalDBufferBaseColorRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
            uses.push_back({ b.DecalDBufferNormalRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
            uses.push_back({ b.DecalDBufferRoughMetalRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
        }
        if (b.DecalCorrespondenceHashRes != UINT32_MAX) {
            uses.push_back({ b.DecalCorrespondenceHashRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
        }
        graph.AddPass(GetName(), std::move(uses));
    }

    RenderPassResult VisibilityBufferScenePass::MaterialEvaluateStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("VisMaterialEvaluate: frame not prepared");
        }
        m_Recorder.Reset(&context);
        if (!m_Owner->m_BinnedResolveActive) {
            m_Owner->m_PreparedResolveInputs = m_Owner->BuildResolveInputs(*context.Camera);
        }
        if (!m_Owner->m_Pass.DeclareMaterialEvaluateReads(*context.Graph, GetName(), m_Owner->m_PreparedResolveInputs)) {
            return RenderPassResult::Failed("VisMaterialEvaluate: DeclareMaterialEvaluateReads failed");
        }
        if (m_Owner->m_BinnedResolveActive &&
            !m_Owner->m_Pass.DeclareBinnedIndirectBufferReads(*context.Graph, GetName())) {
            return RenderPassResult::Failed("VisMaterialEvaluate: DeclareBinnedIndirectBufferReads failed");
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::MaterialEvaluateStagePass::Record(const RenderPassContext& context) {
        KITE_PROFILE_SCOPE("VisMaterialEvaluate::Record");
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_ActiveViewRes || !context.Commands) {
            return RenderPassResult::Failed("VisMaterialEvaluate: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisMaterialEvaluate: BeginPass failed");
        }
        auto& b = *m_Owner->m_Binding;
        auto& viewRes = *m_Owner->m_ActiveViewRes;

        if (m_Owner->m_BinnedResolveActive) {
            if (!m_Owner->m_Pass.RecordBinnedMaterialEvaluate(*context.Commands, m_Owner->m_PreparedResolveInputs, RHIBindlessRegistry::Get())) {
                return RenderPassResult::Failed("VisMaterialEvaluate: RecordBinnedMaterialEvaluate failed: " + m_Owner->m_Pass.GetBinnedDiagnostic());
            }
            if (b.FrameState) {
                b.FrameState->DispatchCount += kVisBinTotalDispatchSlots;
            }
            m_Owner->m_LastUsedBinnedResolve = true;
        } else {
            if (!m_Owner->m_Pass.RecordMaterialEvaluate(*context.Commands, m_Owner->m_PreparedResolveInputs, RHIBindlessRegistry::Get())) {
                return RenderPassResult::Failed("VisMaterialEvaluate: RecordMaterialEvaluate failed: " + m_Owner->m_Pass.GetDiagnostic());
            }
            if (b.FrameState) {
                b.FrameState->DispatchCount += 1u;
            }
            m_Owner->m_LastUsedBinnedResolve = false;
        }

        const uint32_t currSlot = viewRes.CorrespondenceSlot & 1u;
        m_Owner->m_LastVisBufferTex = &viewRes.VisBuffer;
        m_Owner->m_LastRecNormalTex = &viewRes.ReceiverNormal;
        m_Owner->m_LastRecMatTex = &viewRes.ReceiverMaterial;
        m_Owner->m_LastRecMotionTex = &viewRes.ReceiverMotionValidity;
        m_Owner->m_LastCorrTex = &viewRes.Correspondence[currSlot];

        viewRes.PrevViewProj = b.ViewProjectionZO;
        viewRes.HasPrevViewProj = true;
        viewRes.PrevUnjitteredViewProj = b.UnjitteredViewProjectionZO;
        viewRes.HasPrevUnjitteredViewProj = true;
        viewRes.HasPrevCorrespondence = true;
        viewRes.CorrespondenceSlot = currSlot ^ 1u;
        viewRes.ActiveRouteEpoch += 1u;
        if ((m_Owner->m_DeclaredCullMask != 0u || m_Owner->m_DeclaredWPOMask != 0u || m_Owner->m_DeclaredDeformedCullMask != 0u) &&
            m_Owner->m_HasEligibleDraws) {
            viewRes.OcclusionHiZ.PromoteCurrentToHistory(b.ViewProjectionZO, b.ViewKey, viewRes.HiZTargetGeneration);
        }
        return {};
    }

    void VisibilityBufferScenePass::MaterialEvaluateStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // DeferredLightingStagePass ("VisDeferredLighting")
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::DeferredLightingStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled) {
            return { RenderPassStatus::Disabled, "VisDeferredLighting: disabled" };
        }
        if (!m_Owner->IsValid() || !m_Owner->m_Pass.IsTwoStageResolveAvailable() ||
            !m_Owner->m_ActiveViewRes || !m_Owner->m_Binding->FrameState ||
            !m_Owner->m_Binding->DepthTextureWrapper || !m_Owner->m_Binding->GBuffer[0]) {
            return RenderPassResult::Failed("VisDeferredLighting: missing view resources, depth, or GBuffer targets");
        }
        return {};
    }

    void VisibilityBufferScenePass::DeferredLightingStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes) return;
        const auto& b = *m_Owner->m_Binding;
        const bool preserveBin = m_Owner->m_Pass.HasBinnedResolvePipelines();
        const auto hdrAccess = (b.ResolveInPlace || preserveBin) ? RenderGraph::Access::ReadWrite : RenderGraph::Access::Write;
        const auto hdrRes = b.ResolveInPlace ? b.ForwardOutColor : b.ScratchResolveColor;
        std::vector<RenderGraph::Use> uses = {
            { b.GBufferRes[0], RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.GBufferRes[1], RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.GBufferRes[2], RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.GBufferRes[3], RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.SceneDepth, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { hdrRes, RHIResourceLayout::ShaderResourceStorage, hdrAccess, RenderGraph::Load::None }
        };
        if (b.FrameState && (b.FrameState->UseSSR || b.FrameState->UsePlanarResolve) &&
            b.ReflectionEnvironmentTex && b.ReflectionEnvironmentTex->IsValid() && b.ReflectionEnvironmentTex->GetUAV() != nullptr &&
            b.ReflectionResponseTex && b.ReflectionResponseTex->IsValid() && b.ReflectionResponseTex->GetUAV() != nullptr) {
            uses.push_back({ b.ReflectionEnvironment, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None });
            uses.push_back({ b.ReflectionResponse, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite, RenderGraph::Load::None });
        } else if (m_Owner->m_Pass.GetFallbackFloatUAVTexture().IsValid()) {
            const auto fbRes = graph.Import("VisFallbackReflUAV", m_Owner->m_Pass.GetFallbackFloatUAVTexture().GetNative(), false);
            uses.push_back({ fbRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None });
        }
        if (b.FrameState && b.FrameState->UseVSM && b.FrameState->ActiveVSMManager && b.FrameState->ActiveVSMManager->IsInitialized()) {
            const auto& vsmTex = b.FrameState->ActiveVSMManager->GetPhysicalPagePoolTexture();
            if (vsmTex.IsValid()) {
                const auto vsmRes = graph.Import("VSMPhysicalPagePool", vsmTex.GetNative(), true);
                uses.push_back({ vsmRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
            }
        }
        graph.AddPass(GetName(), std::move(uses));
    }

    RenderPassResult VisibilityBufferScenePass::DeferredLightingStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("VisDeferredLighting: frame not prepared");
        }
        m_Recorder.Reset(&context);
        auto& fs = *m_Owner->m_Binding->FrameState;
        if (!m_Owner->m_Pass.DeclareDeferredLightingReads(*context.Graph, GetName(), m_Owner->m_PreparedResolveInputs)) {
            return RenderPassResult::Failed("VisDeferredLighting: DeclareDeferredLightingReads failed");
        }
        if (fs.ClusterCuller && !fs.ClusterCuller->DeclareConsumerReads(*context.Graph, GetName(), fs.UseClusteredLighting)) {
            return RenderPassResult::Failed("VisDeferredLighting: DeclareConsumerReads on ClusterLightCuller failed");
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::DeferredLightingStagePass::Record(const RenderPassContext& context) {
        KITE_PROFILE_SCOPE("VisDeferredLighting::Record");
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_ActiveViewRes || !context.Commands) {
            return RenderPassResult::Failed("VisDeferredLighting: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisDeferredLighting: BeginPass failed");
        }
        if (!m_Owner->m_Pass.RecordDeferredLighting(*context.Commands, m_Owner->m_PreparedResolveInputs)) {
            return RenderPassResult::Failed("VisDeferredLighting: RecordDeferredLighting failed: " + m_Owner->m_Pass.GetDiagnostic());
        }
        if (m_Owner->m_Binding->FrameState) {
            m_Owner->m_Binding->FrameState->DispatchCount += 1u;
        }
        return {};
    }

    void VisibilityBufferScenePass::DeferredLightingStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // CompositeStagePass ("VisBufferComposite")
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::CompositeStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || m_Owner->m_Binding->ResolveInPlace) {
            return { RenderPassStatus::Disabled, "VisBufferComposite: not needed" };
        }
        if (!m_Owner->m_CompositeReady || !m_Owner->m_ActiveViewRes || !m_Owner->m_Binding->ForwardOutRTV) {
            return RenderPassResult::Failed("VisBufferComposite: missing composite targets");
        }
        return {};
    }

    void VisibilityBufferScenePass::CompositeStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || m_Owner->m_Binding->ResolveInPlace) return;
        const auto& b = *m_Owner->m_Binding;
        graph.AddPass(GetName(), {
            { b.ScratchResolveColor, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.ForwardOutColor, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Load }
        });
    }

    RenderPassResult VisibilityBufferScenePass::CompositeStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_ActiveViewRes) {
            return RenderPassResult::Failed("VisBufferComposite: missing binding");
        }
        m_Recorder.Reset(&context);
        if (!m_Owner->m_CompositeRing.EnsureIdleSlot(true)) {
            return RenderPassResult::Failed("VisBufferComposite: descriptor ring exhausted");
        }
        m_Owner->m_CompositeSlot = m_Owner->m_CompositeRing.GetActiveSlotIndex();
        auto* pool = m_Owner->m_CompositeRing.GetActivePool();
        auto* set = m_Owner->m_CompositeSets[m_Owner->m_CompositeSlot];
        if (!pool || !set || !pool->UpdateTexture(set, 0u, 0u, m_Owner->m_ActiveViewRes->ResolveColor.GetSRV()) ||
            !context.Graph->DeclareRead(GetName(), set)) {
            return RenderPassResult::Failed("VisBufferComposite: descriptor set update/declare failed");
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::CompositeStagePass::Record(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !context.Commands) {
            return RenderPassResult::Failed("VisBufferComposite: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VisBufferComposite: BeginPass failed");
        }
        const auto& b = *m_Owner->m_Binding;
        nri::Pipeline* pso = m_Owner->GetOrCreateCompositePipeline(b.SceneTargetFormat);
        if (!pso) {
            return RenderPassResult::Failed("VisBufferComposite: PSO creation failed");
        }
        nri::AttachmentDesc col{};
        col.descriptor = b.ForwardOutRTV;
        col.loadOp = nri::LoadOp::LOAD;
        col.storeOp = nri::StoreOp::STORE;
        nri::RenderingDesc rd{};
        rd.colors = &col;
        rd.colorNum = 1u;

        auto& cmd = *context.Commands;
        m_Recorder.BeginRendering(rd);
        cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Owner->m_CompositeLayout);
        cmd.SetPipeline(pso);
        m_Owner->m_CompositeRing.GetActivePool()->Bind(cmd.GetNative());
        m_Recorder.BindDescriptor(0u, m_Owner->m_CompositeSets[m_Owner->m_CompositeSlot], nri::BindPoint::GRAPHICS);
        cmd.SetViewport({ 0.0f, 0.0f, static_cast<float>(b.Width), static_cast<float>(b.Height), 0.0f, 1.0f });
        cmd.SetScissor({ 0, 0, static_cast<nri::Dim_t>(b.Width), static_cast<nri::Dim_t>(b.Height) });
        cmd.Draw(3u, 1u, 0u, 0u);
        m_Recorder.EndRendering();
        return {};
    }

    void VisibilityBufferScenePass::CompositeStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
    }

    // -------------------------------------------------------------------------
    // NaniteVisualizeStagePass ("NaniteVisualize" - M26-F1.1)
    // -------------------------------------------------------------------------
    RenderPassResult VisibilityBufferScenePass::NaniteVisualizeStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            m_Owner->m_Binding->VisualizeMode == NaniteVisualizeMode::None) {
            return { RenderPassStatus::Disabled, "NaniteVisualize: disabled" };
        }
        if (!m_Owner->IsNaniteVisualizeAvailable() || !m_Owner->m_ActiveViewRes ||
            !m_Owner->m_Binding->VisualizeTargetRTV || m_Owner->m_Binding->VisualizeTargetRes == UINT32_MAX) {
            return { RenderPassStatus::Disabled, "NaniteVisualize: unavailable or missing target" };
        }
        return {};
    }

    void VisibilityBufferScenePass::NaniteVisualizeStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            m_Owner->m_Binding->VisualizeMode == NaniteVisualizeMode::None ||
            !m_Owner->IsNaniteVisualizeAvailable() || !m_Owner->m_ActiveViewRes ||
            m_Owner->m_Binding->VisualizeTargetRes == UINT32_MAX) {
            return;
        }
        const auto& b = *m_Owner->m_Binding;
        graph.AddPass(GetName(), {
            { b.VisBufferTarget, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.SceneDepth, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.VisualizeTargetRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::ReadWrite, RenderGraph::Load::Load }
        });
    }

    RenderPassResult VisibilityBufferScenePass::NaniteVisualizeStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled ||
            !m_Owner->m_ActiveViewRes || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("NaniteVisualize: frame not prepared");
        }
        m_Recorder.Reset(&context);
        const auto& b = *m_Owner->m_Binding;
        const auto& fs = *b.FrameState;
        const auto& viewRes = *m_Owner->m_ActiveViewRes;

        NaniteVisualizeDispatchInputs in{};
        in.Mode = b.VisualizeMode;
        in.Width = b.Width;
        in.Height = b.Height;
        in.DrawRecordCount = m_Owner->m_HasEligibleDraws ? m_Owner->m_DAGSelector.GetMaxOutputClusters() : 0u;
        in.SelectedClusterCount = in.DrawRecordCount;
        in.InstanceCount = fs.InstanceSlice.InstanceCount;
        in.ArenaTotalBytes = (fs.GeometryArena && fs.GeometryArena->GetBuffer())
            ? static_cast<uint32_t>(fs.GeometryArena->GetBuffer()->GetSize()) : 0u;
        in.ShowBorders = true;
        in.LinearOutput = (b.VisualizeTargetFormat == nri::Format::RGBA16_SFLOAT ||
                           b.VisualizeTargetFormat == nri::Format::RGBA32_SFLOAT);
        in.InvViewProjection = glm::inverse(b.ViewProjectionZO);
        in.VisBuffer = &viewRes.VisBuffer;
        in.SceneDepth = b.DepthTextureWrapper;
        in.VisDrawRecords = m_Owner->m_HasEligibleDraws ? m_Owner->m_DAGSelector.GetVisDrawRecordsBuffer() : nullptr;
        in.SelectedClusters = m_Owner->m_HasEligibleDraws ? m_Owner->m_DAGSelector.GetSelectedClustersBuffer() : nullptr;
        in.GeometryArena = fs.GeometryArena ? fs.GeometryArena->GetBuffer() : nullptr;
        in.Instances = fs.InstanceSlice.Buffer;
        in.DeformedArena = fs.DeformedSkinSlice.DeformedArenaBuffer;
        in.DeformedArenaTotalBytes = (in.DeformedArena && in.DeformedArena->IsValid())
            ? static_cast<uint32_t>(in.DeformedArena->GetSize()) : 0u;
        if (fs.UseVSM && fs.ActiveVSMManager && fs.ActiveVSMManager->IsInitialized()) {
            in.VSMPageTable = &fs.ActiveVSMManager->GetVirtualPageTableBuffer();
            in.VSMViews = &fs.ActiveVSMManager->GetActiveSlot().ViewDescUploadBuffer;
            in.VSMDirectionalViewCount = fs.ActiveVSMManager->GetTelemetry().ActiveDirectionalClipmaps;
            in.VSMTotalViewCount = static_cast<uint32_t>(fs.ActiveVSMManager->GetViews().size());
            in.VSMPageTableEntryCount = static_cast<uint32_t>(fs.ActiveVSMManager->GetCPUPageTable().size());
        }
        in.TargetColorRTVOverride = b.VisualizeTargetRTV;
        in.TargetColorFormat = b.VisualizeTargetFormat;
        m_PreparedInputs = in;

        if (!m_Owner->m_NaniteVisualizePass.BeginFrame() ||
            !m_Owner->m_NaniteVisualizePass.Prepare(m_PreparedInputs) ||
            !m_Owner->m_NaniteVisualizePass.DeclareReads(*context.Graph, GetName(), m_PreparedInputs)) {
            return RenderPassResult::Failed("NaniteVisualize: Prepare failed: " + m_Owner->m_NaniteVisualizePass.GetDiagnostic());
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::NaniteVisualizeStagePass::Record(const RenderPassContext& context) {
        KITE_PROFILE_SCOPE("NaniteVisualize::Record");
        if (!m_Owner->m_Binding.has_value() || !context.Commands) {
            return RenderPassResult::Failed("NaniteVisualize: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("NaniteVisualize: BeginPass failed");
        }
        const auto& b = *m_Owner->m_Binding;
        nri::AttachmentDesc col{};
        col.descriptor = b.VisualizeTargetRTV;
        col.loadOp = nri::LoadOp::LOAD;
        col.storeOp = nri::StoreOp::STORE;
        nri::RenderingDesc rd{};
        rd.colors = &col;
        rd.colorNum = 1u;
        m_Recorder.BeginRendering(rd);
        if (!m_Owner->m_NaniteVisualizePass.Record(*context.Commands, m_PreparedInputs, false)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("NaniteVisualize: Record failed: " + m_Owner->m_NaniteVisualizePass.GetDiagnostic());
        }
        m_Recorder.EndRendering();
        if (b.FrameState && b.FrameState->DrawCallCount) {
            *b.FrameState->DrawCallCount += 1u;
        }
        return {};
    }

    void VisibilityBufferScenePass::NaniteVisualizeStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
    }

    void VisibilityBufferScenePass::StampCompletion(RHICompletionToken token) {
        m_Pass.StampCompletion(token);
        if (m_DAGSelector.IsPrepared()) {
            m_DAGSelector.StampCompletion(token);
        }
        m_NaniteVisualizePass.StampCompletion(token);
        m_SWRasterizer.StampCompletion(token);
        for (auto& culler : m_Cullers) {
            if (culler.IsPrepared()) {
                culler.StampCompletion(token);
            }
        }
        for (auto& culler : m_WPOCullers) {
            if (culler.IsPrepared()) {
                culler.StampCompletion(token);
            }
        }
        for (auto& culler : m_DeformedCullers) {
            if (culler.IsPrepared()) {
                culler.StampCompletion(token);
            }
        }
        if (m_CompositeRing.IsValid()) {
            m_CompositeRing.StampActiveCompletion(token);
        }
        if ((!m_PendingMaterialRetirements.empty() || !m_PendingParamRetirements.empty()) &&
            RHIBindlessRegistry::Get().IsInitialized() &&
            RHIBindlessRegistry::Get().GetInitGeneration() == m_BindlessInitGeneration) {
            auto& reg = RHIBindlessRegistry::Get();
            for (const auto& h : m_PendingMaterialRetirements) {
                reg.UnregisterMaterialRecord(h, token);
            }
            for (const auto& h : m_PendingParamRetirements) {
                reg.FreeMaterialGraphParamBlock(h, token);
            }
        }
        m_PendingMaterialRetirements.clear();
        m_PendingParamRetirements.clear();
        m_ActiveGraphEvaluators.clear();
        m_Binding.reset();
        m_FramePrepared = false;
        m_HasEligibleDraws = false;
        m_SWRasterActiveForFrame = false;
        m_BinnedResolveActive = false;
        m_DeclaredCullMask = 0u;
        m_ActiveCullMask = 0u;
        m_DeclaredWPOMask = 0u;
        m_ActiveWPOMask = 0u;
        m_DeclaredDeformedCullMask = 0u;
        m_ActiveDeformedCullMask = 0u;
        for (auto& s : m_ActiveWPOSlots) s = {};
        m_PreparedEligibleCount = 0u;
    }

} // namespace Kite::Passes
