#include "SceneDrawListBuilderInternal.hpp"
#include <Kite/Profiler.hpp>
#include <unordered_set>

namespace Kite::Passes {
    using namespace RHI;
    using namespace Kite::Passes::Detail;


    void SceneDrawListBuilder::SortOpaqueQueue(SceneDrawList& list) {
        std::sort(list.OpaqueQueue.begin(), list.OpaqueQueue.end(), [](const DrawItem& a, const DrawItem& b) {
            if (a.HandledByVisibilityBuffer != b.HandledByVisibilityBuffer) return !a.HandledByVisibilityBuffer;
            if (a.RenderQueue != b.RenderQueue) return a.RenderQueue < b.RenderQueue;
            if (a.UseCustomShader != b.UseCustomShader) return !a.UseCustomShader;
            if (a.IsSkinned != b.IsSkinned) return !a.IsSkinned;
            if (a.PreparedPipeline != b.PreparedPipeline) {
                return reinterpret_cast<uintptr_t>(a.PreparedPipeline) < reinterpret_cast<uintptr_t>(b.PreparedPipeline);
            }
            if (a.UseCustomShader) {
                const uint64_t aGen = a.CustomGeneration ? a.CustomGeneration->GenerationID : 0ull;
                const uint64_t bGen = b.CustomGeneration ? b.CustomGeneration->GenerationID : 0ull;
                if (aGen != bGen) return aGen < bGen;
            }
            if (a.DrawResourceIndex != b.DrawResourceIndex) return a.DrawResourceIndex < b.DrawResourceIndex;
            const auto aVert = a.IsSkinned ? (a.SkinnedMesh ? a.SkinnedMesh->GetVertexHandle().Slot : UINT32_MAX) : (a.Mesh ? a.Mesh->GetVertexHandle().Slot : UINT32_MAX);
            const auto bVert = b.IsSkinned ? (b.SkinnedMesh ? b.SkinnedMesh->GetVertexHandle().Slot : UINT32_MAX) : (b.Mesh ? b.Mesh->GetVertexHandle().Slot : UINT32_MAX);
            if (aVert != bVert) return aVert < bVert;
            const auto aIdx = a.IsSkinned ? (a.SkinnedMesh ? a.SkinnedMesh->GetIndexHandle().Slot : UINT32_MAX) : (a.Mesh ? a.Mesh->GetIndexHandle().Slot : UINT32_MAX);
            const auto bIdx = b.IsSkinned ? (b.SkinnedMesh ? b.SkinnedMesh->GetIndexHandle().Slot : UINT32_MAX) : (b.Mesh ? b.Mesh->GetIndexHandle().Slot : UINT32_MAX);
            if (aIdx != bIdx) return aIdx < bIdx;
            if (!a.IsSkinned && a.LODIndex != b.LODIndex) return a.LODIndex < b.LODIndex;
            if (a.SubmeshIndex != b.SubmeshIndex) return a.SubmeshIndex < b.SubmeshIndex;
            if (a.DistanceSq != b.DistanceSq) return a.DistanceSq < b.DistanceSq;
            return static_cast<uint32_t>(a.DiagnosticEntity) < static_cast<uint32_t>(b.DiagnosticEntity);
        });
    }

    void SceneDrawListBuilder::SortTransparentQueue(SceneDrawList& list) {
        std::sort(list.TransparentQueue.begin(), list.TransparentQueue.end(), [](const DrawItem& a, const DrawItem& b) {
            if (a.RenderQueue != b.RenderQueue) return a.RenderQueue < b.RenderQueue;
            if (a.DistanceSq != b.DistanceSq) return a.DistanceSq > b.DistanceSq;
            if (a.UseCustomShader != b.UseCustomShader) return !a.UseCustomShader;
            if (a.IsSkinned != b.IsSkinned) return !a.IsSkinned;
            if (a.PreparedPipeline != b.PreparedPipeline) {
                return reinterpret_cast<uintptr_t>(a.PreparedPipeline) < reinterpret_cast<uintptr_t>(b.PreparedPipeline);
            }
            if (a.DrawResourceIndex != b.DrawResourceIndex) return a.DrawResourceIndex < b.DrawResourceIndex;
            if (a.SubmeshIndex != b.SubmeshIndex) return a.SubmeshIndex < b.SubmeshIndex;
            return static_cast<uint32_t>(a.DiagnosticEntity) < static_cast<uint32_t>(b.DiagnosticEntity);
        });
    }

    bool SceneDrawListBuilder::PrepareOpaqueBatches(ViewContext& viewCtx, SceneDrawList& list) {
        list.OpaqueBatches.clear();
        list.Stats.OpaqueBatchCount = 0;
        list.Stats.OpaqueInstancedDrawsSaved = 0;
        list.Stats.BindlessCustomBatchedDrawCalls = 0;
        list.Stats.BindlessCustomCollapsedDraws = 0;
        const size_t total = list.OpaqueQueue.size();
        size_t i = 0;
        uint32_t batchBufferSlot = 0;
        while (i < total) {
            const auto& first = list.OpaqueQueue[i];
            if (first.HandledByVisibilityBuffer || first.HandledByGPUIndirect) {
                ++i;
                continue;
            }
            if (first.UseCustomShader) {
                size_t customEnd = i;
                OpaqueBatch customBatch{};
                if (TryBuildBindlessCustomBatch(i, list, customEnd, customBatch)) {
                    list.OpaqueBatches.push_back(customBatch);
                    i = customEnd;
                    continue;
                }
                list.OpaqueBatches.push_back({static_cast<uint32_t>(i), 1u, nullptr});
                ++i;
                continue;
            }
            size_t end = i + 1;
            while (end < total && CanShareInstanceBatch(first, list.OpaqueQueue[end], static_cast<uint32_t>(end - i))) {
                ++end;
            }
            const uint32_t count = static_cast<uint32_t>(end - i);
            RHIBuffer* instanceCB = nullptr;
            if (count > 1) {
                instanceCB = viewCtx.PreparePassUniform("InstanceBatch_" + std::to_string(batchBufferSlot++), sizeof(RHIBatchInstanceConstants));
                if (!instanceCB) return false;
                RHIBatchInstanceConstants data{};
                data.BatchInfo.x = count;
                for (uint32_t inst = 0; inst < count; ++inst) {
                    data.Models[inst] = list.OpaqueQueue[i + inst].PushConsts.Model;
                }
                if (!instanceCB->UpdateData(&data, sizeof(data))) return false;
                list.Stats.OpaqueInstancedDrawsSaved += (count - 1u);
            }
            list.OpaqueBatches.push_back({static_cast<uint32_t>(i), count, instanceCB});
            i = end;
        }
        list.Stats.OpaqueBatchCount = static_cast<uint32_t>(list.OpaqueBatches.size());
        list.Stats.BindlessCustomSpace0Updates = m_LastBindlessCustomSpace0Updates;
        return true;
    }

    bool SceneDrawListBuilder::DeclareOpaqueBatches(RenderGraph& graph, std::string_view passName, const SceneDrawList& list) {
        bool declaredArena = false;
        std::unordered_set<const void*> declaredBuffers;
        for (const auto& batch : list.OpaqueBatches) {
            if (batch.InstanceCB && declaredBuffers.insert(batch.InstanceCB).second &&
                !graph.DeclareRead(passName, batch.InstanceCB->GetCBV())) {
                return false;
            }
            if (batch.BindlessMode == BindlessCustomBatchMode::IndirectArena) {
                if (!declaredArena) {
                    if (!batch.GeometryArena || !batch.GeometryArena->DeclareRead(graph, passName)) {
                        return false;
                    }
                    declaredArena = true;
                }
                if (batch.IndirectArgBuffer && declaredBuffers.insert(batch.IndirectArgBuffer).second &&
                    !graph.DeclareBuffer(passName, batch.IndirectArgBuffer->AcquireLease(), RHIAccess::ArgumentBuffer)) {
                    return false;
                }
                if (batch.InstanceSlotBuffer && declaredBuffers.insert(batch.InstanceSlotBuffer).second &&
                    !graph.DeclareBuffer(passName, batch.InstanceSlotBuffer->AcquireLease(), RHIAccess::VertexBuffer)) {
                    return false;
                }
            }
        }
        return true;
    }

    bool SceneDrawListBuilder::DeclarePreOpaqueBatches(RenderGraph& graph, std::string_view passName, const SceneDrawList& list) {
        return DeclareOpaqueBatches(graph, passName, list);
    }

