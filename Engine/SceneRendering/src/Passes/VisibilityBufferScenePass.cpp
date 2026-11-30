#include "VisibilityBufferScenePass.hpp"
#include "EnvironmentCoordinator.hpp"
#include "ForwardOpaquePass.hpp"
#include "ShadowPass.hpp"
#include <Axle/ClusterLightCuller.hpp>
#include <Axle/ViewContext.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIMaterial.hpp>

#include <algorithm>
#include <cmath>

namespace Axle::Passes {
    using namespace Axle::RHI;

    namespace {
        const char* kVisCompositeShaderHLSL = R"(
            Texture2D<float4> g_VisResolveTex : register(t0, space1);
            SamplerState      g_VisCompositeSampler : register(s0, space1);

            struct VSOut {
                float4 Position : SV_Position;
                float2 TexCoord : TEXCOORD0;
            };

            VSOut VSMain(uint vid : SV_VertexID) {
                float2 pos = float2((vid << 1) & 2, vid & 2);
                VSOut o;
                o.TexCoord = pos;
                o.Position = float4(pos.x * 2.0 - 1.0, 1.0 - pos.y * 2.0, 0.0, 1.0);
                return o;
            }

            float4 PSMain(VSOut i) : SV_Target0 {
                return g_VisResolveTex.SampleLevel(g_VisCompositeSampler, i.TexCoord, 0.0);
            }
        )";
    } // namespace

    VisibilityBufferScenePass::VisibilityBufferScenePass()
        : m_RasterStage(*this), m_ResolveStage(*this), m_CompositeStage(*this) {}

    VisibilityBufferScenePass::~VisibilityBufferScenePass() {
        Shutdown();
    }

    bool VisibilityBufferScenePass::Init() {
        Shutdown();
        auto& device = RHIDevice::Get();
        if (!device.CanCreateResources()) {
            return false;
        }
        m_DeviceEpoch = device.GetEpoch();
        if (!m_Pass.Init({ 3u, kVisBufferMaxDrawRecords, "SceneVisibilityBufferPass" })) {
            Shutdown();
            return false;
        }
        if (!InitCompositeResources()) {
            Shutdown();
            return false;
        }
        return true;
    }

    bool VisibilityBufferScenePass::InitCompositeResources() {
        auto& device = RHIDevice::Get();
        auto& compiler = RHIShaderCompiler::Get();
        if (!compiler.Init()) return false;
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

    void VisibilityBufferScenePass::Shutdown() {
        if (!m_FrameMaterialHandles.empty() && RHIBindlessRegistry::Get().IsInitialized()) {
            auto& reg = RHIBindlessRegistry::Get();
            for (const auto& h : m_FrameMaterialHandles) {
                reg.UnregisterMaterialRecord(h, {});
            }
        }
        m_FrameMaterialHandles.clear();
        m_ViewResources.clear();
        m_Binding.reset();
        m_ActiveViewRes = nullptr;
        m_PreparedRecords.clear();
        m_PreparedRasterItems.clear();
        m_PreparedSelectedClusters.clear();
        m_FramePrepared = false;
        m_UseMeshShaderForFrame = false;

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
        m_Pass.Shutdown();
    }

    bool VisibilityBufferScenePass::IsValid() const {
        return m_Pass.IsValid() && m_CompositeReady;
    }

    ViewVisibilityResources* VisibilityBufferScenePass::EnsureViewResources(uint64_t viewKey, uint32_t width, uint32_t height, uint64_t deviceEpoch) {
        if (width == 0u || height == 0u || deviceEpoch == 0ull) return nullptr;
        auto& res = m_ViewResources[viewKey];
        if (res.IsValidFor(width, height, deviceEpoch)) {
            return &res;
        }
        res = ViewVisibilityResources{};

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
            !res.Correspondence[1].Init(corD)) {
            res = ViewVisibilityResources{};
            return nullptr;
        }
        res.Width = width;
        res.Height = height;
        res.DeviceEpoch = deviceEpoch;
        res.CorrespondenceSlot = 0u;
        res.HasPrevCorrespondence = false;
        res.HasPrevViewProj = false;
        res.ActiveRouteEpoch = 0u;
        return &res;
    }

    void VisibilityBufferScenePass::ResetViewHistory(uint64_t viewKey) {
        auto it = m_ViewResources.find(viewKey);
        if (it != m_ViewResources.end()) {
            it->second.HasPrevCorrespondence = false;
            it->second.HasPrevViewProj = false;
        }
    }

    void VisibilityBufferScenePass::RetireView(uint64_t viewKey) {
        m_ViewResources.erase(viewKey);
    }

    void VisibilityBufferScenePass::SetFrameInputs(const VisibilityBufferSceneBinding& binding) {
        m_Binding = binding;
        m_FramePrepared = false;
        m_PreparedRecords.clear();
        m_PreparedRasterItems.clear();
        m_ActiveViewRes = nullptr;
        if (binding.Enabled) {
            auto it = m_ViewResources.find(binding.ViewKey);
            if (it != m_ViewResources.end()) {
                m_ActiveViewRes = &it->second;
            }
        }
    }

    void VisibilityBufferScenePass::ClearFrameInputs() {
        m_Binding.reset();
        m_FramePrepared = false;
    }

    // -------------------------------------------------------------------------
    // RasterStagePass ("VisBufferRaster")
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
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes) {
            return RenderPassResult::Failed("VisBufferRaster: missing active binding");
        }
        m_Recorder.Reset(&context);
        auto& b = *m_Owner->m_Binding;
        auto& fs = *b.FrameState;
        auto& viewRes = *m_Owner->m_ActiveViewRes;

        if (!fs.PrepareSceneQueues(*context.Graph)) {
            return RenderPassResult::Failed(fs.QueuesPrepareError.empty()
                ? "VisBufferRaster: PrepareSceneQueues failed" : fs.QueuesPrepareError);
        }
        if (!fs.GeometryArena || !fs.GeometryArena->IsValid() || !fs.InstanceSlice.Valid || !fs.InstanceSlice.Buffer) {
            return RenderPassResult::Failed("VisBufferRaster: UnifiedGeometryArena or GPUInstanceStreamSlice unavailable");
        }

        auto& device = RHIDevice::Get();
        auto& reg = RHIBindlessRegistry::Get();
        if (!reg.IsInitialized() || reg.GetMaterialHeapBuffer().GetHandle().Epoch != device.GetEpoch()) {
            if (!reg.InitWithDesc({})) {
                return RenderPassResult::Failed("VisBufferRaster: failed initializing RHIBindlessRegistry space9 tables");
            }
        }
        reg.ReclaimRetiredSlots();

        m_Owner->m_PreparedRecords.clear();
        m_Owner->m_PreparedRasterItems.clear();
        m_Owner->m_PreparedSelectedClusters.clear();
        m_Owner->m_FrameMaterialHandles.clear();
        m_Owner->m_UseMeshShaderForFrame = false;

        uint32_t eligibleCount = 0u;
        uint32_t fallbackCount = 0u;
        uint32_t skeletalCount = 0u;

        for (auto& item : fs.DrawList.OpaqueQueue) {
            const auto elig = ClassifyMaterialVisibilityEligibility(
                *b.EffectiveRoute, item.SurfaceType, item.IsSkinned,
                item.UseCustomShader, item.Surface.Evaluation == SurfaceEvaluation::MaterialGraph, false);
            if (elig != MaterialVisibilityEligibility::EligibleBuiltInOpaque) {
                if (elig == MaterialVisibilityEligibility::FallbackForwardSkeletal) {
                    ++skeletalCount;
                } else {
                    ++fallbackCount;
                }
                continue;
            }
            if (item.WorldMeshIndex >= fs.InstanceSlice.WorldMeshToInstanceIndex.size() ||
                item.WorldMeshIndex >= fs.InstanceSlice.WorldMeshArenaHandles.size() ||
                !item.Mesh || !item.Mesh->IsValid()) {
                ++fallbackCount;
                continue;
            }
            const uint32_t instIdx = fs.InstanceSlice.WorldMeshToInstanceIndex[item.WorldMeshIndex];
            const ArenaGeometryHandle& geo = fs.InstanceSlice.WorldMeshArenaHandles[item.WorldMeshIndex];
            if (instIdx == UINT32_MAX || !geo.Valid) {
                ++fallbackCount;
                continue;
            }

            uint32_t drawBaseIndex = geo.BaseIndex;
            uint32_t drawIndexCount = geo.IndexCount;
            int32_t drawBaseVertex = geo.BaseVertex;
            const auto& slices = item.Mesh->GetLODSlices();
            if (item.LODIndex < slices.size()) {
                drawBaseIndex = geo.BaseIndex + slices[item.LODIndex].IndexOffset;
                drawIndexCount = slices[item.LODIndex].IndexCount;
                drawBaseVertex = geo.BaseVertex + static_cast<int32_t>(slices[item.LODIndex].VertexOffset);
            }
            if (drawIndexCount == 0u) {
                ++fallbackCount;
                continue;
            }

            // Pack space9 GPUBindlessMaterialRecord matching ForwardPBR
            const uint32_t shadingMode = static_cast<uint32_t>(
                std::clamp(static_cast<int>(std::lround(item.PushConsts.Params.y)), 0, 6));
            uint32_t texFlags = 0u;
            const auto& surf = item.Surface;
            auto regSlot = [&](RHITextureSlot slot, uint32_t flagBit, uint32_t fallbackIdx) -> uint32_t {
                const size_t idx = static_cast<size_t>(slot);
                if ((surf.TextureFlags & (1u << idx)) != 0u &&
                    idx < surf.Textures.size() && surf.Textures[idx].Native && surf.Textures[idx].Native->IsValid()) {
                    const auto h = reg.RegisterTextureHandle(*surf.Textures[idx].Native);
                    if (h.IsValid()) {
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
            if (item.CullMode == CullMode::None) {
                texFlags |= kVisMaterialFlagTwoSided;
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
            matRec.TextureIndices0 = { albedoIdx, normalIdx, roughIdx, metalIdx };
            matRec.TextureIndices1AndMeta = {
                aoIdx,
                emissiveIdx,
                PackBindlessMaterialMeta(RHIBindlessRegistry::SamplerAniso16xIndex, shadingMode, texFlags),
                1u
            };

            const auto matHandle = reg.RegisterMaterialRecord(matRec);
            if (!matHandle.IsValid()) {
                ++fallbackCount;
                continue;
            }
            m_Owner->m_FrameMaterialHandles.push_back(matHandle);

            const uint32_t drawRecIdx = static_cast<uint32_t>(m_Owner->m_PreparedRecords.size());
            const uint32_t geomGen = static_cast<uint32_t>(geo.GeometryGeneration & 0xFFFFull) |
                ((item.LODIndex & 0xFFu) << 16u) | ((item.SubmeshIndex & 0xFFu) << 24u);
            VisDrawRecord rec{};
            rec.InstanceIndex = instIdx;
            rec.ClusterIndex = 0xFFFFFFFFu;
            rec.BaseIndex = drawBaseIndex;
            rec.BaseVertex = drawBaseVertex;
            rec.MaterialIndex = matHandle.Index;
            rec.MaterialFlags = kVisMaterialFlagBuiltInOpaque | texFlags;
            rec.PartitionID = 1u + drawRecIdx;
            rec.GeometryGeneration = geomGen;
            m_Owner->m_PreparedRecords.push_back(rec);

            VisRasterDrawItem rItem{};
            rItem.IndexCount = drawIndexCount;
            rItem.InstanceCount = 1u;
            rItem.FirstIndex = drawBaseIndex;
            rItem.BaseVertex = drawBaseVertex;
            rItem.DrawRecordIndex = drawRecIdx;
            rItem.Cull = item.CullMode;
            rItem.ReverseWinding = fs.ReverseWinding;
            m_Owner->m_PreparedRasterItems.push_back(rItem);

            GPUSelectedCluster sc{};
            sc.InstanceIndex = instIdx;
            sc.ClusterIndex = 0xFFFFFFFFu;
            sc.FirstIndex = drawBaseIndex;
            sc.IndexCount = drawIndexCount;
            sc.BaseVertex = drawBaseVertex;
            sc.MaterialIndex = matHandle.Index;
            sc.Flags = kSelectedClusterFlagDiscreteFallback;
            sc.GeometryGeneration = geomGen;
            m_Owner->m_PreparedSelectedClusters.push_back(sc);

            item.HandledByVisibilityBuffer = true;
            ++eligibleCount;
        }

        if (eligibleCount > 0u &&
            !fs.DrawListBuilder->PrepareOpaqueBatches(*context.View, fs.DrawList)) {
            return RenderPassResult::Failed("VisBufferRaster: PrepareOpaqueBatches rebuild failed");
        }

        if (!reg.FlushMaterialHeap()) {
            return RenderPassResult::Failed("VisBufferRaster: failed flushing space9 material heap");
        }

        const bool wantsMeshShader = b.EffectiveRoute &&
            (b.EffectiveRoute->GeometryRoute == EffectiveGeometryRoute::VisibilityTaskMesh);
        if (wantsMeshShader && !m_Owner->m_Pass.HasMeshShaderPipeline()) {
            if (context.View) {
                context.View->Diagnostics().AddFallback(
                    "visibility_mesh_shader_downgraded: " + m_Owner->m_Pass.GetMeshShaderDiagnostic());
            }
        }
        m_Owner->m_UseMeshShaderForFrame = wantsMeshShader && m_Owner->m_Pass.HasMeshShaderPipeline();

        if (m_Owner->m_UseMeshShaderForFrame) {
            if (!m_Owner->m_Pass.PrepareMeshDrawData(b.ViewProjectionZO, context.Camera->GetPosition(),
                                                     fs.GeometryArena->GetBuffer(), fs.InstanceSlice.Buffer,
                                                     m_Owner->m_PreparedRecords, m_Owner->m_PreparedSelectedClusters)) {
                return RenderPassResult::Failed("VisBufferRaster: PrepareMeshDrawData failed: " + m_Owner->m_Pass.GetDiagnostic());
            }
            if (!m_Owner->m_Pass.DeclareMeshRasterReads(*context.Graph, GetName(),
                                                        *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer)) {
                return RenderPassResult::Failed("VisBufferRaster: DeclareMeshRasterReads failed");
            }
        } else {
            if (!m_Owner->m_Pass.PrepareDrawData(b.ViewProjectionZO, context.Camera->GetPosition(),
                                                 m_Owner->m_PreparedRecords, fs.InstanceSlice.Buffer)) {
                return RenderPassResult::Failed("VisBufferRaster: PrepareDrawData failed: " + m_Owner->m_Pass.GetDiagnostic());
            }
            if (!m_Owner->m_Pass.DeclareRasterReads(*context.Graph, GetName(), *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer)) {
                return RenderPassResult::Failed("VisBufferRaster: DeclareRasterReads failed");
            }
        }

        const uint64_t visBytes = static_cast<uint64_t>(b.Width) * b.Height * 8ull;
        const uint64_t recBytes = static_cast<uint64_t>(b.Width) * b.Height * (8ull + 8ull + 8ull + 4ull);
        ReceiverSurfaceStats stats{};
        stats.Width = b.Width;
        stats.Height = b.Height;
        stats.EligibleVisDrawCount = eligibleCount;
        stats.FallbackForwardDrawCount = fallbackCount;
        stats.SkeletalForwardDrawCount = skeletalCount;
        stats.MaterialGraphBindlessDrawCount = fs.BindlessGraphDrawCount;
        stats.MaterialGraphFixedFallbackCount = fs.BindlessGraphFallbackCount;
        stats.VisBufferBytes = visBytes;
        stats.ReceiverTargetBytes = recBytes;
        stats.ActiveRouteEpoch = viewRes.ActiveRouteEpoch + 1u;
        stats.UsedInPlaceResolve = b.ResolveInPlace;
        stats.Valid = true;
        m_Owner->SetLastStats(stats);

        m_Owner->m_FramePrepared = true;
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
        if (!m_Owner->m_PreparedRasterItems.empty()) {
            if (m_Owner->m_UseMeshShaderForFrame) {
                if (!m_Owner->m_Pass.RecordMeshShaderDraws(cmd, b.DepthFormat, m_Owner->m_PreparedRasterItems, b.Width, b.Height)) {
                    m_Recorder.EndRendering();
                    return RenderPassResult::Failed("VisBufferRaster: RecordMeshShaderDraws failed");
                }
            } else {
                if (!fs.GeometryArena->BindVertexAndIndexBuffers(cmd) ||
                    !m_Owner->m_Pass.RecordRasterDraws(cmd, b.DepthFormat, m_Owner->m_PreparedRasterItems, b.Width, b.Height)) {
                    m_Recorder.EndRendering();
                    return RenderPassResult::Failed("VisBufferRaster: RecordRasterDraws failed");
                }
            }
            if (fs.DrawCallCount) *fs.DrawCallCount += static_cast<uint32_t>(m_Owner->m_PreparedRasterItems.size());
            if (fs.RenderedEntityCount) *fs.RenderedEntityCount += static_cast<uint32_t>(m_Owner->m_PreparedRasterItems.size());
        }
        m_Recorder.EndRendering();
        return {};
    }

    void VisibilityBufferScenePass::RasterStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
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
        const auto hdrAccess = b.ResolveInPlace ? RenderGraph::Access::ReadWrite : RenderGraph::Access::Write;
        const auto hdrRes = b.ResolveInPlace ? b.ForwardOutColor : b.ScratchResolveColor;
        std::vector<RenderGraph::Use> uses = {
            { b.VisBufferTarget, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { b.SceneDepth, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None },
            { hdrRes, RHIResourceLayout::ShaderResourceStorage, hdrAccess, RenderGraph::Load::None },
            { b.ReceiverNormal, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
            { b.ReceiverMaterial, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
            { b.ReceiverMotionValidity, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None },
            { b.CurrCorrespondence, RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::Write, RenderGraph::Load::None }
        };
        if (viewRes.HasPrevCorrespondence) {
            uses.push_back({ b.PrevCorrespondence, RHIResourceLayout::ShaderResource, RenderGraph::Access::Read, RenderGraph::Load::None });
        }
        graph.AddPass(GetName(), std::move(uses));
    }

    RenderPassResult VisibilityBufferScenePass::ResolveStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner->m_Binding.has_value() || !m_Owner->m_Binding->Enabled || !m_Owner->m_ActiveViewRes || !m_Owner->m_FramePrepared) {
            return RenderPassResult::Failed("VisBufferResolve: frame not prepared");
        }
        m_Recorder.Reset(&context);
        auto& b = *m_Owner->m_Binding;
        auto& fs = *b.FrameState;
        auto& viewRes = *m_Owner->m_ActiveViewRes;

        const uint32_t currSlot = viewRes.CorrespondenceSlot & 1u;
        const uint32_t prevSlot = currSlot ^ 1u;
        const glm::mat4 prevVP = viewRes.HasPrevViewProj ? viewRes.PrevViewProj : b.ViewProjectionZO;
        const uint32_t routeTag = static_cast<uint32_t>(b.EffectiveRoute->GeometryRoute) + 1u;
        uint32_t resolveFlags = kVisResolveFlagDepthOwnerCheck | kVisResolveFlagWriteReceiverOutputs;
        if (viewRes.HasPrevCorrespondence) {
            resolveFlags |= kVisResolveFlagHasPrevCorrespondence;
        }
        if (!b.ResolveInPlace) {
            resolveFlags |= kVisResolveFlagWriteScratchAlphaMask;
        }

        VisResolveDispatchInputs in{};
        in.ResolveConstants.ViewProjection = b.ViewProjectionZO;
        in.ResolveConstants.PrevViewProjection = prevVP;
        in.ResolveConstants.Projection = context.Camera->GetProjectionMatrixZO();
        in.ResolveConstants.CameraPosAndHDR = glm::vec4(context.Camera->GetPosition(), b.LinearHDROutput ? 1.0f : 0.0f);
        in.ResolveConstants.ViewportParams = {
            static_cast<float>(b.Width),
            static_cast<float>(b.Height),
            1.0f / static_cast<float>(std::max(1u, b.Width)),
            1.0f / static_cast<float>(std::max(1u, b.Height))
        };
        in.ResolveConstants.ConfigParams = {
            static_cast<uint32_t>(m_Owner->m_PreparedRecords.size()),
            resolveFlags,
            m_Owner->m_FrameSeed++,
            routeTag
        };
        in.VisBuffer = &viewRes.VisBuffer;
        in.SceneDepth = b.DepthTextureWrapper;
        in.PrevCorrespondence = viewRes.HasPrevCorrespondence ? &viewRes.Correspondence[prevSlot] : nullptr;
        in.GeometryArena = fs.GeometryArena->GetBuffer();
        in.Instances = fs.InstanceSlice.Buffer;
        in.OutHDRColor = b.ResolveInPlace ? b.ForwardOutTextureWrapper : &viewRes.ResolveColor;
        in.OutReceiverNormal = &viewRes.ReceiverNormal;
        in.OutReceiverMaterial = &viewRes.ReceiverMaterial;
        in.OutReceiverMotionValidity = &viewRes.ReceiverMotionValidity;
        in.OutCorrespondenceID = &viewRes.Correspondence[currSlot];

        in.SceneCBV = fs.ForwardPass->GetSceneConstantBuffer().GetCBV();
        in.MultiLightCBV = fs.ForwardPass->GetLightBuffer().GetCBV();
        in.CascadeReceiverCBV = fs.ShadowsPass->GetCascadedShadows().GetConstantsCBV();
        in.LocalShadowCBV = fs.ShadowsPass->GetLocalShadows().GetConstantsCBV();
        in.ReflectionProbeCBV = fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV();
        in.DDGICBV = fs.ActiveForwardDDGICBV;
        in.IrradianceSRV = fs.EnvCoordinator->ActiveIrradiance() ? fs.EnvCoordinator->ActiveIrradiance()->GetSRV() : nullptr;
        in.PrefilterSRV = fs.EnvCoordinator->ActivePrefilter() ? fs.EnvCoordinator->ActivePrefilter()->GetSRV() : nullptr;
        in.BRDFLUTSRV = fs.EnvCoordinator->ActiveBRDF() ? fs.EnvCoordinator->ActiveBRDF()->GetSRV() : nullptr;
        in.CascadeDepthSRV = fs.ShadowsPass->GetCascadedShadows().GetSRV();
        in.LocalShadowDepthSRV = fs.ShadowsPass->GetLocalShadows().GetSRV();
        in.ClusterHeaderSRV = fs.ClusterHeaderSRV;
        in.ClusterGridSRV = fs.ClusterGridSRV;
        in.ClusterIndicesSRV = fs.ClusterIndicesSRV;
        in.ClusteredLightsSRV = fs.ClusterLightsSRV;
        in.AreaLightLTCSRV = fs.ForwardPass->GetAreaLightLTC().IsValid() ? fs.ForwardPass->GetAreaLightLTC().GetSRV() : nullptr;

        m_Owner->m_PreparedResolveInputs = in;
        if (!m_Owner->m_Pass.DeclareResolveReads(*context.Graph, GetName(), in)) {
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
        if (!m_Owner->m_Pass.RecordResolve(*context.Commands, m_Owner->m_PreparedResolveInputs, RHIBindlessRegistry::Get())) {
            return RenderPassResult::Failed("VisBufferResolve: RecordResolve failed: " + m_Owner->m_Pass.GetDiagnostic());
        }
        if (b.FrameState) {
            b.FrameState->DispatchCount += 1u;
        }
        const uint32_t currSlot = viewRes.CorrespondenceSlot & 1u;
        m_Owner->m_LastVisBufferTex = &viewRes.VisBuffer;
        m_Owner->m_LastRecNormalTex = &viewRes.ReceiverNormal;
        m_Owner->m_LastRecMatTex = &viewRes.ReceiverMaterial;
        m_Owner->m_LastRecMotionTex = &viewRes.ReceiverMotionValidity;
        m_Owner->m_LastCorrTex = &viewRes.Correspondence[currSlot];

        viewRes.PrevViewProj = b.ViewProjectionZO;
        viewRes.HasPrevViewProj = true;
        viewRes.HasPrevCorrespondence = true;
        viewRes.CorrespondenceSlot = currSlot ^ 1u;
        viewRes.ActiveRouteEpoch += 1u;
        return {};
    }

    void VisibilityBufferScenePass::ResolveStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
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

    void VisibilityBufferScenePass::StampCompletion(RHICompletionToken token) {
        m_Pass.StampCompletion(token);
        if (m_CompositeRing.IsValid()) {
            m_CompositeRing.StampActiveCompletion(token);
        }
        if (!m_FrameMaterialHandles.empty() && RHIBindlessRegistry::Get().IsInitialized()) {
            auto& reg = RHIBindlessRegistry::Get();
            for (const auto& h : m_FrameMaterialHandles) {
                reg.UnregisterMaterialRecord(h, token);
            }
        }
        m_FrameMaterialHandles.clear();
        m_Binding.reset();
        m_FramePrepared = false;
    }

} // namespace Axle::Passes

