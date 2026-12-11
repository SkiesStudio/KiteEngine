#include "TerrainHeightfieldPass.hpp"
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/SceneLighting.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace Kite::Passes {
    using namespace Kite::RHI;

    namespace {
        uint32_t CountLayoutRootDwords(const nri::PipelineLayoutDesc& desc) noexcept {
            uint32_t dwords = desc.rootDescriptorNum * 2u;
            for (uint32_t rc = 0u; rc < desc.rootConstantNum; ++rc) {
                dwords += (desc.rootConstants[rc].size + 3u) / 4u;
            }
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

    TerrainHeightfieldPass::TerrainHeightfieldPass()
        : m_VisRasterStage(*this)
        , m_MatEvalStage(*this)
        , m_ForwardStage(*this) {}

    bool TerrainHeightfieldPass::Init(const RHIDevice& device) {
        Shutdown();
        if (!device.CanCreateResources()) {
            return false;
        }
        m_DeviceEpoch = device.GetEpoch();
        m_PipelineCacheEpoch = m_DeviceEpoch;

        if (!m_RingMesh.Init(ClipmapRingMesh::kDefaultGridQuads)) {
            Shutdown();
            return false;
        }
        if (!m_LinearClampSampler.Init(RHISamplerDesc::Trilinear(RHIAddressMode::ClampToEdge)) ||
            !m_PointClampSampler.Init(RHISamplerDesc::Point(RHIAddressMode::ClampToEdge)) ||
            !m_AnisoWrapSampler.Init(RHISamplerDesc::Anisotropic16x())) {
            Shutdown();
            return false;
        }
        if (!CompileShaders(device) || !CreateLayoutsAndFallbacks()) {
            Shutdown();
            return false;
        }

        RHIDescriptorRingDesc gfxRing{};
        gfxRing.PoolDesc.MaxDescriptorSets = 8u;
        gfxRing.PoolDesc.MaxTextures = 64u;
        gfxRing.PoolDesc.MaxSamplers = 24u;
        gfxRing.MinSlots = 3u;
        gfxRing.MaxSlots = 8u;
        gfxRing.DebugName = "TerrainHeightfieldGfxDescRing";
        if (!m_GfxDescRing.Init(gfxRing, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& outSets) {
                const std::array<nri::Descriptor*, 3> samps{
                    m_LinearClampSampler.GetNative(), m_PointClampSampler.GetNative(), m_AnisoWrapSampler.GetNative()
                };
                for (uint32_t s = 0u; s < 4u; ++s) {
                    auto* set = pool.AllocateDescriptorSet(m_GfxLayout, 0u);
                    if (!set || !pool.UpdateSamplerRange(set, 1u, 0u, samps)) return false;
                    outSets.push_back(set);
                }
                return true;
            })) {
            Shutdown();
            return false;
        }

        RHIDescriptorRingDesc compRing{};
        compRing.PoolDesc.MaxDescriptorSets = 8u;
        compRing.PoolDesc.MaxTextures = 64u;
        compRing.PoolDesc.MaxStorageTextures = 32u;
        compRing.PoolDesc.MaxSamplers = 24u;
        compRing.MinSlots = 3u;
        compRing.MaxSlots = 8u;
        compRing.DebugName = "TerrainHeightfieldComputeDescRing";
        if (!m_ComputeDescRing.Init(compRing, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& outSets) {
                const std::array<nri::Descriptor*, 3> samps{
                    m_LinearClampSampler.GetNative(), m_PointClampSampler.GetNative(), m_AnisoWrapSampler.GetNative()
                };
                for (uint32_t s = 0u; s < 2u; ++s) {
                    auto* s1 = pool.AllocateDescriptorSet(m_ComputeLayout, 0u);
                    auto* s2 = pool.AllocateDescriptorSet(m_ComputeLayout, 1u);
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
            8ull * sizeof(RHITerrainClipmapConstants), RHIMemoryLocation::HostUpload, "TerrainClipmapConstantsRing");
        cbDesc.MinSlots = 3u;
        cbDesc.MaxSlots = 8u;
        if (!m_ConstantRing.Init(cbDesc)) {
            Shutdown();
            return false;
        }

        RHIComputePipelineDesc compDesc{};
        compDesc.Layout = &m_ComputeLayout;
        compDesc.ComputeShader = m_CSMatEval;
        m_MatEvalPSO = RHIPipelineCache::Get().GetOrCreateComputePipeline(compDesc);
        if (!m_MatEvalPSO) {
            KITE_CORE_ERROR("TerrainHeightfieldPass: failed creating CSTerrainMaterialEval PSO");
            Shutdown();
            return false;
        }

        MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::TerrainClipmap, m_RingMesh.GetGPUBufferBytes());
        m_Initialized = true;
        return true;
    }

    void TerrainHeightfieldPass::Shutdown() {
        const uint64_t ringBytes = m_RingMesh.GetGPUBufferBytes();
        if (m_Initialized && ringBytes > 0ull) {
            MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::TerrainClipmap, ringBytes);
        }
        m_Frame.reset();
        m_HasActiveVisibleClipmap = false;
        m_PreparedDraws.clear();
        m_ConstantScratch.clear();
        m_PreparedCB = nullptr;
        m_VisRasterStage.ResetRecorder();
        m_MatEvalStage.ResetRecorder();
        m_ForwardStage.ResetRecorder();
        m_ConstantRing.Shutdown();
        m_ComputeDescRing.Shutdown();
        m_GfxDescRing.Shutdown();
        m_FallbackUIntTex.Shutdown();
        m_FallbackUIntSRVTex.Shutdown();
        m_FallbackRecvF16Tex.Shutdown();
        m_FallbackRG16FTex.Shutdown();
        m_FallbackFloatArrayTex.Shutdown();
        m_GfxPipelines.clear();
        m_MatEvalPSO = nullptr;
        m_ComputeLayout.Shutdown();
        m_GfxLayout.Shutdown();
        m_VS = {};
        m_PSVis = {};
        m_PSForward = {};
        m_CSMatEval = {};
        m_AnisoWrapSampler.Shutdown();
        m_PointClampSampler.Shutdown();
        m_LinearClampSampler.Shutdown();
        m_RingMesh.Shutdown();
        m_GfxRootDwords = 0u;
        m_ComputeRootDwords = 0u;
        m_Initialized = false;
    }

    bool TerrainHeightfieldPass::ReloadShaders(const RHIDevice& device) {
        return Init(device);
    }

    void TerrainHeightfieldPass::SetFrameInputs(TerrainHeightfieldBinding binding) {
        m_Frame = std::move(binding);
        m_PreparedDraws.clear();
        m_ConstantScratch.clear();
        m_PreparedCB = nullptr;
        m_HasActiveVisibleClipmap = false;
        if (m_Initialized && m_Frame && m_Frame->Enabled && m_Frame->World) {
            for (const auto& tc : m_Frame->World->TerrainClipmaps) {
                if ((tc.Flags & RenderTerrainClipmapFlagVisible) != 0u &&
                    tc.HeightmapAtlasTex && tc.HeightmapAtlasTex->IsValid()) {
                    m_HasActiveVisibleClipmap = true;
                    break;
                }
            }
        }
    }

    void TerrainHeightfieldPass::ClearFrameInputs() noexcept {
        m_Frame.reset();
        m_HasActiveVisibleClipmap = false;
        m_PreparedDraws.clear();
        m_ConstantScratch.clear();
        m_PreparedCB = nullptr;
    }

    void TerrainHeightfieldPass::StampCompletion(RHICompletionToken completion) {
        if (!completion) return;
        m_GfxDescRing.StampActiveCompletion(completion);
        m_ComputeDescRing.StampActiveCompletion(completion);
        m_ConstantRing.StampActive(completion);
    }

    bool TerrainHeightfieldPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path path;
        std::string src;
        if (!LoadSceneShaderSource("TerrainHeightfieldVis.hlsl", path, src, "TerrainHeightfieldPass")) {
            return false;
        }
        return CompileSceneShaderEntry(device, src, path, "VSMain", RHIShaderStage::Vertex,
                   m_VS, "TerrainHeightfieldPass VS") &&
               CompileSceneShaderEntry(device, src, path, "PSMainVis", RHIShaderStage::Fragment,
                   m_PSVis, "TerrainHeightfieldPass PSVis") &&
               CompileSceneShaderEntry(device, src, path, "PSMainForward", RHIShaderStage::Fragment,
                   m_PSForward, "TerrainHeightfieldPass PSForward") &&
               CompileSceneShaderEntry(device, src, path, "CSTerrainMaterialEval", RHIShaderStage::Compute,
                   m_CSMatEval, "TerrainHeightfieldPass CSMatEval");
    }

    bool TerrainHeightfieldPass::CreateLayoutsAndFallbacks() {
        const nri::StageBits gfxStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        const nri::RootDescriptorDesc gfxCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, gfxStages };
        const nri::RootConstantDesc gfxPush{ 1u, sizeof(TerrainRingPushData), gfxStages };

        std::array<nri::DescriptorRangeDesc, 2> s1Ranges{};
        s1Ranges[0] = { 0u, 8u, nri::DescriptorType::TEXTURE, gfxStages, nri::DescriptorRangeBits::NONE };
        s1Ranges[1] = { 0u, 3u, nri::DescriptorType::SAMPLER, gfxStages, nri::DescriptorRangeBits::NONE };
        const nri::DescriptorSetDesc gfxS1{ 1u, s1Ranges.data(), 2u, nri::DescriptorSetBits::NONE };

        nri::PipelineLayoutDesc gfxPl{};
        gfxPl.rootRegisterSpace = 0u;
        gfxPl.rootDescriptors = &gfxCB;
        gfxPl.rootDescriptorNum = 1u;
        gfxPl.rootConstants = &gfxPush;
        gfxPl.rootConstantNum = 1u;
        gfxPl.descriptorSets = &gfxS1;
        gfxPl.descriptorSetNum = 1u;
        gfxPl.shaderStages = gfxStages;

        m_GfxRootDwords = CountLayoutRootDwords(gfxPl);
        if (m_GfxRootDwords > 64u || !m_GfxLayout.Init(gfxPl)) {
            KITE_CORE_ERROR("TerrainHeightfieldPass: graphics layout invalid (dwords={})", m_GfxRootDwords);
            return false;
        }

        const nri::StageBits csStage = nri::StageBits::COMPUTE_SHADER;
        const nri::RootDescriptorDesc csCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, csStage };
        std::array<nri::DescriptorRangeDesc, 2> csS1Ranges{};
        csS1Ranges[0] = { 0u, 8u, nri::DescriptorType::TEXTURE, csStage, nri::DescriptorRangeBits::NONE };
        csS1Ranges[1] = { 0u, 3u, nri::DescriptorType::SAMPLER, csStage, nri::DescriptorRangeBits::NONE };
        std::array<nri::DescriptorRangeDesc, 2> csS2Ranges{};
        csS2Ranges[0] = { 0u, 3u, nri::DescriptorType::TEXTURE, csStage, nri::DescriptorRangeBits::NONE };
        csS2Ranges[1] = { 3u, 8u, nri::DescriptorType::STORAGE_TEXTURE, csStage, nri::DescriptorRangeBits::NONE };

        const std::array<nri::DescriptorSetDesc, 2> csSets = {
            nri::DescriptorSetDesc{ 1u, csS1Ranges.data(), 2u, nri::DescriptorSetBits::NONE },
            nri::DescriptorSetDesc{ 2u, csS2Ranges.data(), 2u, nri::DescriptorSetBits::NONE }
        };
        nri::PipelineLayoutDesc csPl{};
        csPl.rootRegisterSpace = 0u;
        csPl.rootDescriptors = &csCB;
        csPl.rootDescriptorNum = 1u;
        csPl.descriptorSets = csSets.data();
        csPl.descriptorSetNum = 2u;
        csPl.shaderStages = csStage;

        m_ComputeRootDwords = CountLayoutRootDwords(csPl);
        if (m_ComputeRootDwords > 64u || !m_ComputeLayout.Init(csPl)) {
            KITE_CORE_ERROR("TerrainHeightfieldPass: compute layout invalid (dwords={})", m_ComputeRootDwords);
            return false;
        }

        auto arrDesc = RHITextureDesc::Texture2DArray(1u, 1u, 1u, 1u, RHITextureFormat::RGBA8_UNORM, "TerrainFallbackArr");
        arrDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
        if (!m_FallbackFloatArrayTex.Init(arrDesc)) return false;
        const uint8_t zeroRgba[4]{ 128u, 128u, 128u, 255u };
        (void)m_FallbackFloatArrayTex.UploadRegion2D(0u, 0u, 0u, 1u, 1u, zeroRgba, 4u, 4u);

        auto rgDesc = RHITextureDesc::StorageTexture2D(1u, 1u, RHITextureFormat::RGBA16_FLOAT, "TerrainFallbackStorageF16");
        rgDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage | RHITextureUsage::CopyDest;
        if (!m_FallbackRG16FTex.Init(rgDesc)) return false;
        const uint64_t zero64 = 0ull;
        (void)m_FallbackRG16FTex.UploadRegion2D(0u, 0u, 0u, 1u, 1u, &zero64, 8u, 8u);

        auto recvDesc = RHITextureDesc::StorageTexture2D(1u, 1u, RHITextureFormat::RGBA16_FLOAT, "TerrainFallbackRecvF16");
        recvDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage | RHITextureUsage::CopyDest;
        if (!m_FallbackRecvF16Tex.Init(recvDesc)) return false;
        (void)m_FallbackRecvF16Tex.UploadRegion2D(0u, 0u, 0u, 1u, 1u, &zero64, 8u, 8u);

        auto uSrvDesc = RHITextureDesc::StorageTexture2D(1u, 1u, RHITextureFormat::R32_UINT, "TerrainFallbackSrvUInt");
        uSrvDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
        if (!m_FallbackUIntSRVTex.Init(uSrvDesc)) return false;
        const uint32_t zero32 = 0u;
        (void)m_FallbackUIntSRVTex.UploadRegion2D(0u, 0u, 0u, 1u, 1u, &zero32, 4u, 4u);

        auto uDesc = RHITextureDesc::StorageTexture2D(1u, 1u, RHITextureFormat::R32_UINT, "TerrainFallbackStorageUInt");
        uDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage | RHITextureUsage::CopyDest;
        if (!m_FallbackUIntTex.Init(uDesc)) return false;
        (void)m_FallbackUIntTex.UploadRegion2D(0u, 0u, 0u, 1u, 1u, &zero32, 4u, 4u);

        return true;
    }

    nri::Pipeline* TerrainHeightfieldPass::GetOrCreateGraphicsPipeline(
        bool visMode, nri::Format colorFmt, nri::Format depthFmt, uint8_t samples, bool reverseWinding) {
        const uint64_t epoch = RHIDevice::Get().GetEpoch();
        if (epoch != m_PipelineCacheEpoch) {
            m_GfxPipelines.clear();
            m_PipelineCacheEpoch = epoch;
        }
        const uint64_t key =
            (visMode ? (1ull << 62u) : 0ull) |
            (reverseWinding ? (1ull << 61u) : 0ull) |
            ((static_cast<uint64_t>(colorFmt) & 0xFFFFull) << 16u) |
            ((static_cast<uint64_t>(depthFmt) & 0xFFull) << 8u) |
            static_cast<uint64_t>(samples & 0x1Fu);
        if (const auto it = m_GfxPipelines.find(key); it != m_GfxPipelines.end()) {
            return it->second;
        }

        RHIGraphicsPipelineDesc gfx{};
        gfx.Layout = &m_GfxLayout;
        gfx.Shaders = { m_VS, visMode ? m_PSVis : m_PSForward };
        gfx.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfx.Rasterizer.CullMode = nri::CullMode::NONE;
        gfx.Rasterizer.FrontCounterClockwise = reverseWinding
            ? !DepthClipContract::FrontCounterClockwise
            : DepthClipContract::FrontCounterClockwise;
        gfx.DepthStencil.DepthTestEnable = true;
        gfx.DepthStencil.DepthWriteEnable = true;
        gfx.DepthStencil.DepthCompareOp = nri::CompareOp::GREATER_EQUAL;
        gfx.DepthStencil.DepthStencilFormat = depthFmt;
        gfx.SampleCount = samples;
        gfx.VertexInput = VertexLayoutContract::GetCanonicalVertexInputDesc();
        gfx.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        gfx.ColorAttachmentFormats = { colorFmt };

        nri::Pipeline* pso = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
        if (pso) {
            m_GfxPipelines[key] = pso;
        }
        return pso;
    }

    bool TerrainHeightfieldPass::BindSpace1Textures(RHIDescriptorPool& pool, nri::DescriptorSet* set, const RenderTerrainClipmap& tc) {
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        auto* defF16 = &m_FallbackRG16FTex;
        auto* defArr = &m_FallbackFloatArrayTex;
        if (!blackTex || !defF16->IsValid() || !defArr->IsValid()) return false;

        nri::Descriptor* hmSrv = (tc.HeightmapAtlasTex && tc.HeightmapAtlasTex->IsValid() && tc.HeightmapAtlasTex->GetSRV())
            ? tc.HeightmapAtlasTex->GetSRV() : blackTex->GetSRV();
        nri::Descriptor* holeSrv = (tc.HoleMaskTex && tc.HoleMaskTex->IsValid() && tc.HoleMaskTex->GetSRV())
            ? tc.HoleMaskTex->GetSRV() : blackTex->GetSRV();
        nri::Descriptor* defSrv = (m_Frame && m_Frame->HasDeformGrid && m_Frame->DeformGridTex && m_Frame->DeformGridTex->IsValid())
            ? m_Frame->DeformGridTex->GetSRV() : defF16->GetSRV();
        nri::Descriptor* sp0Srv = (tc.Splat0AtlasTex && tc.Splat0AtlasTex->IsValid() && tc.Splat0AtlasTex->GetSRV())
            ? tc.Splat0AtlasTex->GetSRV() : blackTex->GetSRV();
        nri::Descriptor* sp1Srv = (tc.Splat1AtlasTex && tc.Splat1AtlasTex->IsValid() && tc.Splat1AtlasTex->GetSRV())
            ? tc.Splat1AtlasTex->GetSRV() : blackTex->GetSRV();
        nri::Descriptor* albArr = (tc.AlbedoArrayTex && tc.AlbedoArrayTex->IsValid() && tc.AlbedoArrayTex->GetSRV())
            ? tc.AlbedoArrayTex->GetSRV() : defArr->GetSRV();
        nri::Descriptor* nrmArr = (tc.NormalArrayTex && tc.NormalArrayTex->IsValid() && tc.NormalArrayTex->GetSRV())
            ? tc.NormalArrayTex->GetSRV() : defArr->GetSRV();
        nri::Descriptor* ormArr = (tc.ORMArrayTex && tc.ORMArrayTex->IsValid() && tc.ORMArrayTex->GetSRV())
            ? tc.ORMArrayTex->GetSRV() : defArr->GetSRV();

        const std::array<nri::Descriptor*, 8> srvs{
            hmSrv, holeSrv, defSrv, sp0Srv, sp1Srv, albArr, nrmArr, ormArr
        };
        return pool.UpdateTextureRange(set, 0u, 0u, srvs);
    }

    bool TerrainHeightfieldPass::DeclareSpace1Reads(RenderGraph& graph, const char* passName, const RenderTerrainClipmap& tc) {
        auto* blackTex = RHIMaterial::GetDefaultBlackTexture().get();
        if (!blackTex || !m_FallbackRG16FTex.IsValid() || !m_FallbackFloatArrayTex.IsValid()) return false;
        auto declareSrv = [&](const RHI::RHITexture* tex, const RHI::RHITexture* fallback) {
            if (tex && tex->IsValid() && tex->GetSRV()) {
                (void)graph.DeclareRead(passName, tex->GetSRV());
            } else if (fallback && fallback->GetSRV()) {
                (void)graph.DeclareRead(passName, fallback->GetSRV());
            }
        };
        declareSrv(tc.HeightmapAtlasTex.get(), blackTex);
        declareSrv(tc.HoleMaskTex.get(), blackTex);
        declareSrv((m_Frame && m_Frame->HasDeformGrid) ? m_Frame->DeformGridTex : nullptr, &m_FallbackRG16FTex);
        declareSrv(tc.Splat0AtlasTex.get(), blackTex);
        declareSrv(tc.Splat1AtlasTex.get(), blackTex);
        declareSrv(tc.AlbedoArrayTex.get(), &m_FallbackFloatArrayTex);
        declareSrv(tc.NormalArrayTex.get(), &m_FallbackFloatArrayTex);
        declareSrv(tc.ORMArrayTex.get(), &m_FallbackFloatArrayTex);
        return true;
    }

    bool TerrainHeightfieldPass::PrepareDraws(const RenderPassContext& context) {
        m_PreparedDraws.clear();
        m_ConstantScratch.clear();
        m_PreparedCB = nullptr;

        if (!m_Frame.has_value() || !m_Frame->Enabled || !context.World || !context.View || !context.Camera) {
            return false;
        }
        const auto& world = *context.World;
        if (world.TerrainClipmaps.empty()) {
            return false;
        }
        const auto& f = *m_Frame;
        const auto& viewIn = context.View->GetInput();
        const glm::vec3 camRel = world.HasViewOrigin
            ? context.Camera->MakeRelativeToOrigin(world.ViewOriginD).GetPosition()
            : context.Camera->GetPosition();
        const glm::mat4 invVP = glm::inverse(f.ViewProjZO);
        const glm::vec3 prevOriginShift = world.HasPrevViewOrigin
            ? glm::vec3(world.ViewOriginD - world.PrevViewOriginD)
            : glm::vec3(0.0f);

        const glm::vec3 sunDir = (world.DirectionalLight && glm::dot(world.DirectionalLight->Direction, world.DirectionalLight->Direction) > 1e-12f)
            ? glm::normalize(world.DirectionalLight->Direction)
            : glm::vec3(0.45f, 1.0f, 0.65f);
        const float sunInt = world.DirectionalLight ? std::max(0.0f, world.DirectionalLight->Intensity) : 1.0f;
        const glm::vec3 sunCol = world.DirectionalLight ? world.DirectionalLight->Color : glm::vec3(1.0f);
        const float ambInt = world.DirectionalLight ? world.DirectionalLight->AmbientIntensity : 0.25f;

        uint32_t slotIdx = 0u;
        for (const auto& tc : world.TerrainClipmaps) {
            if ((tc.Flags & RenderTerrainClipmapFlagVisible) == 0u || !tc.HeightmapAtlasTex || !tc.HeightmapAtlasTex->IsValid()) {
                continue;
            }
            if (slotIdx >= 4u) break;

            std::vector<ClipmapRingInstance> rings;
            m_RingMesh.BuildRingInstances(tc, *context.View, rings);
            if (rings.empty()) continue;

            uint32_t shaderFlags = 0u;
            if (tc.HeightmapAtlasTex->GetFormat() == RHITextureFormat::R32_FLOAT) shaderFlags |= (1u << 0u);
            if (tc.HoleMaskTex && tc.HoleMaskTex->IsValid()) shaderFlags |= (1u << 1u);
            if (f.HasDeformGrid && f.DeformGridTex && f.DeformGridTex->IsValid()) shaderFlags |= (1u << 2u);
            if (tc.Splat0AtlasTex && tc.Splat0AtlasTex->IsValid()) shaderFlags |= (1u << 3u);
            if (tc.AlbedoArrayTex && tc.AlbedoArrayTex->IsValid()) shaderFlags |= (1u << 4u);
            if (tc.NormalArrayTex && tc.NormalArrayTex->IsValid()) shaderFlags |= (1u << 5u);
            if (tc.ORMArrayTex && tc.ORMArrayTex->IsValid()) shaderFlags |= (1u << 6u);
            if (tc.Splat1AtlasTex && tc.Splat1AtlasTex->IsValid()) shaderFlags |= (1u << 7u);
            if (f.HasWaterWetness && f.WetnessBandHeight > 0.001f) shaderFlags |= (1u << 8u);

            const float spanX = std::max(1.0f, tc.BoundsMax.x - tc.BoundsMin.x);
            const float spanZ = std::max(1.0f, tc.BoundsMax.z - tc.BoundsMin.z);
            const uint32_t atlasW = std::max(1u, tc.AtlasTexWidth);
            const uint32_t atlasH = std::max(1u, tc.AtlasTexHeight);
            const double wrapPeriodD = 400.0;
            const double originWrapX = world.HasViewOrigin
                ? (world.ViewOriginD.x - std::floor(world.ViewOriginD.x / wrapPeriodD) * wrapPeriodD)
                : 0.0;
            const double originWrapZ = world.HasViewOrigin
                ? (world.ViewOriginD.z - std::floor(world.ViewOriginD.z / wrapPeriodD) * wrapPeriodD)
                : 0.0;

            RHITerrainClipmapConstants c{};
            c.ViewProj = f.ViewProjZO;
            c.PrevViewProj = f.PrevUnjitteredViewProjZO;
            c.UnjitteredViewProj = f.UnjitteredViewProjZO;
            c.PrevUnjitteredViewProj = f.PrevUnjitteredViewProjZO;
            c.InvViewProj = invVP;
            c.AtlasOriginAndInvSpanXZ = glm::vec4(tc.Position.x, tc.Position.z, 1.0f / spanX, 1.0f / spanZ);
            c.AtlasSpanAndTexelXZ = glm::vec4(spanX, spanZ, 1.0f / static_cast<float>(atlasW), 1.0f / static_cast<float>(atlasH));
            c.HeightAndSpacing = glm::vec4(tc.Position.y, tc.MinHeightMeters, tc.MaxHeightMeters, std::max(0.0625f, tc.SpacingMeters));
            c.DeformOriginAndInvSpan = f.HasDeformGrid
                ? glm::vec4(f.DeformOriginRelXZ.x, f.DeformOriginRelXZ.y, 1.0f / std::max(8.0f, f.DeformSpanMeters),
                            (f.DeformGridTex && f.DeformGridTex->GetWidth() > 0u) ? (1.0f / static_cast<float>(f.DeformGridTex->GetWidth())) : (1.0f / 1024.0f))
                : glm::vec4(0.0f);
            c.CameraPosAndBaseCell = glm::vec4(camRel, std::max(0.125f, tc.BaseCellMeters));
            c.SunDirAndIntensity = glm::vec4(sunDir, sunInt);
            c.SunColorAndAmbient = glm::vec4(sunCol, ambInt);
            c.GeomorphAndScreen = glm::vec4(0.68f, 0.96f, 4.0f, static_cast<float>(std::max(1u, f.Width)));
            c.FlagsAndCounts = glm::uvec4(shaderFlags, tc.ClipmapRings, std::max(1u, tc.LayerCount), f.DebugViewMode);
            c.ViewportSize = glm::vec4(
                static_cast<float>(std::max(1u, f.Width)),
                static_cast<float>(std::max(1u, f.Height)),
                1.0f / static_cast<float>(std::max(1u, f.Width)),
                1.0f / static_cast<float>(std::max(1u, f.Height)));
            c.PrevOriginShiftAndWaterY = glm::vec4(prevOriginShift, f.WetnessWaterY);
            c.WetnessAndMeta = glm::vec4(
                f.HasWaterWetness ? f.WetnessBandHeight : 0.0f,
                static_cast<float>(tc.ContentRevision & 0xFFFFu),
                static_cast<float>(slotIdx),
                f.WriteReceiverOutputs ? 1.0f : 0.0f);
            c.LayerTiling0 = glm::vec4(tc.LayerTiling[0], tc.LayerTiling[1], tc.LayerTiling[2], tc.LayerTiling[3]);
            c.LayerTiling1 = glm::vec4(tc.LayerTiling[4], tc.LayerTiling[5], tc.LayerTiling[6], tc.LayerTiling[7]);
            c.MaterialParams = glm::vec4(tc.POMHeightScale, 80.0f, 240.0f, f.SceneTimeSeconds);
            c.LWCOriginWrap = glm::vec4(static_cast<float>(originWrapX), static_cast<float>(originWrapZ), f.StagingRingUtilization, 0.0f);

            PreparedClipmapDraw draw{};
            draw.SourceClipmap = &tc;
            draw.Rings = std::move(rings);
            draw.ConstantByteOffset = slotIdx * static_cast<uint32_t>(sizeof(RHITerrainClipmapConstants));
            draw.SlotIndex = slotIdx;
            m_PreparedDraws.push_back(std::move(draw));
            m_ConstantScratch.push_back(c);
            ++slotIdx;
        }

        if (m_PreparedDraws.empty()) return false;
        const uint64_t uploadBytes = static_cast<uint64_t>(m_ConstantScratch.size()) * sizeof(RHITerrainClipmapConstants);
        m_PreparedCB = m_ConstantRing.AcquireIdle(uploadBytes);
        if (!m_PreparedCB || !m_PreparedCB->IsValid() || !m_PreparedCB->UpdateData(m_ConstantScratch.data(), uploadBytes)) {
            m_PreparedDraws.clear();
            m_PreparedCB = nullptr;
            return false;
        }
        (void)viewIn;
        return true;
    }

    bool TerrainHeightfieldPass::RecordGraphicsDraws(RHICommandBuffer& cmd, nri::Pipeline* pso, PassRecorder& recorder, const RenderPassContext& context) {
        if (!pso || m_PreparedDraws.empty() || !m_PreparedCB || !m_PreparedCB->GetCBV() || !m_RingMesh.GetMeshView()) {
            return false;
        }
        if (!m_GfxDescRing.EnsureIdleSlot(false)) return false;
        auto* pool = m_GfxDescRing.GetActivePool();
        if (!pool) return false;
        for (const auto& draw : m_PreparedDraws) {
            auto* set = m_GfxDescRing.GetActiveSet(draw.SlotIndex);
            if (!set || !draw.SourceClipmap || !BindSpace1Textures(*pool, set, *draw.SourceClipmap)) {
                return false;
            }
        }

        const auto& f = *m_Frame;
        const ViewPixelRect vpRect = (f.ViewportPixelRect.Width > 0u && f.ViewportPixelRect.Height > 0u)
            ? f.ViewportPixelRect : ViewPixelRect{ 0u, 0u, std::max(1u, f.Width), std::max(1u, f.Height) };
        cmd.SetViewport({ static_cast<float>(vpRect.X), static_cast<float>(vpRect.Y),
                          static_cast<float>(vpRect.Width), static_cast<float>(vpRect.Height), 0.0f, 1.0f });
        cmd.SetScissor({ static_cast<int16_t>(vpRect.X), static_cast<int16_t>(vpRect.Y),
                         static_cast<nri::Dim_t>(vpRect.Width), static_cast<nri::Dim_t>(vpRect.Height) });
        cmd.SetPipeline(pso);
        cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_GfxLayout);
        pool->Bind(cmd.GetNative());

        const auto* meshView = m_RingMesh.GetMeshView();
        cmd.KeepAlive(m_PreparedCB->AcquireLease());
        cmd.KeepAlive(pool->AcquireLease());
        meshView->Bind(cmd);

        for (const auto& draw : m_PreparedDraws) {
            auto* set = m_GfxDescRing.GetActiveSet(draw.SlotIndex);
            if (!recorder.BindDescriptor(0u, set, nri::BindPoint::GRAPHICS)) return false;
            cmd.SetRootDescriptor(0u, m_PreparedCB->GetCBV(), draw.ConstantByteOffset, nri::BindPoint::GRAPHICS);

            for (const auto& ring : draw.Rings) {
                TerrainRingPushData push{};
                push.RingOriginRelXZ = ring.RingOriginRelXZ;
                push.RingCellMeters = ring.RingCellMeters;
                push.RingExtentMeters = ring.RingExtentMeters;
                push.InnerHoleExtentMeters = ring.InnerHoleExtentMeters;
                push.RingIndex = ring.RingIndex;
                push.GeomorphStartMeters = ring.GeomorphStartMeters;
                push.GeomorphEndMeters = ring.GeomorphEndMeters;
                cmd.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::GRAPHICS);
                cmd.DrawIndexed(ring.IndexCount, 1u, ring.FirstIndex, 0, 0);
                if (f.DrawCallCount) ++(*f.DrawCallCount);
            }
        }
        (void)context;
        return true;
    }

    // ---------- VisRasterStagePass ("TerrainHeightfieldVis") ----------
    RenderPassResult TerrainHeightfieldPass::VisRasterStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->IsInitialized() || !m_Owner->m_Frame.has_value() ||
            !m_Owner->m_Frame->Enabled || !m_Owner->m_Frame->UseVisibilityBuffer ||
            !m_Owner->m_Frame->VisTargetRTV || !m_Owner->m_Frame->SceneDepthDSV) {
            return { RenderPassStatus::Disabled, "TerrainHeightfieldVis: disabled" };
        }
        if (!m_Owner->m_HasActiveVisibleClipmap && context.World) {
            for (const auto& tc : context.World->TerrainClipmaps) {
                if ((tc.Flags & RenderTerrainClipmapFlagVisible) != 0u &&
                    tc.HeightmapAtlasTex && tc.HeightmapAtlasTex->IsValid()) {
                    m_Owner->m_HasActiveVisibleClipmap = true;
                    break;
                }
            }
        }
        if (!m_Owner->m_HasActiveVisibleClipmap) {
            return { RenderPassStatus::Disabled, "TerrainHeightfieldVis: no visible clipmaps" };
        }
        return {};
    }

    void TerrainHeightfieldPass::VisRasterStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled ||
            !m_Owner->m_Frame->UseVisibilityBuffer || !m_Owner->m_HasActiveVisibleClipmap) {
            return;
        }
        const auto& f = *m_Owner->m_Frame;
        std::vector<RenderGraph::Use> uses{
            { f.VisBufferTarget, RHIResourceLayout::ColorAttachment, RenderGraph::Access::ReadWrite, RenderGraph::Load::Load },
            { f.SceneDepth, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::ReadWrite, RenderGraph::Load::Load }
        };
        if (f.HasDeformGrid && f.DeformGridRes != UINT32_MAX) {
            uses.push_back({ f.DeformGridRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read });
        }
        graph.AddPass(GetName(), std::move(uses), f.VisAfterPasses);
    }

    RenderPassResult TerrainHeightfieldPass::VisRasterStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !context.Graph || !m_Owner->m_Frame.has_value()) return RenderPassResult::Failed("TerrainHeightfieldVis: invalid");
        m_Recorder.Reset(&context);
        if (m_Owner->m_PreparedDraws.empty() && !m_Owner->PrepareDraws(context)) {
            return { RenderPassStatus::Disabled, "TerrainHeightfieldVis: no active terrain clipmap" };
        }
        const auto& f = *m_Owner->m_Frame;
        if (!m_Owner->GetOrCreateGraphicsPipeline(true, f.VisFormat, f.DepthFormat, f.SampleCount, f.ReverseWinding)) {
            return RenderPassResult::Failed("TerrainHeightfieldVis: failed creating Vis PSO");
        }
        (void)context.Graph->DeclareRead(GetName(), m_Owner->m_PreparedCB->GetCBV());
        (void)context.Graph->DeclareBuffer(GetName(), m_Owner->m_RingMesh.GetMeshView()->AcquireVertexLease(), RHIAccess::VertexBuffer);
        (void)context.Graph->DeclareBuffer(GetName(), m_Owner->m_RingMesh.GetMeshView()->AcquireIndexLease(), RHIAccess::IndexBuffer);
        for (const auto& draw : m_Owner->m_PreparedDraws) {
            if (draw.SourceClipmap) {
                (void)m_Owner->DeclareSpace1Reads(*context.Graph, GetName(), *draw.SourceClipmap);
            }
        }
        return {};
    }

    RenderPassResult TerrainHeightfieldPass::VisRasterStagePass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Owner || !m_Owner->m_Frame.has_value()) return RenderPassResult::Failed("TerrainHeightfieldVis: missing inputs");
        m_Recorder.SetContext(&context);
        if (m_Owner->m_PreparedDraws.empty()) return {};
        const auto& f = *m_Owner->m_Frame;
        nri::Pipeline* pso = m_Owner->GetOrCreateGraphicsPipeline(true, f.VisFormat, f.DepthFormat, f.SampleCount, f.ReverseWinding);
        if (!pso || !m_Recorder.BeginPass(GetName())) return RenderPassResult::Failed("TerrainHeightfieldVis: BeginPass failed");

        nri::AttachmentDesc colorAtt{};
        colorAtt.descriptor = f.VisTargetRTV;
        colorAtt.loadOp = nri::LoadOp::LOAD;
        colorAtt.storeOp = nri::StoreOp::STORE;
        nri::AttachmentDesc depthAtt{};
        depthAtt.descriptor = f.SceneDepthDSV;
        depthAtt.loadOp = nri::LoadOp::LOAD;
        depthAtt.storeOp = nri::StoreOp::STORE;
        nri::RenderingDesc rd{};
        rd.colors = &colorAtt;
        rd.colorNum = 1u;
        rd.depth = depthAtt;
        m_Recorder.BeginRendering(rd);
        const bool ok = m_Owner->RecordGraphicsDraws(m_Recorder.Commands(), pso, m_Recorder, context);
        m_Recorder.EndRendering();
        return ok ? RenderPassResult{} : RenderPassResult::Failed("TerrainHeightfieldVis: RecordGraphicsDraws failed");
    }

    void TerrainHeightfieldPass::VisRasterStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
    }

    // ---------- MatEvalStagePass ("TerrainMaterialEvaluate") ----------
    RenderPassResult TerrainHeightfieldPass::MatEvalStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->IsInitialized() || !m_Owner->m_Frame.has_value() ||
            !m_Owner->m_Frame->Enabled || !m_Owner->m_Frame->UseVisibilityBuffer) {
            return { RenderPassStatus::Disabled, "TerrainMaterialEvaluate: disabled" };
        }
        if (!m_Owner->m_HasActiveVisibleClipmap && context.World) {
            for (const auto& tc : context.World->TerrainClipmaps) {
                if ((tc.Flags & RenderTerrainClipmapFlagVisible) != 0u &&
                    tc.HeightmapAtlasTex && tc.HeightmapAtlasTex->IsValid()) {
                    m_Owner->m_HasActiveVisibleClipmap = true;
                    break;
                }
            }
        }
        if (!m_Owner->m_HasActiveVisibleClipmap) {
            return { RenderPassStatus::Disabled, "TerrainMaterialEvaluate: no visible clipmaps" };
        }
        return {};
    }

    void TerrainHeightfieldPass::MatEvalStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled ||
            !m_Owner->m_Frame->UseVisibilityBuffer || !m_Owner->m_HasActiveVisibleClipmap) {
            return;
        }
        const auto& f = *m_Owner->m_Frame;
        std::vector<RenderGraph::Use> uses = {
            { f.VisBufferTarget, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read },
            { f.SceneDepth, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read },
            { f.GBufferRes[0], RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite },
            { f.GBufferRes[1], RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite },
            { f.GBufferRes[2], RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite },
            { f.GBufferRes[3], RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite }
        };
        if (f.WriteReceiverOutputs) {
            uses.push_back({ f.ReceiverNormal, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite });
            uses.push_back({ f.ReceiverMaterial, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite });
            uses.push_back({ f.ReceiverMotionValidity, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite });
            uses.push_back({ f.CurrCorrespondence, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite });
            if (f.HasPrevCorrespondence && f.PrevCorrespondence != UINT32_MAX) {
                uses.push_back({ f.PrevCorrespondence, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read });
            } else if (m_Owner->m_FallbackUIntSRVTex.IsValid()) {
                const auto fbSrv = graph.Import("TerrainMatEvalFallbackPrevCorr", m_Owner->m_FallbackUIntSRVTex.GetNative(), true);
                uses.push_back({ fbSrv, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read });
            }
        } else {
            if (m_Owner->m_FallbackRecvF16Tex.IsValid()) {
                const auto fbF16 = graph.Import("TerrainMatEvalFallbackRecvF16", m_Owner->m_FallbackRecvF16Tex.GetNative(), true);
                uses.push_back({ fbF16, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write });
            }
            if (m_Owner->m_FallbackUIntTex.IsValid()) {
                const auto fbUInt = graph.Import("TerrainMatEvalFallbackUIntUAV", m_Owner->m_FallbackUIntTex.GetNative(), true);
                uses.push_back({ fbUInt, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write });
            }
            if (m_Owner->m_FallbackUIntSRVTex.IsValid()) {
                const auto fbSrv = graph.Import("TerrainMatEvalFallbackPrevCorr", m_Owner->m_FallbackUIntSRVTex.GetNative(), true);
                uses.push_back({ fbSrv, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read });
            }
        }
        if (f.HasDeformGrid && f.DeformGridRes != UINT32_MAX) {
            uses.push_back({ f.DeformGridRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read });
        }
        graph.AddPass(GetName(), std::move(uses), { "VisMaterialEvaluate" });
    }

    RenderPassResult TerrainHeightfieldPass::MatEvalStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !context.Graph || !m_Owner->m_Frame.has_value()) {
            return RenderPassResult::Failed("TerrainMaterialEvaluate: invalid");
        }
        m_Recorder.Reset(&context);
        if (m_Owner->m_PreparedDraws.empty() && !m_Owner->PrepareDraws(context)) {
            return { RenderPassStatus::Disabled, "TerrainMaterialEvaluate: no active terrain clipmap" };
        }
        if (!m_Owner->m_PreparedCB || m_Owner->m_PreparedDraws.empty()) {
            return RenderPassResult::Failed("TerrainMaterialEvaluate: missing CB or draws");
        }
        (void)context.Graph->DeclareRead(GetName(), m_Owner->m_PreparedCB->GetCBV());
        if (m_Owner->m_PreparedDraws[0].SourceClipmap) {
            (void)m_Owner->DeclareSpace1Reads(*context.Graph, GetName(), *m_Owner->m_PreparedDraws[0].SourceClipmap);
        }
        return {};
    }

    RenderPassResult TerrainHeightfieldPass::MatEvalStagePass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Owner || !m_Owner->m_Frame.has_value() || m_Owner->m_PreparedDraws.empty()) return {};
        const auto& f = *m_Owner->m_Frame;
        if (!f.VisBufferWrapper || !f.SceneDepthWrapper || !f.GBufferTex[0] || !f.GBufferTex[1] || !f.GBufferTex[2] || !f.GBufferTex[3]) {
            return RenderPassResult::Failed("TerrainMaterialEvaluate: missing GBuffer/Vis targets");
        }
        if (!m_Owner->m_MatEvalPSO || !m_Owner->m_ComputeDescRing.EnsureIdleSlot(false)) {
            return RenderPassResult::Failed("TerrainMaterialEvaluate: descriptor ring busy or missing PSO");
        }
        auto* pool = m_Owner->m_ComputeDescRing.GetActivePool();
        auto* s1Set = m_Owner->m_ComputeDescRing.GetActiveSet(0u);
        auto* s2Set = m_Owner->m_ComputeDescRing.GetActiveSet(1u);
        const auto* tc = m_Owner->m_PreparedDraws[0].SourceClipmap;
        if (!pool || !s1Set || !s2Set || !tc || !m_Owner->BindSpace1Textures(*pool, s1Set, *tc)) {
            return RenderPassResult::Failed("TerrainMaterialEvaluate: failed binding space1");
        }

        nri::Descriptor* prevCorrSrv = (f.HasPrevCorrespondence && f.PrevCorrTex && f.PrevCorrTex->IsValid() && f.PrevCorrTex->GetSRV())
            ? f.PrevCorrTex->GetSRV() : m_Owner->m_FallbackUIntSRVTex.GetSRV();
        const std::array<nri::Descriptor*, 3> s2Srvs{
            f.VisBufferWrapper->GetSRV(),
            f.SceneDepthWrapper->GetSRV(),
            prevCorrSrv
        };
        auto* f16FallbackUav = m_Owner->m_FallbackRecvF16Tex.GetUAV();
        auto* uFallbackUav = m_Owner->m_FallbackUIntTex.GetUAV();
        const std::array<nri::Descriptor*, 8> s2Uavs{
            f.GBufferTex[0]->GetUAV(),
            f.GBufferTex[1]->GetUAV(),
            f.GBufferTex[2]->GetUAV(),
            f.GBufferTex[3]->GetUAV(),
            (f.WriteReceiverOutputs && f.ReceiverNormalTex) ? f.ReceiverNormalTex->GetUAV() : f16FallbackUav,
            (f.WriteReceiverOutputs && f.ReceiverMaterialTex) ? f.ReceiverMaterialTex->GetUAV() : f16FallbackUav,
            (f.WriteReceiverOutputs && f.ReceiverMotionTex) ? f.ReceiverMotionTex->GetUAV() : f16FallbackUav,
            (f.WriteReceiverOutputs && f.CurrCorrTex) ? f.CurrCorrTex->GetUAV() : uFallbackUav
        };
        if (!pool->UpdateTextureRange(s2Set, 0u, 0u, s2Srvs) ||
            !pool->UpdateTextureRange(s2Set, 1u, 0u, s2Uavs)) {
            return RenderPassResult::Failed("TerrainMaterialEvaluate: failed updating space2");
        }

        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) return RenderPassResult::Failed("TerrainMaterialEvaluate: BeginPass failed");

        auto& cmd = m_Recorder.Commands();
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner->m_ComputeLayout);
        pool->Bind(cmd.GetNative());
        cmd.KeepAlive(m_Owner->m_PreparedCB->AcquireLease());
        cmd.KeepAlive(pool->AcquireLease());
        if (!m_Recorder.BindDescriptor(0u, s1Set, nri::BindPoint::COMPUTE) ||
            !m_Recorder.BindDescriptor(1u, s2Set, nri::BindPoint::COMPUTE)) {
            return RenderPassResult::Failed("TerrainMaterialEvaluate: failed binding descriptor sets");
        }
        cmd.SetRootDescriptor(0u, m_Owner->m_PreparedCB->GetCBV(), m_Owner->m_PreparedDraws[0].ConstantByteOffset, nri::BindPoint::COMPUTE);
        cmd.SetPipeline(m_Owner->m_MatEvalPSO);

        const uint32_t gx = (std::max(1u, f.Width) + 7u) / 8u;
        const uint32_t gy = (std::max(1u, f.Height) + 7u) / 8u;
        cmd.Dispatch(gx, gy, 1u);
        if (f.DispatchCount) ++(*f.DispatchCount);
        return {};
    }

    void TerrainHeightfieldPass::MatEvalStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

    // ---------- ForwardStagePass ("TerrainForwardOpaque") ----------
    RenderPassResult TerrainHeightfieldPass::ForwardStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->IsInitialized() || !m_Owner->m_Frame.has_value() ||
            !m_Owner->m_Frame->Enabled || m_Owner->m_Frame->UseVisibilityBuffer ||
            !m_Owner->m_Frame->SceneTargetRTV || !m_Owner->m_Frame->SceneDepthDSV) {
            return { RenderPassStatus::Disabled, "TerrainForwardOpaque: disabled" };
        }
        if (!m_Owner->m_HasActiveVisibleClipmap && context.World) {
            for (const auto& tc : context.World->TerrainClipmaps) {
                if ((tc.Flags & RenderTerrainClipmapFlagVisible) != 0u &&
                    tc.HeightmapAtlasTex && tc.HeightmapAtlasTex->IsValid()) {
                    m_Owner->m_HasActiveVisibleClipmap = true;
                    break;
                }
            }
        }
        if (!m_Owner->m_HasActiveVisibleClipmap) {
            return { RenderPassStatus::Disabled, "TerrainForwardOpaque: no visible clipmaps" };
        }
        return {};
    }

    void TerrainHeightfieldPass::ForwardStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled ||
            m_Owner->m_Frame->UseVisibilityBuffer || !m_Owner->m_HasActiveVisibleClipmap) {
            return;
        }
        const auto& f = *m_Owner->m_Frame;
        std::vector<RenderGraph::Use> uses{
            { f.SceneColor, RHIResourceLayout::ColorAttachment, RenderGraph::Access::ReadWrite, RenderGraph::Load::Load },
            { f.SceneDepth, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::ReadWrite, RenderGraph::Load::Load }
        };
        if (f.HasDeformGrid && f.DeformGridRes != UINT32_MAX) {
            uses.push_back({ f.DeformGridRes, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read });
        }
        graph.AddPass(GetName(), std::move(uses), f.ForwardAfterPasses);
    }

    RenderPassResult TerrainHeightfieldPass::ForwardStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !context.Graph || !m_Owner->m_Frame.has_value()) return RenderPassResult::Failed("TerrainForwardOpaque: invalid");
        m_Recorder.Reset(&context);
        if (m_Owner->m_PreparedDraws.empty() && !m_Owner->PrepareDraws(context)) {
            return { RenderPassStatus::Disabled, "TerrainForwardOpaque: no active terrain clipmap" };
        }
        const auto& f = *m_Owner->m_Frame;
        if (!m_Owner->GetOrCreateGraphicsPipeline(false, f.ColorFormat, f.DepthFormat, f.SampleCount, f.ReverseWinding)) {
            return RenderPassResult::Failed("TerrainForwardOpaque: failed creating Forward PSO");
        }
        (void)context.Graph->DeclareRead(GetName(), m_Owner->m_PreparedCB->GetCBV());
        (void)context.Graph->DeclareBuffer(GetName(), m_Owner->m_RingMesh.GetMeshView()->AcquireVertexLease(), RHIAccess::VertexBuffer);
        (void)context.Graph->DeclareBuffer(GetName(), m_Owner->m_RingMesh.GetMeshView()->AcquireIndexLease(), RHIAccess::IndexBuffer);
        for (const auto& draw : m_Owner->m_PreparedDraws) {
            if (draw.SourceClipmap) {
                (void)m_Owner->DeclareSpace1Reads(*context.Graph, GetName(), *draw.SourceClipmap);
            }
        }
        return {};
    }

    RenderPassResult TerrainHeightfieldPass::ForwardStagePass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Owner || !m_Owner->m_Frame.has_value()) return RenderPassResult::Failed("TerrainForwardOpaque: missing inputs");
        m_Recorder.SetContext(&context);
        if (m_Owner->m_PreparedDraws.empty()) return {};
        const auto& f = *m_Owner->m_Frame;
        nri::Pipeline* pso = m_Owner->GetOrCreateGraphicsPipeline(false, f.ColorFormat, f.DepthFormat, f.SampleCount, f.ReverseWinding);
        if (!pso || !m_Recorder.BeginPass(GetName())) return RenderPassResult::Failed("TerrainForwardOpaque: BeginPass failed");

        nri::AttachmentDesc colorAtt{};
        colorAtt.descriptor = f.SceneTargetRTV;
        colorAtt.loadOp = nri::LoadOp::LOAD;
        colorAtt.storeOp = nri::StoreOp::STORE;
        nri::AttachmentDesc depthAtt{};
        depthAtt.descriptor = f.SceneDepthDSV;
        depthAtt.loadOp = nri::LoadOp::LOAD;
        depthAtt.storeOp = nri::StoreOp::STORE;
        nri::RenderingDesc rd{};
        rd.colors = &colorAtt;
        rd.colorNum = 1u;
        rd.depth = depthAtt;
        m_Recorder.BeginRendering(rd);
        const bool ok = m_Owner->RecordGraphicsDraws(m_Recorder.Commands(), pso, m_Recorder, context);
        m_Recorder.EndRendering();
        return ok ? RenderPassResult{} : RenderPassResult::Failed("TerrainForwardOpaque: RecordGraphicsDraws failed");
    }

    void TerrainHeightfieldPass::ForwardStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
    }

} // namespace Kite::Passes