    bool SceneDrawListBuilder::PopulateBuiltinMaterialResource(ResolvedSurface& surface,
                                                             MaterialDrawResources& resource,
                                                             bool refractionReady,
                                                             const BuiltinMaterialBindContext& ctx,
                                                             const RHIObjectPushConstants* cutoutParams,
                                                             float subsurfaceObjectKey,
                                                             const glm::vec4& lodDitherParams,
                                                             uint32_t decalReceiverMask,
                                                             bool isSkinned,
                                                             uint32_t lightChannelMask) const {
        if (!ctx.ForwardDescriptorPool || !ctx.MaterialTextures ||
            !ctx.IrradianceSRV || !ctx.PrefilterSRV || !ctx.BrdfLUTSRV ||
            !ctx.CascadeShadowSRV || !ctx.LocalShadowSRV) {
            return false;
        }
        RHIMaterialConstants materialData = surface.ToMaterialConstants();
        materialData.Reserved[0] = lodDitherParams;
        std::memcpy(&materialData.Reserved[1].x, &decalReceiverMask, sizeof(uint32_t));
        materialData.Reserved[1].y = isSkinned ? 2.0f : 1.0f;
        std::memcpy(&materialData.Reserved[1].z, &lightChannelMask, sizeof(uint32_t));
        materialData.Reserved[1].w = 1.0f;
        const float emissiveStrength =
            glm::max(surface.EmissionColor.r, std::max(surface.EmissionColor.g, surface.EmissionColor.b)) *
            surface.EmissionIntensity;
        if (cutoutParams) {
            materialData.Reserved[2] = glm::vec4(cutoutParams->MaterialExtra.x, cutoutParams->MaterialExtra.y, emissiveStrength, 0.0f);
            materialData.Reserved[3] = glm::vec4(cutoutParams->ColorPrimary.a, cutoutParams->MaterialExtra.z,
                                                 cutoutParams->MaterialExtra.w, cutoutParams->Params.x);
        } else {
            materialData.Reserved[2] = glm::vec4(0.0f, 0.0f, emissiveStrength, 0.0f);
            materialData.Reserved[3] = glm::vec4(surface.BaseColor.a, surface.AlphaCutoff,
                                                 static_cast<float>(surface.Surface), 1.0f);
        }
        materialData.Reserved[2].w = subsurfaceObjectKey;
        resource.IsReactive = (surface.Surface == SurfaceType::Transparent ||
                               surface.Surface == SurfaceType::Additive ||
                               emissiveStrength > 1.0f ||
                               std::abs(lodDitherParams.x) > 0.5f);

        std::array<nri::Descriptor*, kForwardTextureCount> srvs{};
        uint32_t effectiveFlags = materialData.Flags.x;
        if (!ResolveBuiltinTextureBindings(surface, ctx.MaterialTextures, ctx.FeedbackFilter, resource.Textures, effectiveFlags)) {
            return false;
        }
        materialData.Flags.x = effectiveFlags;
        for (uint32_t slot = 0; slot < static_cast<uint32_t>(RHITextureSlot::Count); ++slot) {
            const uint32_t dstReg = (slot < 6u) ? slot : ((slot < 10u) ? (slot + 3u) : (slot + 7u));
            srvs[dstReg] = resource.Textures[slot]->GetSRV();
        }
        srvs[6] = ctx.IrradianceSRV;
        srvs[7] = ctx.PrefilterSRV;
        srvs[8] = ctx.BrdfLUTSRV;
        srvs[13] = (refractionReady && ctx.OpaqueSceneColor) ? ctx.OpaqueSceneColor->GetSRV() : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
        srvs[14] = (refractionReady && ctx.OpaqueSceneDepth) ? ctx.OpaqueSceneDepth->GetSRV() : RHIMaterial::GetDefaultWhiteTexture()->GetSRV();
        srvs[15] = ctx.CascadeShadowSRV;
        srvs[16] = ctx.LocalShadowSRV;
        materialData.RefractionFrame.x = static_cast<float>(ctx.Width);
        materialData.RefractionFrame.y = static_cast<float>(ctx.Height);
        materialData.RefractionFrame.z = refractionReady ? 1.0f : 0.0f;
        if (!ctx.ForwardDescriptorPool->UpdateTextureRange(resource.Set, 0, 0, srvs)) return false;
        if (!resource.Constants.UpdateData(&materialData, sizeof(materialData))) return false;
        return true;
    }

