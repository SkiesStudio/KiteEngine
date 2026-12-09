#include "TerrainShadowPass.hpp"
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <glm/gtc/matrix_inverse.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace Kite::Passes {
    using namespace Kite::RHI;

    namespace {
        uint32_t CountTerrainShadowRootDwords(const nri::PipelineLayoutDesc& desc) noexcept {
            uint32_t dwords = desc.rootDescriptorNum * 2u;
            for (uint32_t i = 0u; i < desc.descriptorSetNum; ++i) {
                bool hasRes = false;
                bool hasSamp = false;
                for (uint32_t r = 0u; r < desc.descriptorSets[i].rangeNum; ++r) {
                    if (desc.descriptorSets[i].ranges[r].descriptorType == nri::DescriptorType::SAMPLER) {
                        hasSamp = true;
                    } else {
                        hasRes = true;
                    }
                }
                if (hasRes) ++dwords;
                if (hasSamp) ++dwords;
            }
            return dwords;
        }
    } // namespace

    TerrainShadowPass::TerrainShadowPass()
        : m_VSMStage(*this)
        , m_RTProxyStage(*this) {}

    bool TerrainShadowPass::Init(const RHIDevice& device) {
        Shutdown();
        if (!device.CanCreateResources()) {
            return false;
        }
        m_DeviceEpoch = device.GetEpoch();

        if (!m_LinearClampSampler.Init(RHISamplerDesc::Trilinear(RHIAddressMode::ClampToEdge)) ||
            !m_PointClampSampler.Init(RHISamplerDesc::Point(RHIAddressMode::ClampToEdge))) {
            Shutdown();
            return false;
        }
        if (!CompileShaders(device) || !CreateLayoutAndBuffers()) {
            Shutdown();
            return false;
        }

        RHIDescriptorRingDesc descRing{};
        descRing.PoolDesc.MaxDescriptorSets = 8u;
        descRing.PoolDesc.MaxTextures = 32u;
        descRing.PoolDesc.MaxStorageTextures = 8u;
        descRing.PoolDesc.MaxStructuredBuffers = 24u;
        descRing.PoolDesc.MaxStorageBuffers = 16u;
        descRing.PoolDesc.MaxSamplers = 16u;
        descRing.MinSlots = 3u;
        descRing.MaxSlots = 8u;
        descRing.DebugName = "TerrainShadowDescRing";
        if (!m_DescRing.Init(descRing, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& outSets) {
                const std::array<nri::Descriptor*, 2> samps{
                    m_LinearClampSampler.GetNative(), m_PointClampSampler.GetNative()
                };
                for (uint32_t i = 0u; i < 2u; ++i) {
                    auto* s1 = pool.AllocateDescriptorSet(m_Layout, 0u);
                    auto* s2 = pool.AllocateDescriptorSet(m_Layout, 1u);
                    if (!s1 || !s2 || !pool.UpdateSamplerRange(s1, 1u, 0u, samps)) return false;
                    outSets.push_back(s1);
                    outSets.push_back(s2);
                }
                return true;
            })) {
            Shutdown();
            return false;
        }

        RHIBufferRingDesc cbDesc{};
        cbDesc.BufferDesc = RHIBufferDesc::Constant(
            2ull * sizeof(RHITerrainShadowConstants), RHIMemoryLocation::HostUpload, "TerrainShadowConstantsRing");
        cbDesc.MinSlots = 3u;
        cbDesc.MaxSlots = 8u;
        if (!m_ConstantRing.Init(cbDesc)) {
            Shutdown();
            return false;
        }
        RHIBufferRingDesc vsmCbDesc{};
        vsmCbDesc.BufferDesc = RHIBufferDesc::Constant(
            2ull * sizeof(RHITerrainShadowConstants), RHIMemoryLocation::HostUpload, "TerrainVSMConstantsRing");
        vsmCbDesc.MinSlots = 3u;
        vsmCbDesc.MaxSlots = 8u;
        if (!m_VSMConstantRing.Init(vsmCbDesc)) {
            Shutdown();
            return false;
        }
        RHIBufferRingDesc dirtyMetaDesc{};
        dirtyMetaDesc.BufferDesc = RHIBufferDesc::Structured(
            4096u, sizeof(uint32_t), false, RHIMemoryLocation::HostUpload, "TerrainVSMDirtyMetaRing");
        dirtyMetaDesc.MinSlots = 3u;
        dirtyMetaDesc.MaxSlots = 8u;
        if (!m_DirtyMetaRing.Init(dirtyMetaDesc)) {
            Shutdown();
            return false;
        }

        RHIComputePipelineDesc vsmPsoDesc{};
        vsmPsoDesc.Layout = &m_Layout;
        vsmPsoDesc.ComputeShader = m_CSVSMShadow;
        m_VSMShadowPSO = RHIPipelineCache::Get().GetOrCreateComputePipeline(vsmPsoDesc);

        RHIComputePipelineDesc rtPsoDesc{};
        rtPsoDesc.Layout = &m_Layout;
        rtPsoDesc.ComputeShader = m_CSRTProxy;
        m_RTProxyPSO = RHIPipelineCache::Get().GetOrCreateComputePipeline(rtPsoDesc);

        if (!m_VSMShadowPSO || !m_RTProxyPSO) {
            KITE_CORE_ERROR("TerrainShadowPass: failed creating compute PSOs");
            Shutdown();
            return false;
        }

        m_Initialized = true;
        return true;
    }

    void TerrainShadowPass::Shutdown() {
        m_Frame.reset();
        m_ActiveClipmap = nullptr;
        m_ActiveVSMClipmap = nullptr;
        m_PreparedCB = nullptr;
        m_PreparedVSMCB = nullptr;
        m_PreparedDirtyMeta = nullptr;
        m_RTProxyReadyThisFrame = false;
        m_HasVSMClipmap = false;
        m_VSMStage.ResetRecorder();
        m_RTProxyStage.ResetRecorder();
        m_ConstantRing.Shutdown();
        m_VSMConstantRing.Shutdown();
        m_DirtyMetaRing.Shutdown();
        m_DescRing.Shutdown();
        m_RTProxyIndexBuffer.Shutdown();
        m_RTProxyVertexBuffer.Shutdown();
        m_FallbackRWFloat3Buf.Shutdown();
        m_FallbackUIntStructBuf.Shutdown();
        m_FallbackVSMUIntTex.Shutdown();
        m_FallbackRG16FTex.Shutdown();
        m_VSMShadowPSO = nullptr;
        m_RTProxyPSO = nullptr;
        m_Layout.Shutdown();
        m_CSRTProxy = {};
        m_CSVSMShadow = {};
        m_PointClampSampler.Shutdown();
        m_LinearClampSampler.Shutdown();
        m_RootDwords = 0u;
        m_Initialized = false;
    }

    bool TerrainShadowPass::ReloadShaders(const RHIDevice& device) {
        return Init(device);
    }

    void TerrainShadowPass::SetFrameInputs(TerrainShadowBinding binding) {
        m_Frame = std::move(binding);
        m_ActiveClipmap = nullptr;
        m_ActiveVSMClipmap = nullptr;
        m_RTProxyReadyThisFrame = false;
        m_HasVSMClipmap = false;
        m_FrameRingAcquired = false;
        m_PreparedCB = nullptr;
        m_PreparedVSMCB = nullptr;
        m_PreparedDirtyMeta = nullptr;
        if (m_Initialized && m_Frame && m_Frame->Enabled && m_Frame->World) {
            for (const auto& tc : m_Frame->World->TerrainClipmaps) {
                if ((tc.Flags & RenderTerrainClipmapFlagVisible) == 0u ||
                    !tc.HeightmapAtlasTex || !tc.HeightmapAtlasTex->IsValid()) {
                    continue;
                }
                if (!m_ActiveClipmap && m_Frame->EnableRTProxy &&
                    (tc.Flags & RenderTerrainClipmapFlagEnableRTProxy) != 0u &&
                    tc.RTProxyRadiusMeters > 0.0f &&
                    m_RTProxyVertexBuffer.IsValid() && m_RTProxyIndexBuffer.IsValid()) {
                    m_ActiveClipmap = &tc;
                    m_RTProxyReadyThisFrame = true;
                }
                if (!m_ActiveVSMClipmap && m_Frame->EnableVSMShadow &&
                    (tc.Flags & RenderTerrainClipmapFlagCastsShadows) != 0u) {
                    m_ActiveVSMClipmap = &tc;
                    m_HasVSMClipmap = true;
                }
            }
        }
    }

    void TerrainShadowPass::ClearFrameInputs() noexcept {
        m_Frame.reset();
        m_ActiveClipmap = nullptr;
        m_ActiveVSMClipmap = nullptr;
        m_RTProxyReadyThisFrame = false;
        m_HasVSMClipmap = false;
        m_FrameRingAcquired = false;
        m_PreparedCB = nullptr;
        m_PreparedVSMCB = nullptr;
        m_PreparedDirtyMeta = nullptr;
    }

    bool TerrainShadowPass::EnsureFrameRingSlots() {
        if (m_FrameRingAcquired && m_PreparedCB && m_PreparedVSMCB && m_PreparedDirtyMeta && m_DescRing.GetActivePool()) {
            return true;
        }
        if (!m_DescRing.EnsureIdleSlot(false)) {
            return false;
        }
        m_PreparedCB = m_ConstantRing.AcquireIdle(sizeof(RHITerrainShadowConstants));
        m_PreparedVSMCB = m_VSMConstantRing.AcquireIdle(sizeof(RHITerrainShadowConstants));
        m_PreparedDirtyMeta = m_DirtyMetaRing.AcquireIdle(4096ull * sizeof(uint32_t));
        if (!m_PreparedCB || !m_PreparedCB->IsValid() ||
            !m_PreparedVSMCB || !m_PreparedVSMCB->IsValid() ||
            !m_PreparedDirtyMeta || !m_PreparedDirtyMeta->IsValid()) {
            return false;
        }
        m_FrameRingAcquired = true;
        return true;
    }

    void TerrainShadowPass::StampCompletion(RHICompletionToken completion) {
        if (!completion) return;
        m_DescRing.StampActiveCompletion(completion);
        m_ConstantRing.StampActive(completion);
        m_VSMConstantRing.StampActive(completion);
        m_DirtyMetaRing.StampActive(completion);
    }

    TerrainRTProxyInfo TerrainShadowPass::GetRTProxyInfo() const noexcept {
        TerrainRTProxyInfo info{};
        info.Valid = m_Initialized && m_RTProxyReadyThisFrame &&
                     m_RTProxyVertexBuffer.IsValid() && m_RTProxyIndexBuffer.IsValid();
        if (info.Valid) {
            info.VertexBuffer = &m_RTProxyVertexBuffer;
            info.IndexBuffer = &m_RTProxyIndexBuffer;
            info.VertexCount = kRTProxyVertexCount;
            info.IndexCount = kRTProxyIndexCount;
            info.CenterRel = m_LastRTProxyCenterRel;
            info.RadiusMeters = m_LastRTProxyRadiusMeters;
        }
        return info;
    }

    bool TerrainShadowPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path path;
        std::string src;
        if (!LoadSceneShaderSource("TerrainShadowDepth.hlsl", path, src, "TerrainShadowPass")) {
            return false;
        }
        return CompileSceneShaderEntry(device, src, path, "CSRenderTerrainVSMShadows", RHIShaderStage::Compute,
                   m_CSVSMShadow, "TerrainShadowPass VSM CS") &&
               CompileSceneShaderEntry(device, src, path, "CSBuildTerrainRTProxy", RHIShaderStage::Compute,
                   m_CSRTProxy, "TerrainShadowPass RTProxy CS");
    }

    bool TerrainShadowPass::CreateLayoutAndBuffers() {
        const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
        const nri::RootDescriptorDesc cbv{ 0u, nri::DescriptorType::CONSTANT_BUFFER, cs };

        std::array<nri::DescriptorRangeDesc, 2> s1Ranges{};
        s1Ranges[0] = { 0u, 3u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::NONE };
        s1Ranges[1] = { 0u, 2u, nri::DescriptorType::SAMPLER, cs, nri::DescriptorRangeBits::NONE };

        std::array<nri::DescriptorRangeDesc, 3> s2Ranges{};
        s2Ranges[0] = { 0u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
        s2Ranges[1] = { 3u, 1u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::NONE };
        s2Ranges[2] = { 4u, 1u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

        const std::array<nri::DescriptorSetDesc, 2> sets = {
            nri::DescriptorSetDesc{ 1u, s1Ranges.data(), 2u, nri::DescriptorSetBits::NONE },
            nri::DescriptorSetDesc{ 2u, s2Ranges.data(), 3u, nri::DescriptorSetBits::NONE }
        };
        nri::PipelineLayoutDesc pl{};
        pl.rootRegisterSpace = 0u;
        pl.rootDescriptors = &cbv;
        pl.rootDescriptorNum = 1u;
        pl.descriptorSets = sets.data();
        pl.descriptorSetNum = 2u;
        pl.shaderStages = cs;

        m_RootDwords = CountTerrainShadowRootDwords(pl);
        if (m_RootDwords > 64u || !m_Layout.Init(pl)) {
            KITE_CORE_ERROR("TerrainShadowPass: layout invalid (dwords={})", m_RootDwords);
            return false;
        }

        auto rgDesc = RHITextureDesc::StorageTexture2D(1u, 1u, RHITextureFormat::RG16_FLOAT, "TerrainShadowFallbackRG16F");
        rgDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
        if (!m_FallbackRG16FTex.Init(rgDesc)) return false;
        const uint32_t zero32 = 0u;
        (void)m_FallbackRG16FTex.UploadRegion2D(0u, 0u, 0u, 1u, 1u, &zero32, 4u, 4u);

        auto vsmFbDesc = RHITextureDesc::StorageTexture2D(1u, 1u, RHITextureFormat::R32_UINT, "TerrainShadowFallbackVSMUInt");
        vsmFbDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage | RHITextureUsage::CopyDest;
        if (!m_FallbackVSMUIntTex.Init(vsmFbDesc)) return false;
        (void)m_FallbackVSMUIntTex.UploadRegion2D(0u, 0u, 0u, 1u, 1u, &zero32, 4u, 4u);

        const std::array<uint32_t, 64> zeros{};
        if (!m_FallbackUIntStructBuf.Init(
                RHIBufferDesc::Structured(4u, 64u, false, RHIMemoryLocation::HostUpload, "TerrainShadowFallbackStructBuf"),
                zeros.data())) {
            return false;
        }
        if (!m_FallbackRWFloat3Buf.Init(
                RHIBufferDesc::Structured(1u, sizeof(glm::vec3), true, RHIMemoryLocation::Device, "TerrainShadowFallbackRWFloat3"))) {
            return false;
        }

        // Near-field RT proxy vertex buffer (float3 x 33x33) & static triangle index buffer
        RHIBufferDesc vbDesc = RHIBufferDesc::Structured(
            kRTProxyVertexCount, sizeof(glm::vec3), true, RHIMemoryLocation::Device, "TerrainRTProxyVB");
        vbDesc.Usage |= RHIBufferUsage::AccelerationStructureBuildInput;
        if (!m_RTProxyVertexBuffer.Init(vbDesc)) {
            return false;
        }

        std::vector<uint32_t> proxyIndices;
        proxyIndices.reserve(kRTProxyIndexCount);
        for (uint32_t z = 0u; z < kRTProxyGridDim - 1u; ++z) {
            for (uint32_t x = 0u; x < kRTProxyGridDim - 1u; ++x) {
                const uint32_t i00 = z * kRTProxyGridDim + x;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + kRTProxyGridDim;
                const uint32_t i11 = i01 + 1u;
                proxyIndices.push_back(i00); proxyIndices.push_back(i01); proxyIndices.push_back(i10);
                proxyIndices.push_back(i10); proxyIndices.push_back(i01); proxyIndices.push_back(i11);
            }
        }
        RHIBufferDesc ibDesc = RHIBufferDesc::ASBuildInput(
            proxyIndices.size() * sizeof(uint32_t), 0u, RHIMemoryLocation::Device, "TerrainRTProxyIB");
        ibDesc.Usage |= RHIBufferUsage::Index;
        if (!m_RTProxyIndexBuffer.Init(ibDesc, proxyIndices.data())) {
            return false;
        }

        return true;
    }

    bool TerrainShadowPass::PrepareConstantsAndBindSpace1(const RenderPassContext& context,
                                                         RHIDescriptorPool& pool,
                                                         nri::DescriptorSet* s1Set,
                                                         const RenderTerrainClipmap& tc,
                                                         uint32_t dirtyTiles,
                                                         RHIBuffer* cbTarget) {
        if (!m_Frame.has_value() || !context.Camera || !context.World || !cbTarget) return false;
        const auto& f = *m_Frame;
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        if (!blackTex || !m_FallbackRG16FTex.IsValid()) return false;

        uint32_t shaderFlags = 0u;
        if (tc.HeightmapAtlasTex && tc.HeightmapAtlasTex->GetFormat() == RHITextureFormat::R32_FLOAT) shaderFlags |= (1u << 0u);
        if (tc.HoleMaskTex && tc.HoleMaskTex->IsValid()) shaderFlags |= (1u << 1u);
        if (f.HasDeformGrid && f.DeformGridTex && f.DeformGridTex->IsValid()) shaderFlags |= (1u << 2u);

        const float spanX = std::max(1.0f, tc.BoundsMax.x - tc.BoundsMin.x);
        const float spanZ = std::max(1.0f, tc.BoundsMax.z - tc.BoundsMin.z);
        const uint32_t atlasW = std::max(1u, tc.AtlasTexWidth);
        const uint32_t atlasH = std::max(1u, tc.AtlasTexHeight);

        const glm::vec3 camRel = context.World->HasViewOrigin
            ? context.Camera->MakeRelativeToOrigin(context.World->ViewOriginD).GetPosition()
            : context.Camera->GetPosition();
        const float proxyRadius = std::clamp(tc.RTProxyRadiusMeters, 32.0f, 1024.0f);
        const float cellStep = (2.0f * proxyRadius) / static_cast<float>(kRTProxyGridDim - 1u);
        const glm::vec2 snappedCenter(
            std::floor(camRel.x / std::max(1.0f, cellStep)) * std::max(1.0f, cellStep),
            std::floor(camRel.z / std::max(1.0f, cellStep)) * std::max(1.0f, cellStep));
        m_LastRTProxyCenterRel = glm::vec3(snappedCenter.x, tc.Position.y, snappedCenter.y);
        m_LastRTProxyRadiusMeters = proxyRadius;

        RHITerrainShadowConstants cb{};
        cb.AtlasOriginAndInvSpanXZ = glm::vec4(tc.Position.x, tc.Position.z, 1.0f / spanX, 1.0f / spanZ);
        cb.AtlasSpanAndTexelXZ = glm::vec4(spanX, spanZ, 1.0f / static_cast<float>(atlasW), 1.0f / static_cast<float>(atlasH));
        cb.HeightAndSpacing = glm::vec4(tc.Position.y, tc.MinHeightMeters, tc.MaxHeightMeters, std::max(0.0625f, tc.SpacingMeters));
        cb.DeformOriginAndInvSpan = f.HasDeformGrid
            ? glm::vec4(f.DeformOriginRelXZ.x, f.DeformOriginRelXZ.y, 1.0f / std::max(8.0f, f.DeformSpanMeters), 1.0f / 1024.0f)
            : glm::vec4(0.0f);
        cb.RTProxyCenterAndRadius = glm::vec4(snappedCenter.x, snappedCenter.y, proxyRadius, static_cast<float>(kRTProxyGridDim));
        uint32_t viewCount = 0u;
        uint32_t pageSize = kVSMPageSizeTexels;
        uint32_t tilesPerAxis = 16u;
        if (f.VSMManager && f.VSMManager->IsInitialized()) {
            const auto& cfg = f.VSMManager->GetPoolConfig();
            pageSize = cfg.PageSizeTexels;
            tilesPerAxis = cfg.TilesPerAxis;
            const auto& views = f.VSMManager->GetViews();
            viewCount = std::min<uint32_t>(static_cast<uint32_t>(views.size()), 16u);
            for (uint32_t vi = 0u; vi < viewCount; ++vi) {
                cb.InvLightClipToWorld[vi] = glm::inverse(views[vi].LightViewProjection);
            }
        }
        cb.VSMConfig = glm::uvec4(viewCount, pageSize, tilesPerAxis, shaderFlags);
        cb.DirtyTileCountAndPad = glm::uvec4(dirtyTiles, std::clamp(f.MaxRaySteps, 4u, 16u), 0u, 0u);

        if (!cbTarget->UpdateData(&cb, sizeof(cb), 0u)) {
            return false;
        }

        const std::array<nri::Descriptor*, 3> srvs{
            (tc.HeightmapAtlasTex && tc.HeightmapAtlasTex->GetSRV()) ? tc.HeightmapAtlasTex->GetSRV() : blackTex->GetSRV(),
            (f.HasDeformGrid && f.DeformGridTex && f.DeformGridTex->GetSRV()) ? f.DeformGridTex->GetSRV() : m_FallbackRG16FTex.GetSRV(),
            (tc.HoleMaskTex && tc.HoleMaskTex->GetSRV()) ? tc.HoleMaskTex->GetSRV() : blackTex->GetSRV()
        };
        return pool.UpdateTextureRange(s1Set, 0u, 0u, srvs);
    }

    bool TerrainShadowPass::DeclareSpace1Reads(RenderGraph& graph, const char* passName, const RenderTerrainClipmap& tc) {
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        if (!blackTex) return false;
        if (tc.HeightmapAtlasTex && tc.HeightmapAtlasTex->IsValid() && tc.HeightmapAtlasTex->GetSRV()) {
            (void)graph.DeclareRead(passName, tc.HeightmapAtlasTex->GetSRV());
        } else {
            (void)graph.DeclareRead(passName, blackTex->GetSRV());
        }
        if (m_Frame && m_Frame->HasDeformGrid && m_Frame->DeformGridTex && m_Frame->DeformGridTex->IsValid() && m_Frame->DeformGridTex->GetSRV()) {
            (void)graph.DeclareRead(passName, m_Frame->DeformGridTex->GetSRV());
        } else if (m_FallbackRG16FTex.IsValid() && m_FallbackRG16FTex.GetSRV()) {
            (void)graph.DeclareRead(passName, m_FallbackRG16FTex.GetSRV());
        }
        if (tc.HoleMaskTex && tc.HoleMaskTex->IsValid() && tc.HoleMaskTex->GetSRV()) {
            (void)graph.DeclareRead(passName, tc.HoleMaskTex->GetSRV());
        } else {
            (void)graph.DeclareRead(passName, blackTex->GetSRV());
        }
        return true;
    }

    // ---------- RTProxyStagePass ("TerrainRTProxyBuild") ----------
    RenderPassResult TerrainShadowPass::RTProxyStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->IsInitialized() || !m_Owner->m_Frame.has_value() ||
            !m_Owner->m_Frame->Enabled || !m_Owner->m_Frame->EnableRTProxy || !context.World) {
            m_Owner->m_RTProxyReadyThisFrame = false;
            return { RenderPassStatus::Disabled, "TerrainRTProxyBuild: disabled" };
        }
        if (!m_Owner->m_ActiveClipmap) {
            for (const auto& tc : context.World->TerrainClipmaps) {
                if ((tc.Flags & RenderTerrainClipmapFlagVisible) != 0u &&
                    (tc.Flags & RenderTerrainClipmapFlagEnableRTProxy) != 0u &&
                    tc.RTProxyRadiusMeters > 0.0f &&
                    tc.HeightmapAtlasTex && tc.HeightmapAtlasTex->IsValid()) {
                    m_Owner->m_ActiveClipmap = &tc;
                    break;
                }
            }
        }
        if (!m_Owner->m_ActiveClipmap) {
            m_Owner->m_RTProxyReadyThisFrame = false;
            return { RenderPassStatus::Disabled, "TerrainRTProxyBuild: no RT proxy clipmap" };
        }
        m_Owner->m_RTProxyReadyThisFrame = true;
        return {};
    }

    void TerrainShadowPass::RTProxyStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner || !m_Owner->m_ActiveClipmap || !m_Owner->m_Frame.has_value()) return;
        std::vector<RenderGraph::Use> uses;
        if (m_Owner->m_FallbackVSMUIntTex.IsValid()) {
            const auto fbVsmRes = graph.Import("TerrainShadowFallbackVSMUInt", m_Owner->m_FallbackVSMUIntTex.GetNative(), true);
            uses.push_back({ fbVsmRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write });
        }
        if (m_Owner->m_Frame->HasDeformGrid && m_Owner->m_Frame->DeformGridRes != UINT32_MAX) {
            uses.push_back({ m_Owner->m_Frame->DeformGridRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read });
        }
        graph.AddPass(GetName(), std::move(uses));
        (void)graph.DeclareBuffer(GetName(), m_Owner->m_FallbackUIntStructBuf.AcquireLease(),
                                  RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "TerrainShadowFallbackStructBuf");
        (void)graph.DeclareBuffer(GetName(), m_Owner->m_RTProxyVertexBuffer.AcquireLease(),
                                  RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false, "TerrainRTProxyVB");
    }

    RenderPassResult TerrainShadowPass::RTProxyStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->m_ActiveClipmap || !context.Graph) return RenderPassResult::Failed("TerrainRTProxyBuild: invalid");
        m_Recorder.Reset(&context);
        if (!m_Owner->EnsureFrameRingSlots()) return RenderPassResult::Failed("TerrainRTProxyBuild: desc/cb ring busy");
        auto* pool = m_Owner->m_DescRing.GetActivePool();
        auto* s1Set = m_Owner->m_DescRing.GetActiveSet(0u);
        auto* s2Set = m_Owner->m_DescRing.GetActiveSet(1u);
        if (!pool || !s1Set || !s2Set ||
            !m_Owner->PrepareConstantsAndBindSpace1(context, *pool, s1Set, *m_Owner->m_ActiveClipmap, 0u, m_Owner->m_PreparedCB) ||
            !m_Owner->DeclareSpace1Reads(*context.Graph, GetName(), *m_Owner->m_ActiveClipmap)) {
            return RenderPassResult::Failed("TerrainRTProxyBuild: failed preparing constants");
        }
        const std::array<nri::Descriptor*, 1> vsmFb{ m_Owner->m_FallbackVSMUIntTex.GetUAV() };
        const std::array<nri::Descriptor*, 3> srvs{
            m_Owner->m_FallbackUIntStructBuf.GetSRV(),
            m_Owner->m_FallbackUIntStructBuf.GetSRV(),
            m_Owner->m_FallbackUIntStructBuf.GetSRV()
        };
        const std::array<nri::Descriptor*, 1> rtUav{ m_Owner->m_RTProxyVertexBuffer.GetUAV() };
        if (!pool->UpdateBufferRange(s2Set, 0u, 0u, srvs) ||
            !pool->UpdateTextureRange(s2Set, 1u, 0u, vsmFb) ||
            !pool->UpdateBufferRange(s2Set, 2u, 0u, rtUav)) {
            return RenderPassResult::Failed("TerrainRTProxyBuild: failed updating space2");
        }
        (void)context.Graph->DeclareRead(GetName(), m_Owner->m_PreparedCB->GetCBV());
        m_Owner->m_RTProxyReadyThisFrame = true;
        return {};
    }

    RenderPassResult TerrainShadowPass::RTProxyStagePass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Owner || !m_Owner->m_RTProxyPSO || !m_Owner->m_PreparedCB) return {};
        auto* pool = m_Owner->m_DescRing.GetActivePool();
        auto* s1Set = m_Owner->m_DescRing.GetActiveSet(0u);
        auto* s2Set = m_Owner->m_DescRing.GetActiveSet(1u);
        if (!pool || !s1Set || !s2Set) return RenderPassResult::Failed("TerrainRTProxyBuild: missing desc sets");

        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) return RenderPassResult::Failed("TerrainRTProxyBuild: BeginPass failed");

        auto& cmd = m_Recorder.Commands();
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner->m_Layout);
        pool->Bind(cmd.GetNative());
        cmd.KeepAlive(m_Owner->m_PreparedCB->AcquireLease());
        cmd.KeepAlive(pool->AcquireLease());
        if (!m_Recorder.BindDescriptor(0u, s1Set, nri::BindPoint::COMPUTE) ||
            !m_Recorder.BindDescriptor(1u, s2Set, nri::BindPoint::COMPUTE)) {
            return RenderPassResult::Failed("TerrainRTProxyBuild: failed binding desc sets");
        }
        cmd.SetRootDescriptor(0u, m_Owner->m_PreparedCB->GetCBV(), 0u, nri::BindPoint::COMPUTE);
        cmd.SetPipeline(m_Owner->m_RTProxyPSO);
        const uint32_t groups = (kRTProxyGridDim + 7u) / 8u;
        cmd.Dispatch(groups, groups, 1u);
        if (m_Owner->m_Frame && m_Owner->m_Frame->DispatchCount) ++(*m_Owner->m_Frame->DispatchCount);
        return {};
    }

    void TerrainShadowPass::RTProxyStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    // ---------- VSMStagePass ("TerrainShadowDepth") ----------
    RenderPassResult TerrainShadowPass::VSMStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->IsInitialized() || !m_Owner->m_Frame.has_value() ||
            !m_Owner->m_Frame->Enabled || !m_Owner->m_Frame->EnableVSMShadow ||
            !m_Owner->m_Frame->VSMManager || !m_Owner->m_Frame->VSMManager->IsInitialized() ||
            m_Owner->m_Frame->VSMManager->GetDirtyTileCount() == 0u ||
            m_Owner->m_Frame->VSMManager->GetViews().empty() || !context.World) {
            return { RenderPassStatus::Disabled, "TerrainShadowDepth: no dirty VSM pages or disabled" };
        }
        if (!m_Owner->m_ActiveVSMClipmap) {
            for (const auto& tc : context.World->TerrainClipmaps) {
                if ((tc.Flags & RenderTerrainClipmapFlagVisible) != 0u &&
                    (tc.Flags & RenderTerrainClipmapFlagCastsShadows) != 0u &&
                    tc.HeightmapAtlasTex && tc.HeightmapAtlasTex->IsValid()) {
                    m_Owner->m_ActiveVSMClipmap = &tc;
                    m_Owner->m_HasVSMClipmap = true;
                    break;
                }
            }
        }
        if (!m_Owner->m_ActiveVSMClipmap) {
            return { RenderPassStatus::Disabled, "TerrainShadowDepth: no shadow-casting terrain clipmap" };
        }
        return {};
    }

    void TerrainShadowPass::VSMStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner || !m_Owner->m_ActiveVSMClipmap || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->VSMManager ||
            m_Owner->m_Frame->VSMManager->GetDirtyTileCount() == 0u) {
            return;
        }
        const auto& f = *m_Owner->m_Frame;
        auto* mgr = f.VSMManager;
        const auto physRes = graph.Import("VSMPhysicalPagePool", mgr->GetPhysicalPagePoolTexture().GetNative(), true);
        std::vector<RenderGraph::Use> uses{
            { physRes, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite }
        };
        if (f.HasDeformGrid && f.DeformGridRes != UINT32_MAX) {
            uses.push_back({ f.DeformGridRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read });
        }
        graph.AddPass(GetName(), std::move(uses), f.VSMAfterPasses);

        auto& mgrSlot = mgr->GetActiveSlot();
        (void)graph.DeclareBuffer(GetName(), mgrSlot.ViewDescUploadBuffer.AcquireLease(), RHIAccess::ShaderResourceRead);
        (void)graph.DeclareBuffer(GetName(), mgr->GetDirtyTileListBuffer().AcquireLease(), RHIAccess::ShaderResourceRead);
        (void)graph.DeclareBuffer(GetName(), m_Owner->m_FallbackRWFloat3Buf.AcquireLease(),
                                  RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, true, "TerrainShadowFallbackRWFloat3");
    }

    RenderPassResult TerrainShadowPass::VSMStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->m_ActiveVSMClipmap || !m_Owner->m_Frame.has_value() ||
            !m_Owner->m_Frame->VSMManager || !context.Graph) {
            return RenderPassResult::Failed("TerrainShadowDepth: invalid");
        }
        m_Recorder.Reset(&context);
        auto* mgr = m_Owner->m_Frame->VSMManager;
        auto& mgrSlot = mgr->GetActiveSlot();
        const uint32_t dirtyCount = mgr->GetDirtyTileCount();
        if (dirtyCount == 0u) return {};

        if (!m_Owner->EnsureFrameRingSlots()) return RenderPassResult::Failed("TerrainShadowDepth: desc/cb ring busy");
        auto* pool = m_Owner->m_DescRing.GetActivePool();
        auto* s1Set = m_Owner->m_DescRing.GetActiveSet(2u);
        auto* s2Set = m_Owner->m_DescRing.GetActiveSet(3u);
        if (!pool || !s1Set || !s2Set || !m_Owner->m_PreparedDirtyMeta ||
            !m_Owner->PrepareConstantsAndBindSpace1(context, *pool, s1Set, *m_Owner->m_ActiveVSMClipmap, dirtyCount, m_Owner->m_PreparedVSMCB) ||
            !m_Owner->DeclareSpace1Reads(*context.Graph, GetName(), *m_Owner->m_ActiveVSMClipmap)) {
            return RenderPassResult::Failed("TerrainShadowDepth: failed preparing constants");
        }
        const auto& dirtyTiles = mgr->GetDirtyPhysicalTiles();
        const auto& physTiles = mgr->GetPhysicalTiles();
        const auto& views = mgr->GetViews();
        const uint32_t uploadCount = std::min<uint32_t>(dirtyCount, 4096u);
        std::vector<uint32_t> packedCoords(uploadCount, 0xFFFFFFFFu);
        for (uint32_t di = 0u; di < uploadCount; ++di) {
            const uint32_t physIdx = (di < dirtyTiles.size()) ? dirtyTiles[di] : UINT32_MAX;
            if (physIdx >= physTiles.size()) continue;
            const uint32_t boundEntry = physTiles[physIdx].BoundEntryIndex;
            if (boundEntry == kVSMInvalidPageIndex) continue;
            for (uint32_t vi = 0u; vi < static_cast<uint32_t>(views.size()) && vi < 16u; ++vi) {
                const auto& v = views[vi];
                if ((v.TableLayoutAndFlags.w & 1u) == 0u || v.TableLayoutAndFlags.z != 0u) continue;
                const uint32_t baseIdx = v.TableLayoutAndFlags.x;
                const uint32_t dim = std::max(1u, v.TableLayoutAndFlags.y);
                if (boundEntry >= baseIdx && boundEntry < baseIdx + dim * dim) {
                    const uint32_t e = boundEntry - baseIdx;
                    const int32_t wx = static_cast<int32_t>(e % dim);
                    const int32_t wy = static_cast<int32_t>(e / dim);
                    const int32_t idim = static_cast<int32_t>(dim);
                    const uint32_t rawX = static_cast<uint32_t>(((wx - v.ToroidalPageOffset.x) % idim + idim) % idim);
                    const uint32_t rawY = static_cast<uint32_t>(((wy - v.ToroidalPageOffset.y) % idim + idim) % idim);
                    packedCoords[di] = (vi & 0xFFu) | ((rawX & 0xFFFu) << 8u) | ((rawY & 0xFFFu) << 20u);
                    break;
                }
            }
        }
        if (!m_Owner->m_PreparedDirtyMeta->UpdateData(packedCoords.data(), packedCoords.size() * sizeof(uint32_t), 0u)) {
            return RenderPassResult::Failed("TerrainShadowDepth: failed uploading dirty tile coords");
        }
        (void)context.Graph->DeclareBuffer(GetName(), m_Owner->m_PreparedDirtyMeta->AcquireLease(),
                                          RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "TerrainVSMDirtyMeta");
        const std::array<nri::Descriptor*, 1> physUav{ mgr->GetPhysicalPagePoolTexture().GetUAV() };
        const std::array<nri::Descriptor*, 3> srvs{
            mgrSlot.ViewDescUploadBuffer.GetSRV(),
            m_Owner->m_PreparedDirtyMeta->GetSRV(),
            mgr->GetDirtyTileListBuffer().GetSRV()
        };
        const std::array<nri::Descriptor*, 1> rtFb{ m_Owner->m_FallbackRWFloat3Buf.GetUAV() };
        if (!pool->UpdateBufferRange(s2Set, 0u, 0u, srvs) ||
            !pool->UpdateTextureRange(s2Set, 1u, 0u, physUav) ||
            !pool->UpdateBufferRange(s2Set, 2u, 0u, rtFb)) {
            return RenderPassResult::Failed("TerrainShadowDepth: failed updating space2");
        }
        (void)context.Graph->DeclareRead(GetName(), m_Owner->m_PreparedVSMCB->GetCBV());
        return {};
    }

    RenderPassResult TerrainShadowPass::VSMStagePass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Owner || !m_Owner->m_VSMShadowPSO || !m_Owner->m_Frame.has_value() ||
            !m_Owner->m_Frame->VSMManager) return {};
        const uint32_t dirtyCount = m_Owner->m_Frame->VSMManager->GetDirtyTileCount();
        if (dirtyCount == 0u) return {};
        auto* pool = m_Owner->m_DescRing.GetActivePool();
        auto* s1Set = m_Owner->m_DescRing.GetActiveSet(2u);
        auto* s2Set = m_Owner->m_DescRing.GetActiveSet(3u);
        if (!pool || !s1Set || !s2Set || !m_Owner->m_PreparedVSMCB) {
            return RenderPassResult::Failed("TerrainShadowDepth: missing desc sets");
        }

        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) return RenderPassResult::Failed("TerrainShadowDepth: BeginPass failed");

        auto& cmd = m_Recorder.Commands();
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner->m_Layout);
        pool->Bind(cmd.GetNative());
        cmd.KeepAlive(m_Owner->m_PreparedVSMCB->AcquireLease());
        if (m_Owner->m_PreparedDirtyMeta) {
            cmd.KeepAlive(m_Owner->m_PreparedDirtyMeta->AcquireLease());
        }
        cmd.KeepAlive(pool->AcquireLease());
        if (!m_Recorder.BindDescriptor(0u, s1Set, nri::BindPoint::COMPUTE) ||
            !m_Recorder.BindDescriptor(1u, s2Set, nri::BindPoint::COMPUTE)) {
            return RenderPassResult::Failed("TerrainShadowDepth: failed binding desc sets");
        }
        cmd.SetRootDescriptor(0u, m_Owner->m_PreparedVSMCB->GetCBV(), 0u, nri::BindPoint::COMPUTE);
        cmd.SetPipeline(m_Owner->m_VSMShadowPSO);

        const uint32_t pageSize = std::max(8u, m_Owner->m_Frame->VSMManager->GetPoolConfig().PageSizeTexels);
        const uint32_t groupsXY = (pageSize + 7u) / 8u;
        cmd.Dispatch(groupsXY, groupsXY, dirtyCount);
        if (m_Owner->m_Frame->DispatchCount) ++(*m_Owner->m_Frame->DispatchCount);
        return {};
    }

    void TerrainShadowPass::VSMStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

} // namespace Kite::Passes