    bool SceneDrawListBuilder::PrepareQueueResources(RenderGraph& graph,
                                                     std::string_view passName,
                                                     std::vector<DrawItem>& queue,
                                                     bool refractionReady,
                                                     const SceneDrawPrepareContext& ctx,
                                                     ViewContext& viewCtx,
                                                     std::string* outError) {
        KITE_PROFILE_SCOPE_CAT("DrawList::PrepareQueueResources", "Render");
        if (!ctx.Device || !ctx.ForwardPipelineLayout || !ctx.ForwardDescriptorPool ||
            !ctx.MaterialTextures || !ctx.CreateBuiltinPipeline) {
            if (outError) *outError = "invalid scene draw preparation context";
            return false;
        }
        BuiltinMaterialBindContext builtinCtx;
        builtinCtx.MaterialTextures = ctx.MaterialTextures;
        builtinCtx.FeedbackFilter = ctx.FeedbackFilter;
        builtinCtx.ForwardDescriptorPool = ctx.ForwardDescriptorPool;
        builtinCtx.IrradianceSRV = ctx.IrradianceSRV;
        builtinCtx.PrefilterSRV = ctx.PrefilterSRV;
        builtinCtx.BrdfLUTSRV = ctx.BrdfLUTSRV;
        builtinCtx.OpaqueSceneColor = ctx.OpaqueSceneColor;
        builtinCtx.OpaqueSceneDepth = ctx.OpaqueSceneDepth;
        builtinCtx.CascadeShadowSRV = ctx.CascadeShadowSRV;
        builtinCtx.LocalShadowSRV = ctx.LocalShadowSRV;
        builtinCtx.Width = ctx.Width;
        builtinCtx.Height = ctx.Height;

        const bool reflectionMRT = ctx.UseSSR || ctx.UsePlanarResolve;
        const bool transparent = (passName == "Transparent");
        const bool stage1PassActive = (ctx.Stage1PreOpaqueActive || ctx.DepthPrepassActive) && !transparent;
        const std::string_view kStage1PassName = ctx.Stage1PreOpaqueActive
            ? std::string_view("PreOpaqueReceiverPrep")
            : std::string_view("ForwardDepthPrepass");
        FrameScratch& scratch = GetFrameScratch();
        auto& builtinCache = scratch.BuiltinCache;
        auto& sharedViewSets = scratch.SharedViewSets;
        auto& declaredMainReads = scratch.DeclaredMainReads;
        auto& declaredStage1Reads = scratch.DeclaredStage1Reads;
        auto& sharedCustomCBVs = scratch.SharedCustomCBVs;
        builtinCache.clear();
        sharedViewSets.clear();
        declaredMainReads.clear();
        declaredStage1Reads.clear();
        sharedCustomCBVs.clear();

        for (auto& item : queue) {
            item.Stage1PreparedPipeline = nullptr;
            item.Stage1PipelineLease = {};
            item.Stage1FallbackBuiltinResourceIndex = UINT32_MAX;
            item.SkipStage1OrDepthPrepass = false;
            const bool enablePDO = (!item.UseCustomShader || item.Surface.Evaluation == SurfaceEvaluation::MaterialGraph) &&
                                   item.Surface.EnablePOMPixelDepthOffset &&
                                   (item.SurfaceType == SurfaceType::Opaque) &&
                                   item.DepthWrite;
            item.SkipStage1OrDepthPrepass = enablePDO;
            const bool useStage1Item = stage1PassActive && item.DepthWrite && !enablePDO;

            if (item.IsSkinned) {
                if (!item.SkinnedMesh || !DeclareSkinnedMesh(graph, *ctx.Device, passName, *item.SkinnedMesh) ||
                    (useStage1Item && !DeclareSkinnedMesh(graph, *ctx.Device, kStage1PassName, *item.SkinnedMesh))) {
                    if (outError) *outError = graph.GetError().empty() ? "skinned mesh unavailable" : graph.GetError();
                    return false;
                }
            } else if (!item.Mesh || !DeclareMesh(graph, *ctx.Device, passName, *item.Mesh) ||
                       (useStage1Item && !DeclareMesh(graph, *ctx.Device, kStage1PassName, *item.Mesh))) {
                if (outError) *outError = graph.GetError().empty() ? "mesh unavailable" : graph.GetError();
                return false;
            }

            bool customReady = false;
            if (item.UseCustomShader && item.CustomGeneration) {
                auto prepareCustom = [&](bool forceFixedSlot) -> bool {
                    const auto& generation = *item.CustomGeneration;
                    const bool supportsFog = std::any_of(generation.Reflection.ConstantBuffers.begin(),
                        generation.Reflection.ConstantBuffers.end(), [](const auto& buffer) {
                            return buffer.Name == "VolumetricFogConstants" && IsMaterialSurfaceEngineBuffer(buffer);
                        });
                    if (ctx.UseFog && transparent && !supportsFog) {
                        viewCtx.Diagnostics().AddFallback("froxel_custom_transparency_unsupported: custom shader has no fog surface contract");
                    }
                    const bool sssMRT = ctx.UseSSS && item.SurfaceType < SurfaceType::Transparent;

                    const bool needBindlessRefl = reflectionMRT && item.SurfaceType < SurfaceType::Transparent;
                    const bool canBindlessVariants = generation.HasBindlessPass &&
                        (!needBindlessRefl || generation.HasBindlessReflectionTerms) &&
                        (!sssMRT || (needBindlessRefl ? generation.HasBindlessReflectionSSSTerms : generation.HasBindlessSSSTerms));

                    auto& bindlessReg = RHI::RHIBindlessRegistry::Get();
                    bool tryBindless = !forceFixedSlot && ctx.EnableBindlessMaterials && bindlessReg.IsInitialized() &&
                        canBindlessVariants && !item.IsSkinned && item.SurfaceType != SurfaceType::Additive;
                    if (!forceFixedSlot && ctx.EnableBindlessMaterials &&
                        item.Surface.Evaluation == SurfaceEvaluation::MaterialGraph && !item.IsSkinned &&
                        item.SurfaceType != SurfaceType::Additive && !tryBindless) {
                        viewCtx.Diagnostics().AddFallback(
                            "BINDLESS_GRAPH_INELIGIBLE: Material Graph routed to fixed-slot space1 Forward path");
                    } else if (tryBindless) {
                        const uint32_t maxAllowed = RHI::RHIBindlessRegistry::MaxMaterialGraphTexturesForTier(
                            bindlessReg.GetTierBudget().Tier);
                        if (item.TextureRequests.size() > maxAllowed || item.TextureRequests.size() > 8u) {
                            tryBindless = false;
                            viewCtx.Diagnostics().AddFallback(
                                "BINDLESS_TIER_DOWNGRADE: Material Graph texture count exceeds active bindless tier; using fixed-slot space1");
                        }
                    }

                    std::array<std::shared_ptr<const RHITexture>, 16> inlineTextures{};
                    std::vector<std::shared_ptr<const RHITexture>> overflowTextures;
                    std::span<std::shared_ptr<const RHITexture>> resolvedTextures;
                    if (item.TextureRequests.size() <= inlineTextures.size()) {
                        resolvedTextures = std::span<std::shared_ptr<const RHITexture>>(inlineTextures.data(), item.TextureRequests.size());
                    } else {
                        overflowTextures.resize(item.TextureRequests.size());
                        resolvedTextures = overflowTextures;
                    }
                    if (!ResolveCustomTextureRequests(item.Surface, item.TextureRequests, ctx.MaterialTextures,
                                                      ctx.FeedbackFilter, viewCtx, resolvedTextures)) {
                        return false;
                    }

                    struct alignas(16) BindlessGraphIndicesCBData {
                        uint32_t Tex[8]{};
                        uint32_t Smp[8]{};
                    } bindlessIndices{};
                    if (tryBindless && !item.TextureRequests.empty()) {
                        auto whiteTex = RHIMaterial::GetDefaultWhiteTexture();
                        auto whiteArrayTex = RHIMaterial::GetDefaultWhiteTexture2DArray();
                        nri::Descriptor* whiteSRV = whiteTex ? whiteTex->GetSRV() : nullptr;
                        nri::Descriptor* whiteArraySRV = whiteArrayTex ? whiteArrayTex->GetSRV() : nullptr;
                        for (size_t ti = 0; ti < item.TextureRequests.size() && ti < 8u; ++ti) {
                            const auto& req = item.TextureRequests[ti];
                            const auto& texPtr = resolvedTextures[ti];
                            const bool isArray2D = req.IsTextureArray ||
                                                   (texPtr && texPtr->IsValid() && texPtr->GetDesc().IsArray2D());
                            const uint32_t prevExh = bindlessReg.GetDiagnostics().CapacityExhaustions;
                            const auto handle = (texPtr && texPtr->IsValid())
                                ? (isArray2D ? bindlessReg.RegisterTexture2DArray(*texPtr)
                                             : bindlessReg.RegisterTextureHandle(*texPtr))
                                : RHI::BindlessResourceHandle{};
                            const uint32_t postExh = bindlessReg.GetDiagnostics().CapacityExhaustions;
                            const bool unexpectedFallback = isArray2D
                                ? (texPtr && texPtr->GetSRV() != whiteArraySRV && handle.Index == RHI::RHIBindlessRegistry::FallbackWhite2DArrayIndex)
                                : (texPtr && texPtr->GetSRV() != whiteSRV && handle.Index == RHI::RHIBindlessRegistry::FallbackWhiteIndex);
                            if (!handle.IsValid() || postExh > prevExh || unexpectedFallback) {
                                tryBindless = false;
                                viewCtx.Diagnostics().AddFallback(
                                    "BINDLESS_SLOT_EXHAUSTION: space9 texture slots exhausted; falling back to fixed-slot space1");
                                break;
                            }
                            const uint32_t slot = std::min<uint32_t>(req.Address.RegisterIndex, 7u);
                            bindlessIndices.Tex[slot] = handle.Index;
                            uint32_t smpIdx = RHI::RHIBindlessRegistry::SamplerAniso16xIndex;
                            for (const auto& sp : generation.BindingPlan.Samplers) {
                                if (sp.Address == ShaderAddress{ 1u, req.Address.RegisterIndex }) {
                                    switch (sp.Policy) {
                                        case ShaderSamplerPolicy::LinearClamp:  smpIdx = RHI::RHIBindlessRegistry::SamplerLinearClampIndex; break;
                                        case ShaderSamplerPolicy::LinearRepeat: smpIdx = RHI::RHIBindlessRegistry::SamplerLinearRepeatIndex; break;
                                        case ShaderSamplerPolicy::PointClamp:   smpIdx = RHI::RHIBindlessRegistry::SamplerPointClampIndex; break;
                                        case ShaderSamplerPolicy::PointRepeat:  smpIdx = RHI::RHIBindlessRegistry::SamplerPointRepeatIndex; break;
                                        default:                                smpIdx = RHI::RHIBindlessRegistry::SamplerAniso16xIndex; break;
                                    }
                                    break;
                                }
                            }
                            bindlessIndices.Smp[slot] = smpIdx;
                        }
                    }

                    nri::Pipeline* prepPipeline = nullptr;
                    std::shared_ptr<RHI::RHIPipelineLayout> prepLayout;
                    const RHI::RHIAutoPipelineLayout* prepLayoutDesc = nullptr;
                    bool prepUseBindless = false;
                    if (useStage1Item) {
                        if (ctx.Stage1PreOpaqueActive) {
                            if (tryBindless && generation.HasBindlessReceiverPrepPass &&
                                generation.BindlessReceiverPrepPipelineLayout &&
                                generation.BindlessReceiverPrepPipelineLayout->IsValid()) {
                                prepPipeline = CreateCustomReceiverPrepPipeline(
                                    generation, ctx.DepthFormat, ctx.SampleCount, item.CullMode,
                                    ctx.ReverseWinding, false, true);
                                if (prepPipeline) {
                                    prepLayout = generation.BindlessReceiverPrepPipelineLayout;
                                    prepLayoutDesc = &generation.BindlessReceiverPrepLayoutDescription;
                                    prepUseBindless = true;
                                }
                            }
                            if (!prepPipeline && generation.HasReceiverPrepPass) {
                                const auto& candidatePrepLayout = item.IsSkinned
                                    ? generation.SkinnedReceiverPrepPipelineLayout
                                    : generation.ReceiverPrepPipelineLayout;
                                if (candidatePrepLayout && candidatePrepLayout->IsValid()) {
                                    prepPipeline = CreateCustomReceiverPrepPipeline(
                                        generation, ctx.DepthFormat, ctx.SampleCount, item.CullMode,
                                        ctx.ReverseWinding, item.IsSkinned, false);
                                    if (prepPipeline) {
                                        prepLayout = candidatePrepLayout;
                                        prepLayoutDesc = item.IsSkinned
                                            ? &generation.SkinnedReceiverPrepLayoutDescription
                                            : &generation.ReceiverPrepLayoutDescription;
                                        prepUseBindless = false;
                                    }
                                }
                            }
                        } else if (ctx.DepthPrepassActive) {
                            const bool isCutout = (item.SurfaceType == SurfaceType::Cutout);
                            if (tryBindless) {
                                const bool hasBindlessDepth = !isCutout
                                    ? (generation.HasBindlessPass &&
                                       generation.BindlessPipelineLayout &&
                                       generation.BindlessPipelineLayout->IsValid())
                                    : (generation.HasBindlessDepthOnlyPass &&
                                       generation.BindlessDepthOnlyPipelineLayout &&
                                       generation.BindlessDepthOnlyPipelineLayout->IsValid());
                                if (hasBindlessDepth) {
                                    prepPipeline = CreateCustomDepthOnlyPipeline(
                                        generation, ctx.DepthFormat, ctx.SampleCount, item.SurfaceType,
                                        item.CullMode, ctx.ReverseWinding, false, true);
                                    if (prepPipeline) {
                                        prepLayout = isCutout
                                            ? generation.BindlessDepthOnlyPipelineLayout
                                            : generation.BindlessPipelineLayout;
                                        prepLayoutDesc = isCutout
                                            ? &generation.BindlessDepthOnlyLayoutDescription
                                            : &generation.BindlessLayoutDescription;
                                        prepUseBindless = true;
                                    }
                                }
                            }
                            if (!prepPipeline) {
                                const bool hasNonBindlessDepth = !isCutout
                                    ? (!item.IsSkinned || generation.HasSkinnedPass)
                                    : generation.HasDepthOnlyPass;
                                const auto& candidatePrepLayout = isCutout
                                    ? (item.IsSkinned ? generation.SkinnedDepthOnlyPipelineLayout : generation.DepthOnlyPipelineLayout)
                                    : (item.IsSkinned ? generation.SkinnedPipelineLayout : generation.PipelineLayout);
                                if (hasNonBindlessDepth && candidatePrepLayout && candidatePrepLayout->IsValid()) {
                                    prepPipeline = CreateCustomDepthOnlyPipeline(
                                        generation, ctx.DepthFormat, ctx.SampleCount, item.SurfaceType,
                                        item.CullMode, ctx.ReverseWinding, item.IsSkinned, false);
                                    if (prepPipeline) {
                                        prepLayout = candidatePrepLayout;
                                        prepLayoutDesc = isCutout
                                            ? (item.IsSkinned
                                                ? &generation.SkinnedDepthOnlyLayoutDescription
                                                : &generation.DepthOnlyLayoutDescription)
                                            : (item.IsSkinned
                                                ? &generation.SkinnedLayoutDescription
                                                : &generation.LayoutDescription);
                                        prepUseBindless = false;
                                    }
                                }
                            }
                        }
                    }

                    nri::Pipeline* pipeline = nullptr;
                    bool useBindlessGraph = false;
                    const bool stage1Equal = useStage1Item && prepPipeline != nullptr;
                    if (tryBindless) {
                        nri::Pipeline* candidateBindless = CreateCustomMaterialPipeline(
                            generation, ctx.SceneTargetFormat, ctx.DepthFormat, ctx.SampleCount,
                            item.SurfaceType, item.CullMode, useStage1Item ? false : item.DepthWrite,
                            false, needBindlessRefl, ctx.ReverseWinding, sssMRT, false, true, stage1Equal);
                        if (candidateBindless && generation.BindlessPipelineLayout && generation.BindlessPipelineLayout->IsValid()) {
                            pipeline = candidateBindless;
                            useBindlessGraph = true;
                        }
                    }
                    if (!useBindlessGraph) {
                        pipeline = CreateCustomMaterialPipeline(
                            generation, ctx.SceneTargetFormat, ctx.DepthFormat, ctx.SampleCount,
                            item.SurfaceType, item.CullMode, useStage1Item ? false : item.DepthWrite,
                            false, reflectionMRT && item.SurfaceType < SurfaceType::Transparent,
                            ctx.ReverseWinding, sssMRT, item.IsSkinned, false, stage1Equal);
                    }
                    const auto& customLayout = useBindlessGraph ? generation.BindlessPipelineLayout
                                                                : (item.IsSkinned ? generation.SkinnedPipelineLayout : generation.PipelineLayout);
                    const auto& customLayoutDesc = useBindlessGraph ? generation.BindlessLayoutDescription
                                                                    : (item.IsSkinned ? generation.SkinnedLayoutDescription : generation.LayoutDescription);
                    const auto& customReflection = useBindlessGraph ? generation.BindlessReflection : generation.Reflection;
                    if (!pipeline || !customLayout || !customLayout->IsValid()) return false;

                    auto& customDraws = ActiveCustomDraws();
                    if (m_CustomDrawCursor == customDraws.size()) {
                        customDraws.push_back(std::make_unique<CustomDrawResources>());
                    }
                    item.DrawResourceIndex = static_cast<uint32_t>(m_CustomDrawCursor);
                    auto& resource = *customDraws[m_CustomDrawCursor++];
                    auto* customPool = m_CustomDescriptorRing.GetActivePool();
                    if (!customPool || !customPool->IsValid()) return false;
                    resource.Generation = item.CustomGeneration;
                    resource.Textures.assign(resolvedTextures.begin(), resolvedTextures.end());
                    resource.Sets.clear();
                    resource.Stage1Sets.clear();
                    resource.Stage1Pipeline = nullptr;
                    resource.Stage1Layout = nullptr;
                    resource.Stage1PipelineLease = {};
                    resource.Stage1UsesFallback = false;
                    resource.Stage1UsesBindless = false;
                    resource.BindlessIndirectPipeline = (useBindlessGraph && generation.HasBindlessIndirectVS)
                        ? CreateCustomMaterialPipeline(
                              generation, ctx.SceneTargetFormat, ctx.DepthFormat, ctx.SampleCount,
                              item.SurfaceType, item.CullMode, useStage1Item ? false : item.DepthWrite,
                              false, needBindlessRefl, ctx.ReverseWinding, sssMRT, false, true, stage1Equal, true)
                        : nullptr;
                    resource.Stage1BindlessIndirectPipeline = nullptr;

                    bool needEngineRefraction = false;
                    for (const auto& reflected : customReflection.ConstantBuffers) {
                        if (reflected.Name == "EngineRefraction" && reflected.Space == 0 && reflected.BindPoint == 9) {
                            needEngineRefraction = std::none_of(
                                item.PackedConstants.Buffers.begin(), item.PackedConstants.Buffers.end(),
                                [](const auto& b) { return b.Address == ShaderAddress{0, 9}; });
                            break;
                        }
                    }
                    const bool needSkinCB = item.IsSkinned && std::none_of(
                        item.PackedConstants.Buffers.begin(), item.PackedConstants.Buffers.end(),
                        [](const auto& b) { return b.Address == ShaderAddress{0, 10}; });
                    const bool needNonBindlessCBs = !useBindlessGraph ||
                        (useStage1Item && !prepUseBindless && !item.SkipStage1OrDepthPrepass);
                    const FrameScratch::PackedBufferVec* buffersPtr = &item.PackedConstants.Buffers;
                    if (needEngineRefraction || needSkinCB || !needNonBindlessCBs) {
                        scratch.CustomBuffersScratch.clear();
                        for (const auto& b : item.PackedConstants.Buffers) {
                            if (!needNonBindlessCBs &&
                                (b.Address == ShaderAddress{0, 0} || b.Address == ShaderAddress{0, 2})) {
                                continue;
                            }
                            scratch.CustomBuffersScratch.push_back(b);
                        }
                        if (needEngineRefraction) {
                            const glm::vec4 frameData(static_cast<float>(ctx.Width), static_cast<float>(ctx.Height),
                                                      refractionReady ? 1.0f : 0.0f,
                                                      static_cast<float>(static_cast<uint8_t>(item.SurfaceType)));
                            std::vector<uint8_t> bytes(sizeof(frameData), 0);
                            std::memcpy(bytes.data(), &frameData, sizeof(frameData));
                            scratch.CustomBuffersScratch.push_back({"EngineRefraction", ShaderAddress{0, 9}, std::move(bytes)});
                        }
                        if (needSkinCB) {
                            RHI::RHISkinnedDrawConstants skinCB{};
                            skinCB.CurrPaletteOffset = item.SkinCurrPaletteOffset;
                            skinCB.PrevPaletteOffset = item.SkinPrevPaletteOffset;
                            skinCB.JointCount = item.SkinJointCount;
                            skinCB.Flags = item.SkinFlags;
                            std::vector<uint8_t> bytes(sizeof(skinCB), 0);
                            std::memcpy(bytes.data(), &skinCB, sizeof(skinCB));
                            scratch.CustomBuffersScratch.push_back({"SkinnedDrawConstants", ShaderAddress{0, 10}, std::move(bytes)});
                        }
                        buffersPtr = &scratch.CustomBuffersScratch;
                    }
                    const auto& buffers = *buffersPtr;
                    std::array<nri::Descriptor*, 8> inlineBufferCBVs{};
                    std::span<nri::Descriptor*> resolvedBufferCBVs;
                    if (buffers.size() <= inlineBufferCBVs.size()) {
                        resolvedBufferCBVs = std::span<nri::Descriptor*>(inlineBufferCBVs.data(), buffers.size());
                    } else {
                        scratch.OverflowBufferCBVsScratch.assign(buffers.size(), nullptr);
                        resolvedBufferCBVs = scratch.OverflowBufferCBVsScratch;
                    }
                    auto& pendingCBVs = scratch.PendingCBVs;
                    pendingCBVs.clear();
                    size_t ownBufferCount = 0u;
                    for (size_t i = 0; i < buffers.size(); ++i) {
                        const auto& srcBytes = buffers[i].Bytes;
                        uint64_t bytesHash = 14695981039346656037ull;
                        for (uint8_t b : srcBytes) {
                            bytesHash = (bytesHash ^ b) * 1099511628211ull;
                        }
                        const FrameScratch::SharedCustomCBVKey cbvKey{ buffers[i].Address, bytesHash, srcBytes.size() };
                        nri::Descriptor* sharedCBV = nullptr;
                        if (auto cbvIt = sharedCustomCBVs.find(cbvKey); cbvIt != sharedCustomCBVs.end()) {
                            for (const auto& entry : cbvIt->second) {
                                if (entry.Bytes.size() == srcBytes.size() &&
                                    (srcBytes.empty() || std::memcmp(entry.Bytes.data(), srcBytes.data(), srcBytes.size()) == 0)) {
                                    sharedCBV = entry.CBV;
                                    break;
                                }
                            }
                        }
                        if (sharedCBV) {
                            resolvedBufferCBVs[i] = sharedCBV;
                            continue;
                        }
                        if (ownBufferCount >= resource.ConstantBuffers.size()) {
                            resource.ConstantBuffers.resize(ownBufferCount + 1u);
                        }
                        const auto size = (srcBytes.size() + 255u) & ~size_t(255u);
                        auto& buffer = resource.ConstantBuffers[ownBufferCount++];
                        if ((!buffer.IsValid() || buffer.GetDesc().Size < size) &&
                            !buffer.Init(RHIBufferDesc::Constant(size, RHIMemoryLocation::HostUpload, "CustomMaterialBuffer"))) {
                            return false;
                        }
                        if (!buffer.UpdateData(srcBytes.data(), srcBytes.size())) return false;
                        nri::Descriptor* cbv = buffer.GetCBV();
                        resolvedBufferCBVs[i] = cbv;
                        pendingCBVs.push_back({ cbvKey, i, cbv });
                    }
                    if (resource.ConstantBuffers.size() > ownBufferCount) {
                        resource.ConstantBuffers.resize(ownBufferCount);
                    }
                    if (useBindlessGraph || prepUseBindless) {
                        bool needHeapFlush = false;
                        if (!PrepareBindlessCustomParamBlock(
                                generation, bindlessIndices.Tex, bindlessIndices.Smp, item.PackedConstants,
                                !item.TextureRequests.empty(), item.DiagnosticEntity, item.SubmeshIndex,
                                item.StableUUID, item.BindlessParamByteOffset, needHeapFlush)) {
                            return false;
                        }
                        CustomDrawResources::BindlessDrawInstanceRecord instRec{};
                        instRec.Model = item.PushConsts.Model;
                        instRec.DrawMeta = glm::uvec4(
                            item.BindlessParamByteOffset,
                            item.DecalReceiverMask,
                            item.IsSkinned ? 2u : 1u,
                            0u);
                        if (!PrepareBindlessCustomInstanceRecord(
                                instRec, generation.GenerationID, item.DiagnosticEntity, item.SubmeshIndex,
                                item.StableUUID, item.DrawResourceIndex,
                                item.BindlessInstanceRecordByteOffset, needHeapFlush)) {
                            return false;
                        }
                        if (needHeapFlush) {
                            (void)bindlessReg.FlushMaterialHeap();
                        }
                    }
                    if (ctx.Stage1PreOpaqueActive && useStage1Item && prepPipeline && !prepUseBindless) {
                        if ((!resource.DecalReceiverCB.IsValid() || resource.DecalReceiverCB.GetDesc().Size < 256u) &&
                            !resource.DecalReceiverCB.Init(RHIBufferDesc::Constant(256u, RHIMemoryLocation::HostUpload, "CustomDecalReceiverCB"))) {
                            return false;
                        }
                        const glm::uvec4 receiverData(item.DecalReceiverMask, item.IsSkinned ? 2u : 1u, 0u, 0u);
                        if (!resource.DecalReceiverCB.UpdateData(&receiverData, sizeof(receiverData))) return false;
                    }

                    const size_t activeCustomSlot = m_CustomDescriptorRing.GetActiveSlotIndex();
                    auto acquireCustomSet = [&](const RHIPipelineLayout& targetLayout, uint32_t setIdx) -> nri::DescriptorSet* {
                        if (activeCustomSlot >= m_CustomReusableSets.size()) {
                            m_CustomReusableSets.resize(activeCustomSlot + 1u);
                        }
                        auto& bucket = m_CustomReusableSets[activeCustomSlot][CustomSetSlotKey{
                            &targetLayout, generation.GenerationID, setIdx
                        }];
                        if (bucket.Cursor < bucket.Sets.size()) {
                            return bucket.Sets[bucket.Cursor++];
                        }
                        auto* allocated = customPool->AllocateDescriptorSet(targetLayout, setIdx);
                        if (allocated) {
                            bucket.Sets.push_back(allocated);
                            ++bucket.Cursor;
                        }
                        return allocated;
                    };

                    auto populateSets = [&](const RHIPipelineLayout& targetLayout,
                                            const RHIAutoPipelineLayout& targetLayoutDesc,
                                            std::vector<nri::DescriptorSet*>& outSets,
                                            bool targetUsesBindless,
                                            bool forStage1,
                                            bool safePrepassSpace4,
                                            const std::vector<nri::DescriptorSet*>* reuseNonSpace4 = nullptr) -> bool {
                        const bool safePrepassSpace2 = forStage1 || safePrepassSpace4;
                        std::array<nri::DescriptorSet*, 16> inlineSets{};
                        const size_t setCount = targetLayoutDesc.DescriptorSets.size();
                        std::span<nri::DescriptorSet*> setsSpan;
                        if (setCount <= inlineSets.size()) {
                            setsSpan = std::span<nri::DescriptorSet*>(inlineSets.data(), setCount);
                        } else {
                            scratch.OverflowSetsScratch.assign(setCount, nullptr);
                            setsSpan = scratch.OverflowSetsScratch;
                        }
                        for (size_t setIndex = 0; setIndex < setCount; ++setIndex) {
                            const auto& description = targetLayoutDesc.DescriptorSets[setIndex];
                            if (reuseNonSpace4 && description.RegisterSpace != 4u &&
                                !(safePrepassSpace2 && description.RegisterSpace == 2u) &&
                                setIndex < reuseNonSpace4->size()) {
                                setsSpan[setIndex] = (*reuseNonSpace4)[setIndex];
                                continue;
                            }
                            if (description.RegisterSpace == 9u && targetUsesBindless) {
                                (void)bindlessReg.FlushMaterialHeap();
                                const size_t ringSlot = activeCustomSlot;
                                if (ringSlot >= m_CustomSpace9Sets.size()) m_CustomSpace9Sets.resize(ringSlot + 1u);
                                auto& cached = m_CustomSpace9Sets[ringSlot][CustomSetSlotKey{
                                    &targetLayout, generation.GenerationID, static_cast<uint32_t>(setIndex)
                                }];
                                const uint64_t currentResGen = bindlessReg.GetResourceGeneration();
                                const uint64_t currentInitGen = bindlessReg.GetInitGeneration();
                                const RHIResourceHandle currentParamHandle =
                                    bindlessReg.GetMaterialGraphParamHeapBuffer().GetHandle();
                                if (!cached.Set) {
                                    cached.Set = customPool->AllocateDescriptorSet(targetLayout, static_cast<uint32_t>(setIndex));
                                    if (!cached.Set) {
                                        return false;
                                    }
                                    cached.ResourceGeneration = 0ull;
                                    cached.ParamHeapHandle = {};
                                    cached.BindlessInitGeneration = 0ull;
                                }
                                if (cached.ResourceGeneration != currentResGen ||
                                    cached.ParamHeapHandle != currentParamHandle ||
                                    cached.BindlessInitGeneration != currentInitGen) {
                                    if (!bindlessReg.PopulateSpace9DescriptorSet(*customPool, cached.Set)) {
                                        return false;
                                    }
                                    cached.ResourceGeneration = currentResGen;
                                    cached.ParamHeapHandle = currentParamHandle;
                                    cached.BindlessInitGeneration = currentInitGen;
                                }
                                setsSpan[setIndex] = cached.Set;
                                continue;
                            }
                            bool cacheSpace1AfterPopulate = false;
                            CachedSpace1SetKey pendingSpace1Key{};
                            size_t pendingSpace1RingSlot = 0;
                            bool cacheViewSetAfterPopulate = false;
                            FrameScratch::SharedCustomViewSetKey pendingViewSetKey{};
                            const bool isSharedSpace2To5 =
                                description.RegisterSpace >= 2u && description.RegisterSpace <= 5u &&
                                std::none_of(buffers.begin(), buffers.end(), [&](const auto& b) {
                                    return b.Address.RegisterSpace == description.RegisterSpace;
                                }) &&
                                std::none_of(item.TextureRequests.begin(), item.TextureRequests.end(), [&](const auto& t) {
                                    return t.Address.RegisterSpace == description.RegisterSpace;
                                });
                            const bool isSharedBindlessSpace0 =
                                targetUsesBindless &&
                                description.RegisterSpace == 0u &&
                                std::all_of(buffers.begin(), buffers.end(), [](const auto& b) {
                                    return b.Address.RegisterSpace != 0u ||
                                           b.Address.RegisterIndex == 0u ||
                                           b.Address.RegisterIndex == 1u ||
                                           b.Address.RegisterIndex == 2u ||
                                           b.Address.RegisterIndex == 9u;
                                }) &&
                                std::none_of(item.TextureRequests.begin(), item.TextureRequests.end(), [](const auto& t) {
                                    return t.Address.RegisterSpace == 0u;
                                });
                            const nri::Descriptor* space0SceneCBV = nullptr;
                            if (isSharedBindlessSpace0) {
                                for (size_t bi = 0; bi < buffers.size(); ++bi) {
                                    if (buffers[bi].Address == ShaderAddress{0, 1}) {
                                        space0SceneCBV = resolvedBufferCBVs[bi];
                                        break;
                                    }
                                }
                            }
                            if (description.RegisterSpace == 1u && !targetUsesBindless) {
                                pendingSpace1RingSlot = m_CustomDescriptorRing.GetActiveSlotIndex();
                                if (pendingSpace1RingSlot >= m_CustomSpace1Sets.size()) m_CustomSpace1Sets.resize(pendingSpace1RingSlot + 1u);
                                pendingSpace1Key = CachedSpace1SetKey{
                                    generation.GenerationID,
                                    item.TextureOverrideKey,
                                    &targetLayout,
                                    static_cast<uint32_t>(setIndex)
                                };
                                auto existingIt = m_CustomSpace1Sets[pendingSpace1RingSlot].find(pendingSpace1Key);
                                if (existingIt != m_CustomSpace1Sets[pendingSpace1RingSlot].end() && existingIt->second) {
                                    setsSpan[setIndex] = existingIt->second;
                                    continue;
                                }
                                auto* newSet = acquireCustomSet(targetLayout, static_cast<uint32_t>(setIndex));
                                if (!newSet) return false;
                                setsSpan[setIndex] = newSet;
                                cacheSpace1AfterPopulate = true;
                            } else if (isSharedSpace2To5 || isSharedBindlessSpace0) {
                                pendingViewSetKey = FrameScratch::SharedCustomViewSetKey{
                                    &targetLayout,
                                    isSharedBindlessSpace0 ? space0SceneCBV : nullptr,
                                    static_cast<uint32_t>(setIndex),
                                    description.RegisterSpace,
                                    generation.GenerationID,
                                    static_cast<uint8_t>(
                                        (safePrepassSpace2 ? 1u : 0u) |
                                        (safePrepassSpace4 ? 2u : 0u) |
                                        (transparent ? 4u : 0u) |
                                        (refractionReady ? 8u : 0u) |
                                        (supportsFog ? 16u : 0u) |
                                        (forStage1 ? 32u : 0u))
                                };
                                auto existingIt = sharedViewSets.find(pendingViewSetKey);
                                if (existingIt != sharedViewSets.end() && existingIt->second) {
                                    setsSpan[setIndex] = existingIt->second;
                                    continue;
                                }
                                auto* newSet = acquireCustomSet(targetLayout, static_cast<uint32_t>(setIndex));
                                if (!newSet) return false;
                                setsSpan[setIndex] = newSet;
                                cacheViewSetAfterPopulate = true;
                            } else {
                                auto* newSet = acquireCustomSet(targetLayout, static_cast<uint32_t>(setIndex));
                                if (!newSet) return false;
                                setsSpan[setIndex] = newSet;
                            }
                            auto* set = setsSpan[setIndex];
                            std::array<RHIDescriptorPool::RHISingleDescriptorRangeUpdate, 32> inlineUpdates{};
                            auto& overflowUpdates = scratch.OverflowUpdatesScratch;
                            overflowUpdates.clear();
                            size_t updateCount = 0u;
                            for (size_t rangeIndex = 0; rangeIndex < description.Ranges.size(); ++rangeIndex) {
                                const auto& range = description.Ranges[rangeIndex];
                                nri::Descriptor* descriptor = nullptr;
                                const ShaderAddress address{ description.RegisterSpace, range.baseRegisterIndex };
                                if (range.descriptorType == nri::DescriptorType::CONSTANT_BUFFER) {
                                    if (!forStage1 || address != ShaderAddress{0, 9}) {
                                        for (size_t i = 0; i < buffers.size(); ++i) {
                                            if (buffers[i].Address == address) descriptor = resolvedBufferCBVs[i];
                                        }
                                    } else {
                                        descriptor = resource.DecalReceiverCB.GetCBV();
                                    }
                                    if (!descriptor && address == ShaderAddress{3, 0}) descriptor = ctx.LightCBV;
                                    if (!descriptor && address == ShaderAddress{0, 4}) descriptor = ctx.CascadeShadowCBV;
                                    if (!descriptor && address == ShaderAddress{0, 5}) descriptor = ctx.LocalShadowCBV;
                                    if (!descriptor && address == ShaderAddress{0, 6}) descriptor = ctx.ReflectionProbeCBV;
                                    if (!descriptor && address == ShaderAddress{0, 8}) descriptor = ctx.ActiveForwardDDGICBV;
                                    if (!descriptor && address == ShaderAddress{0, 12}) descriptor = ctx.WindCBV;
                                    if (!descriptor && address == ShaderAddress{2, 13}) {
                                        descriptor = safePrepassSpace2 ? ctx.FallbackVSMCBV : ctx.VSMReceiverCBV;
                                    }
                                    if (!descriptor && supportsFog && address == ShaderAddress{0, 7}) {
                                        descriptor = !transparent ? ctx.DisabledFogCBV
                                            : (item.SurfaceType == SurfaceType::Additive ? ctx.AdditiveFogCBV : ctx.TransparentFogCBV);
                                    }
                                } else if (range.descriptorType == nri::DescriptorType::STRUCTURED_BUFFER) {
                                    if (item.IsSkinned && address == ShaderAddress{6, 0}) {
                                        descriptor = ctx.SkinningPaletteSRV;
                                    } else if (item.IsSkinned && address == ShaderAddress{6, 1}) {
                                        descriptor = ctx.MorphDeltaArenaSRV;
                                    } else if (item.IsSkinned && address == ShaderAddress{6, 2}) {
                                        descriptor = ctx.MorphActiveWeightsSRV;
                                    } else if (address.RegisterSpace == 3) {
                                        if (address.RegisterIndex == 1) descriptor = ctx.ClusterHeaderSRV;
                                        else if (address.RegisterIndex == 2) descriptor = ctx.ClusterGridSRV;
                                        else if (address.RegisterIndex == 3) descriptor = ctx.ClusterIndicesSRV;
                                        else if (address.RegisterIndex == 4) descriptor = ctx.ClusterLightsSRV;
                                    } else if (address == ShaderAddress{2, 15}) {
                                        descriptor = safePrepassSpace2 ? ctx.FallbackVSMBufferSRV : ctx.VSMPageTableSRV;
                                    } else if (address == ShaderAddress{2, 16}) {
                                        descriptor = safePrepassSpace2 ? ctx.FallbackVSMBufferSRV : ctx.VSMViewsSRV;
                                    }
                                } else if (range.descriptorType == nri::DescriptorType::TEXTURE) {
                                    for (size_t i = 0; i < item.TextureRequests.size(); ++i) {
                                        if (item.TextureRequests[i].Address == address) descriptor = resource.Textures[i]->GetSRV();
                                    }
                                    if (!descriptor && supportsFog && address.RegisterSpace == 5 && address.RegisterIndex < 5) {
                                        const auto emptyFog = RHIMaterial::GetDefaultEmptyFroxelVolumeTexture();
                                        if (address.RegisterIndex == 2) {
                                            descriptor = ctx.CloudShadowSRV
                                                ? ctx.CloudShadowSRV
                                                : RHIMaterial::GetDefaultWhiteTexture()->GetSRV();
                                        } else if (address.RegisterIndex == 3) {
                                            descriptor = (transparent && ctx.AerialPerspectiveSRV)
                                                ? ctx.AerialPerspectiveSRV
                                                : (emptyFog ? emptyFog->GetSRV() : nullptr);
                                        } else if (address.RegisterIndex == 4) {
                                            descriptor = (transparent && ctx.AerialTransmittanceSRV)
                                                ? ctx.AerialTransmittanceSRV
                                                : (emptyFog ? emptyFog->GetSRV() : nullptr);
                                        } else if (transparent && ctx.UseFog) {
                                            descriptor = address.RegisterIndex == 0 ? ctx.FroxelIntegratedSRV : ctx.FroxelResolvedSRV;
                                        } else {
                                            descriptor = emptyFog ? emptyFog->GetSRV() : nullptr;
                                        }
                                    }
                                    if (!descriptor && address.RegisterSpace == 4) {
                                        if (address.RegisterIndex == 0) descriptor = (!safePrepassSpace4 && ctx.UseGTAO) ? ctx.GTAOResolvedSRV : RHIMaterial::GetDefaultWhiteTexture()->GetSRV();
                                        else if (address.RegisterIndex == 1) descriptor = (!safePrepassSpace4 && ctx.UseGTAO && ctx.OpaqueSceneDepth) ? ctx.OpaqueSceneDepth->GetSRV() : RHIMaterial::GetDefaultWhiteTexture()->GetSRV();
                                        else if (address.RegisterIndex == 6) descriptor = ctx.AreaLightLTC ? ctx.AreaLightLTC->GetSRV() : nullptr;
                                        else if (address.RegisterIndex == 7) descriptor = ctx.UseDDGI ? ctx.DDGIIrradianceSRV : RHIMaterial::GetDefaultWhiteTexture()->GetSRV();
                                        else if (address.RegisterIndex == 8) descriptor = ctx.UseDDGI ? ctx.DDGIDistanceSRV : RHIMaterial::GetDefaultWhiteTexture()->GetSRV();
                                        else if (address.RegisterIndex >= 9 && address.RegisterIndex <= 12) {
                                            const uint32_t probeIdx = address.RegisterIndex - 9u;
                                            const auto& octTex = probeIdx < ctx.ActiveReflectionProbeOctahedrals.size()
                                                ? ctx.ActiveReflectionProbeOctahedrals[probeIdx]
                                                : std::shared_ptr<RHI::RHITexture>{};
                                            auto resolvedOct = (octTex && octTex->IsValid() && !ctx.FeedbackFilter.IsFeedbackTexture(*octTex))
                                                ? octTex : std::shared_ptr<RHI::RHITexture>{};
                                            descriptor = resolvedOct ? resolvedOct->GetSRV() : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
                                        }
                                        else if (address.RegisterIndex == 13) descriptor = (!safePrepassSpace4 && ctx.DecalDBufferBaseColorSRV) ? ctx.DecalDBufferBaseColorSRV : RHIMaterial::GetDefaultTransparentBlackTexture()->GetSRV();
                                        else if (address.RegisterIndex == 14) descriptor = (!safePrepassSpace4 && ctx.DecalDBufferNormalSRV) ? ctx.DecalDBufferNormalSRV : RHIMaterial::GetDefaultTransparentBlackTexture()->GetSRV();
                                        else if (address.RegisterIndex == 15) descriptor = (!safePrepassSpace4 && ctx.DecalDBufferRoughMetalSRV) ? ctx.DecalDBufferRoughMetalSRV : RHIMaterial::GetDefaultTransparentBlackTexture()->GetSRV();
                                        else if (address.RegisterIndex == 16) descriptor = (!safePrepassSpace4 && ctx.UseRTShadows && ctx.RTShadowMaskSRV) ? ctx.RTShadowMaskSRV : RHIMaterial::GetDefaultTransparentBlackTexture()->GetSRV();
                                        else if (address.RegisterIndex >= 2 && address.RegisterIndex < 2u + MaxActiveReflectionProbes) {
                                            const uint32_t probeIdx = address.RegisterIndex - 2u;
                                            const auto& probeTex = probeIdx < ctx.ActiveReflectionProbePrefilters.size()
                                                ? ctx.ActiveReflectionProbePrefilters[probeIdx]
                                                : std::shared_ptr<RHI::RHITexture>{};
                                            auto resolvedProbe = (probeTex && probeTex->IsValid() && !ctx.FeedbackFilter.IsFeedbackTexture(*probeTex))
                                                ? probeTex : RHIMaterial::GetDefaultPrefilterCubemap();
                                            descriptor = resolvedProbe ? resolvedProbe->GetSRV() : nullptr;
                                        }
                                    }
                                    if (!descriptor && address.RegisterSpace == 2) {
                                        if (address.RegisterIndex == 0) descriptor = ctx.IrradianceSRV;
                                        else if (address.RegisterIndex == 1) descriptor = ctx.PrefilterSRV;
                                        else if (address.RegisterIndex == 2) descriptor = ctx.BrdfLUTSRV;
                                        else if (address.RegisterIndex == 3) descriptor = ctx.CascadeShadowSRV;
                                        else if (address.RegisterIndex == 4) descriptor = ctx.LocalShadowSRV;
                                        else if (address.RegisterIndex == 5) descriptor = (!safePrepassSpace2 && refractionReady && ctx.OpaqueSceneColor) ? ctx.OpaqueSceneColor->GetSRV() : RHIMaterial::GetDefaultBlackTexture()->GetSRV();
                                        else if (address.RegisterIndex == 6) descriptor = (!safePrepassSpace2 && refractionReady && ctx.OpaqueSceneDepth) ? ctx.OpaqueSceneDepth->GetSRV() : ctx.CascadeShadowSRV;
                                        else if (address.RegisterIndex == 14) descriptor = safePrepassSpace2 ? ctx.FallbackVSMPhysicalPagesSRV : ctx.VSMPhysicalPagesSRV;
                                    }
                                } else if (range.descriptorType == nri::DescriptorType::SAMPLER) {
                                    descriptor = m_CustomSampler.GetNative();
                                    if (address.RegisterSpace == 2 && address.RegisterIndex == 1) {
                                        descriptor = m_CustomShadowSampler.GetNative();
                                    } else if (address.RegisterSpace == 2 && (address.RegisterIndex == 0 || address.RegisterIndex == 2)) {
                                        descriptor = m_CustomPolicySamplers.at(ShaderSamplerPolicy::LinearClamp).GetNative();
                                    }
                                    for (const auto& sampler : generation.BindingPlan.Samplers) {
                                        if (sampler.Address == address && sampler.Policy != ShaderSamplerPolicy::Default) {
                                            const auto found = m_CustomPolicySamplers.find(sampler.Policy);
                                            if (found == m_CustomPolicySamplers.end()) return false;
                                            descriptor = found->second.GetNative();
                                        }
                                    }
                                }
                                if (!descriptor || range.descriptorNum != 1) return false;
                                if (updateCount < inlineUpdates.size() && overflowUpdates.empty()) {
                                    inlineUpdates[updateCount++] = { static_cast<uint32_t>(rangeIndex), descriptor };
                                } else {
                                    if (overflowUpdates.empty()) {
                                        overflowUpdates.assign(inlineUpdates.begin(), inlineUpdates.begin() + updateCount);
                                    }
                                    overflowUpdates.push_back({ static_cast<uint32_t>(rangeIndex), descriptor });
                                    ++updateCount;
                                }
                            }
                            if (updateCount > 0u) {
                                const std::span<const RHIDescriptorPool::RHISingleDescriptorRangeUpdate> updatesSpan =
                                    overflowUpdates.empty()
                                        ? std::span<const RHIDescriptorPool::RHISingleDescriptorRangeUpdate>(inlineUpdates.data(), updateCount)
                                        : std::span<const RHIDescriptorPool::RHISingleDescriptorRangeUpdate>(overflowUpdates.data(), overflowUpdates.size());
                                if (!customPool->UpdateSingleDescriptorRanges(set, updatesSpan)) {
                                    return false;
                                }
                            }
                            if (cacheSpace1AfterPopulate) {
                                m_CustomSpace1Sets[pendingSpace1RingSlot][pendingSpace1Key] = set;
                            }
                            if (cacheViewSetAfterPopulate) {
                                sharedViewSets[pendingViewSetKey] = set;
                                if (targetUsesBindless && description.RegisterSpace == 0u) {
                                    ++m_LastBindlessCustomSpace0Updates;
                                }
                            }
                        }
                        outSets.assign(setsSpan.begin(), setsSpan.end());
                        return true;
                    };

                    if (!populateSets(*customLayout, customLayoutDesc, resource.Sets, useBindlessGraph, false, false)) {
                        return false;
                    }
                    if (!useStage1Item && !transparent && ctx.UseGTAO &&
                        (useBindlessGraph ? generation.HasBindlessNormalPass : generation.HasNormalPass) &&
                        item.DepthWrite && item.SurfaceType < SurfaceType::Transparent) {
                        if (!populateSets(*customLayout, customLayoutDesc, resource.Stage1Sets, useBindlessGraph, false, true, &resource.Sets)) {
                            return false;
                        }
                    }
                    if (useStage1Item) {
                        if (prepPipeline && prepLayout && prepLayoutDesc) {
                            const bool reuseMainSets = !ctx.Stage1PreOpaqueActive &&
                                prepLayout.get() == customLayout.get() &&
                                prepUseBindless == useBindlessGraph;
                            if (!populateSets(*prepLayout, *prepLayoutDesc, resource.Stage1Sets, prepUseBindless,
                                    ctx.Stage1PreOpaqueActive, true, reuseMainSets ? &resource.Sets : nullptr)) {
                                return false;
                            }
                            resource.Stage1Pipeline = prepPipeline;
                            resource.Stage1Layout = prepLayout.get();
                            resource.Stage1UsesBindless = prepUseBindless;
                            if (prepUseBindless && generation.HasBindlessIndirectVS) {
                                resource.Stage1BindlessIndirectPipeline = ctx.Stage1PreOpaqueActive
                                    ? CreateCustomReceiverPrepPipeline(
                                          generation, ctx.DepthFormat, ctx.SampleCount, item.CullMode,
                                          ctx.ReverseWinding, false, true, true)
                                    : CreateCustomDepthOnlyPipeline(
                                          generation, ctx.DepthFormat, ctx.SampleCount, item.SurfaceType,
                                          item.CullMode, ctx.ReverseWinding, false, true, true);
                            }
                            resource.Stage1PipelineLease = ctx.Device->GetResources().AcquireNative(prepPipeline);
                            if (!resource.Stage1PipelineLease.IsLive()) return false;
                            if (ctx.Stage1PreOpaqueActive && !prepUseBindless &&
                                !graph.DeclareRead(kStage1PassName, resource.DecalReceiverCB.GetCBV())) {
                                return false;
                            }
                            for (nri::Descriptor* cbv : resolvedBufferCBVs) {
                                if (cbv && declaredStage1Reads.insert(cbv).second &&
                                    !graph.DeclareRead(kStage1PassName, cbv)) {
                                    return false;
                                }
                            }
                            for (auto* set : resource.Stage1Sets) {
                                if (declaredStage1Reads.insert(set).second && !graph.DeclareRead(kStage1PassName, set)) {
                                    return false;
                                }
                            }
                        } else if (!ctx.Stage1PreOpaqueActive) {
                            item.SkipStage1OrDepthPrepass = true;
                        } else {
                            if (!ctx.Stage1CreateBuiltinPipeline) return false;
                            nri::Pipeline* stage1FallbackPipe = ctx.Stage1CreateBuiltinPipeline(
                                ctx.DepthFormat, ctx.SampleCount, item.CullMode, ctx.ReverseWinding, item.IsSkinned);
                            if (!stage1FallbackPipe) return false;
                            auto& materialDraws = ActiveMaterialDraws();
                            if (m_MaterialDrawCursor == materialDraws.size()) {
                                auto fbRes = std::make_unique<MaterialDrawResources>();
                                if (!fbRes->Constants.Init(RHIBufferDesc::Constant(sizeof(RHIMaterialConstants), RHIMemoryLocation::HostUpload, "MaterialConstants"))) {
                                    return false;
                                }
                                fbRes->Set = ctx.ForwardDescriptorPool->AllocateDescriptorSet(*ctx.ForwardPipelineLayout, 0);
                                if (!fbRes->Set) return false;
                                materialDraws.push_back(std::move(fbRes));
                            }
                            item.Stage1FallbackBuiltinResourceIndex = static_cast<uint32_t>(m_MaterialDrawCursor);
                            auto& fbRes = *materialDraws[m_MaterialDrawCursor++];
                            if (!PopulateBuiltinMaterialResource(
                                    item.Surface, fbRes, false, builtinCtx, &item.PushConsts,
                                    0.0f, item.LODDitherParams, item.DecalReceiverMask, item.IsSkinned, item.LightChannelMask)) {
                                return false;
                            }
                            resource.Stage1UsesFallback = true;
                            item.Stage1PreparedPipeline = stage1FallbackPipe;
                            item.Stage1PipelineLease = ctx.Device->GetResources().AcquireNative(stage1FallbackPipe);
                            if (!item.Stage1PipelineLease.IsLive() ||
                                !graph.DeclareRead(kStage1PassName, fbRes.Constants.GetCBV()) ||
                                (declaredStage1Reads.insert(fbRes.Set).second && !graph.DeclareRead(kStage1PassName, fbRes.Set))) {
                                return false;
                            }
                        }
                    }

                    item.UseBindlessMaterialGraph = useBindlessGraph;
                    item.PreparedPipeline = pipeline;
                    item.PipelineLease = ctx.Device->GetResources().AcquireNative(pipeline);
                    if (!item.HandledByVisibilityBuffer) {
                        if (useBindlessGraph) {
                            if (ctx.AnyBindlessGraphDraws) *ctx.AnyBindlessGraphDraws = true;
                            if (ctx.BindlessGraphDrawCount) ++(*ctx.BindlessGraphDrawCount);
                        } else if (ctx.EnableBindlessMaterials && item.Surface.Evaluation == SurfaceEvaluation::MaterialGraph) {
                            if (ctx.BindlessGraphFallbackCount) ++(*ctx.BindlessGraphFallbackCount);
                        }
                    }
                    for (nri::Descriptor* cbv : resolvedBufferCBVs) {
                        if (cbv && declaredMainReads.insert(cbv).second &&
                            !graph.DeclareRead(passName, cbv)) {
                            return false;
                        }
                    }
                    for (auto* set : resource.Sets) {
                        if (declaredMainReads.insert(set).second && !graph.DeclareRead(passName, set)) return false;
                    }
                    if (!item.PipelineLease.IsLive()) return false;
                    for (const auto& pending : pendingCBVs) {
                        sharedCustomCBVs[pending.Key].push_back({ buffers[pending.BufferIndex].Bytes, pending.CBV });
                    }
                    return true;
                };

                const size_t savedCustomCursor = m_CustomDrawCursor;
                const size_t savedMaterialCursor = m_MaterialDrawCursor;
                customReady = prepareCustom(false);
                if (!customReady && ctx.EnableBindlessMaterials && item.CustomGeneration->HasBindlessPass && graph.GetError().empty()) {
                    m_CustomDrawCursor = savedCustomCursor;
                    m_MaterialDrawCursor = savedMaterialCursor;
                    customReady = prepareCustom(true);
                }
                if (!customReady) {
                    m_CustomDrawCursor = savedCustomCursor;
                    m_MaterialDrawCursor = savedMaterialCursor;
                }
                if (!customReady) {
                    if (!graph.GetError().empty()) {
                        if (outError) *outError = graph.GetError();
                        return false;
                    }
                    item.UseCustomShader = false;
                    item.Surface.Valid = true;
                    item.Surface.Fallback = true;
                    item.Surface.Evaluation = SurfaceEvaluation::BuiltIn;
                    item.Surface.ShaderGeneration = 0;
                    item.Surface.UnsupportedFeatures = 0;
                    item.Surface.Generation = item.BaseSurfaceGeneration;
                    item.Surface.Diagnostic = "CUSTOM_DRAW_FALLBACK: pipeline/resource preparation failed; using built-in material";
                    const auto entity = static_cast<uint32_t>(item.DiagnosticEntity);
                    m_MaterialDiagnostics[entity] = item.Surface.Diagnostic;
                    if (auto feedback = m_MaterialFeedback.find(entity); feedback != m_MaterialFeedback.end()) {
                        feedback->second.Generation = 0;
                    }
                }
            }
            if (customReady) continue;

            const bool sssMRT = ctx.UseSSS && item.SurfaceType < SurfaceType::Transparent;
            const bool mainDepthWrite = useStage1Item ? false : item.DepthWrite;
            const bool mainStage1Equal = useStage1Item;
            nri::Pipeline* needed =
                (!useStage1Item && !enablePDO && !item.IsSkinned && !ctx.ReverseWinding && !reflectionMRT && !sssMRT && ctx.SceneTargetFormat == nri::Format::RGBA16_SFLOAT &&
                 item.SurfaceType == Kite::SurfaceType::Opaque && item.CullMode == Kite::CullMode::None && item.DepthWrite &&
                 ctx.SampleCount == 1 && ctx.DefaultPipelineHDR)
                    ? ctx.DefaultPipelineHDR
                    : (!useStage1Item && !enablePDO && !item.IsSkinned && !ctx.ReverseWinding && !reflectionMRT && !sssMRT && ctx.SceneTargetFormat == nri::Format::RGBA8_UNORM &&
                       item.SurfaceType == Kite::SurfaceType::Opaque && item.CullMode == Kite::CullMode::None && item.DepthWrite &&
                       ctx.SampleCount == 1 && ctx.DefaultPipelineSDR)
                        ? ctx.DefaultPipelineSDR
                        : ctx.CreateBuiltinPipeline(ctx.SceneTargetFormat, ctx.DepthFormat, ctx.SampleCount,
                              item.SurfaceType, item.CullMode, mainDepthWrite,
                              reflectionMRT && item.SurfaceType < SurfaceType::Transparent, ctx.ReverseWinding, sssMRT, item.IsSkinned,
                              mainStage1Equal, enablePDO);

            if (!needed) {
                if (outError) *outError = "built-in pipeline creation failed";
                return false;
            }
            nri::Pipeline* neededStage1 = nullptr;
            if (useStage1Item) {
                if (ctx.Stage1PreOpaqueActive) {
                    if (!ctx.Stage1CreateBuiltinPipeline ||
                        !(neededStage1 = ctx.Stage1CreateBuiltinPipeline(
                              ctx.DepthFormat, ctx.SampleCount, item.CullMode, ctx.ReverseWinding, item.IsSkinned))) {
                        if (outError) *outError = "built-in Stage 1 receiver prep pipeline creation failed";
                        return false;
                    }
                } else if (ctx.DepthPrepassActive) {
                    if (!ctx.DepthOnlyCreateBuiltinPipeline ||
                        !(neededStage1 = ctx.DepthOnlyCreateBuiltinPipeline(
                              ctx.DepthFormat, ctx.SampleCount, item.CullMode, ctx.ReverseWinding, item.IsSkinned))) {
                        if (outError) *outError = "built-in depth prepass pipeline creation failed";
                        return false;
                    }
                }
            }
            const MaterialDedupeKey dedupeKey = MakeMaterialDedupeKey(item, refractionReady);
            if (const auto cached = builtinCache.find(dedupeKey); cached != builtinCache.end()) {
                item.DrawResourceIndex = cached->second.DrawResourceIndex;
                for (size_t slot = 0; slot < cached->second.Textures.size(); ++slot) {
                    item.Surface.Textures[slot].Native = cached->second.Textures[slot];
                }
                item.Surface.TextureFlags = cached->second.FinalTextureFlags;
                item.Surface.Generation = cached->second.FinalizedGeneration;
                if (cached->second.Fallback && item.Surface.Diagnostic.empty()) {
                    item.Surface.Fallback = true;
                    item.Surface.Diagnostic = cached->second.Diagnostic;
                }
                item.PreparedPipeline = needed;
                item.PipelineLease = ctx.Device->GetResources().AcquireNative(needed);
                if (!item.PipelineLease.IsLive()) {
                    if (outError) *outError = "pipeline lease expired";
                    return false;
                }
                if (useStage1Item) {
                    const auto& cachedRes = *ActiveMaterialDraws()[item.DrawResourceIndex];
                    item.Stage1PreparedPipeline = neededStage1;
                    item.Stage1PipelineLease = ctx.Device->GetResources().AcquireNative(neededStage1);
                    if (!item.Stage1PipelineLease.IsLive() ||
                        !graph.DeclareRead(kStage1PassName, cachedRes.Constants.GetCBV()) ||
                        (declaredStage1Reads.insert(cachedRes.Set).second && !graph.DeclareRead(kStage1PassName, cachedRes.Set))) {
                        if (outError) *outError = graph.GetError().empty() ? "Stage 1 cached pipeline/resource lease failed" : graph.GetError();
                        return false;
                    }
                }
                continue;
            }

            auto& materialDraws = ActiveMaterialDraws();
            if (m_MaterialDrawCursor == materialDraws.size()) {
                auto resource = std::make_unique<MaterialDrawResources>();
                if (!resource->Constants.Init(RHIBufferDesc::Constant(sizeof(RHIMaterialConstants), RHIMemoryLocation::HostUpload, "MaterialConstants"))) {
                    if (outError) *outError = "material constant buffer init failed";
                    return false;
                }
                resource->Set = ctx.ForwardDescriptorPool->AllocateDescriptorSet(*ctx.ForwardPipelineLayout, 0);
                if (!resource->Set) {
                    KITE_CORE_ERROR("Material descriptor capacity exhausted; view rejected.");
                    if (outError) *outError = "material descriptor capacity exhausted";
                    return false;
                }
                materialDraws.push_back(std::move(resource));
            }
            item.DrawResourceIndex = static_cast<uint32_t>(m_MaterialDrawCursor);
            auto& resource = *materialDraws[m_MaterialDrawCursor++];
            if (!PopulateBuiltinMaterialResource(item.Surface, resource, refractionReady, builtinCtx, &item.PushConsts, item.SubsurfaceObjectKey, item.LODDitherParams, item.DecalReceiverMask, item.IsSkinned, item.LightChannelMask)) {
                if (outError) *outError = "built-in material descriptor update failed";
                return false;
            }
            item.PreparedPipeline = needed;
            item.PipelineLease = ctx.Device->GetResources().AcquireNative(needed);
            if (!item.PipelineLease.IsLive() ||
                !graph.DeclareRead(passName, resource.Constants.GetCBV()) ||
                (declaredMainReads.insert(resource.Set).second && !graph.DeclareRead(passName, resource.Set))) {
                if (outError) *outError = graph.GetError();
                return false;
            }
            if (useStage1Item) {
                item.Stage1PreparedPipeline = neededStage1;
                item.Stage1PipelineLease = ctx.Device->GetResources().AcquireNative(neededStage1);
                if (!item.Stage1PipelineLease.IsLive() ||
                    !graph.DeclareRead(kStage1PassName, resource.Constants.GetCBV()) ||
                    (declaredStage1Reads.insert(resource.Set).second && !graph.DeclareRead(kStage1PassName, resource.Set))) {
                    if (outError) *outError = graph.GetError().empty() ? "Stage 1 pipeline/resource lease failed" : graph.GetError();
                    return false;
                }
            }
            builtinCache.emplace(dedupeKey, CachedBuiltinSlot{
                item.DrawResourceIndex, item.Surface.Fallback, item.Surface.Diagnostic,
                resource.Textures, item.Surface.TextureFlags, item.Surface.Generation});
        }
        return true;
    }

    bool SceneDrawListBuilder::PrepareExternalBuiltinMaterial(RenderGraph& graph,
                                                              const RenderMaterialData& matData,
                                                              const SceneDrawPrepareContext& ctx,
                                                              uint32_t& outDrawResourceIndex,
                                                              ResolvedSurface& outSurface,
                                                              RHI::RHIObjectPushConstants& outPushConsts,
                                                              std::string* outError) {
        if (!ctx.Device || !ctx.ForwardPipelineLayout || !ctx.ForwardDescriptorPool || !ctx.MaterialTextures) {
            if (outError) *outError = "invalid scene draw preparation context";
            return false;
        }
        BuiltinMaterialBindContext builtinCtx;
        builtinCtx.MaterialTextures = ctx.MaterialTextures;
        builtinCtx.FeedbackFilter = ctx.FeedbackFilter;
        builtinCtx.ForwardDescriptorPool = ctx.ForwardDescriptorPool;
        builtinCtx.IrradianceSRV = ctx.IrradianceSRV;
        builtinCtx.PrefilterSRV = ctx.PrefilterSRV;
        builtinCtx.BrdfLUTSRV = ctx.BrdfLUTSRV;
        builtinCtx.OpaqueSceneColor = ctx.OpaqueSceneColor;
        builtinCtx.OpaqueSceneDepth = ctx.OpaqueSceneDepth;
        builtinCtx.CascadeShadowSRV = ctx.CascadeShadowSRV;
        builtinCtx.LocalShadowSRV = ctx.LocalShadowSRV;
        builtinCtx.Width = ctx.Width;
        builtinCtx.Height = ctx.Height;

        outSurface = MaterialResolver::Resolve(matData);
        if (!outSurface.Valid) {
            outSurface = ResolvedSurface{};
            outSurface.Valid = true;
            outSurface.Fallback = true;
        }
        outPushConsts = RHI::RHIObjectPushConstants{};
        outSurface.ApplyToPushConstants(outPushConsts);

        auto& materialDraws = ActiveMaterialDraws();
        if (m_MaterialDrawCursor == materialDraws.size()) {
            auto resource = std::make_unique<MaterialDrawResources>();
            if (!resource->Constants.Init(RHIBufferDesc::Constant(
                    sizeof(RHIMaterialConstants), RHIMemoryLocation::HostUpload, "ExternalFoliageMaterialConstants"))) {
                if (outError) *outError = "material constant buffer init failed";
                return false;
            }
            resource->Set = ctx.ForwardDescriptorPool->AllocateDescriptorSet(*ctx.ForwardPipelineLayout, 0);
            if (!resource->Set) {
                if (outError) *outError = "material descriptor capacity exhausted";
                return false;
            }
            materialDraws.push_back(std::move(resource));
        }

        outDrawResourceIndex = static_cast<uint32_t>(m_MaterialDrawCursor);
        auto& resource = *materialDraws[m_MaterialDrawCursor++];
        if (!PopulateBuiltinMaterialResource(
                outSurface, resource, false, builtinCtx, &outPushConsts, 0.0f,
                glm::vec4(0.0f), 0xFFFFFFFFu, false, 0xFFFFFFFFu)) {
            if (outError) *outError = "external builtin material descriptor update failed";
            return false;
        }
        if (!graph.DeclareRead("OpaqueAndSky", resource.Constants.GetCBV()) ||
            !graph.DeclareRead("OpaqueAndSky", resource.Set)) {
            if (outError) *outError = graph.GetError();
            return false;
        }
        if ((ctx.Stage1PreOpaqueActive || ctx.DepthPrepassActive) && outSurface.DepthWrite) {
            const std::string_view kStage1PassName = ctx.Stage1PreOpaqueActive
                ? std::string_view("PreOpaqueReceiverPrep")
                : std::string_view("ForwardDepthPrepass");
            if (!graph.DeclareRead(kStage1PassName, resource.Constants.GetCBV()) ||
                !graph.DeclareRead(kStage1PassName, resource.Set)) {
                if (outError) *outError = graph.GetError();
                return false;
            }
        }
        return true;
    }

} // namespace Kite::Passes
