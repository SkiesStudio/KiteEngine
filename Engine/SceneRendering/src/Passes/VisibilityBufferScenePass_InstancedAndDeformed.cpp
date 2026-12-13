#include "VisibilityBufferScenePassInternal.hpp"
#include "GraphDisplacementMaps.hpp"
#include "../DAGAdmission.hpp"
#include <Kite/MaterialTextureCache.hpp>
#include "VisibilityDetailNormal.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <unordered_set>

namespace Kite::Passes {
    using namespace Kite::RHI;
    using namespace Kite::Passes::Detail;

    namespace {
        CullMode ResolveGraphCullMode(const MaterialGraphReadyGeneration& gen,
                                      std::span<const RenderGraphTextureOverride> texOverrides,
                                      std::span<const RenderProceduralTextureOverride> procOverrides) {
            if (!gen.Program.Graph.Warnings.empty() ||
                HasUnresolvedGraphResourceWarnings(gen, texOverrides, procOverrides)) {
                return CullMode::None;
            }
            if (gen.Program.CullMode == "Back") return CullMode::Back;
            if (gen.Program.CullMode == "Front") return CullMode::Front;
            return CullMode::None;
        }

        SurfaceType ResolveGraphSurfaceType(const MaterialGraphReadyGeneration& gen) {
            if (gen.Program.SurfaceType == "Cutout" || gen.Program.SurfaceType == "AlphaCutout") return SurfaceType::Cutout;
            if (gen.Program.SurfaceType == "Transparent") return SurfaceType::Transparent;
            if (gen.Program.SurfaceType == "Additive") return SurfaceType::Additive;
            return SurfaceType::Opaque;
        }
    } // namespace

    RenderPassResult VisibilityBufferScenePass::ConfigureDeformedAndSplineMeshes(const RenderPassContext& context) {
        if (!m_Binding.has_value() || !context.World || !m_Binding->FrameState) {
            return {};
        }
        const auto& fs = *m_Binding->FrameState;
        auto& dev = RHIDevice::Get();
        std::unordered_map<std::string, std::string> tmpGraphFingerprints;

        auto configureDeformedMat = [&](const RenderMaterialData& matDesc) -> RenderPassResult {
            if (matDesc.UseCustomShader && !matDesc.UseMaterialGraph) return {};
            SurfaceType surf = SurfaceType::Opaque;
            CullMode cull = CullMode::None;
            if (matDesc.UseMaterialGraph) {
                std::shared_ptr<const MaterialGraphReadyGeneration> mgGen;
                if (fs.ViewOverrides && fs.ViewOverrides->MaterialGraphGenerationOverride) {
                    mgGen = std::static_pointer_cast<const MaterialGraphReadyGeneration>(
                        fs.ViewOverrides->MaterialGraphGenerationOverride);
                } else if (fs.ProgramCache && !matDesc.MaterialPath.empty()) {
                    mgGen = fs.ProgramCache->SelectMaterialGraph(
                        matDesc.MaterialPath, dev, tmpGraphFingerprints, matDesc.GraphPermutationKey).Generation;
                }
                if (mgGen && mgGen->DeviceEpoch == dev.GetEpoch() && mgGen->Native) {
                    surf = ResolveGraphSurfaceType(*mgGen);
                    cull = ResolveGraphCullMode(*mgGen, matDesc.GraphTextureOverrides, matDesc.ProceduralTextureOverrides);
                }
            } else if (const auto& rhiMat = matDesc.RHIMaterialAsset) {
                surf = rhiMat->GetSurfaceType();
                cull = rhiMat->GetDesc().CullMode;
            }
            if (surf != SurfaceType::Opaque && surf != SurfaceType::Cutout) return {};
            const uint32_t cullIdx = BucketIndexForSurfaceAndCull(surf, cull);
            if (cullIdx < m_DeformedCullers.size()) {
                if (!EnsureDeformedCullerInitialized(cullIdx)) {
                    return RenderPassResult::Failed("VisBufferDAGSelect: failed initializing deformed cluster culler");
                }
                m_DeclaredDeformedCullMask |= (1u << cullIdx);
            }
            return {};
        };

        for (size_t skinIdx = 0u; skinIdx < context.World->Skins.size(); ++skinIdx) {
            if (skinIdx >= fs.DeformedSkinSlice.SkinAllocations.size() ||
                !fs.DeformedSkinSlice.SkinAllocations[skinIdx].Valid) {
                continue;
            }
            const auto& skin = context.World->Skins[skinIdx];
            if (!skin.Visible || !skin.NativeView || !skin.NativeView->IsValid()) continue;
            if (skin.SubmeshMaterials.empty()) {
                if (const auto r = configureDeformedMat(RenderMaterialData{}); !r) return r;
            } else {
                if (const auto r = configureDeformedMat(skin.SubmeshMaterials[0]); !r) return r;
            }
        }

        for (size_t mi = 0u; mi < context.World->Meshes.size(); ++mi) {
            if (mi >= fs.DeformedSkinSlice.SplineMeshAllocations.size() ||
                !fs.DeformedSkinSlice.SplineMeshAllocations[mi].Valid) {
                continue;
            }
            const auto& matDesc = context.World->GetMaterialRecord(context.World->Meshes[mi]);
            if (const auto r = configureDeformedMat(matDesc); !r) return r;
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::ConfigureInstancedBatches(const RenderPassContext& context) {
        if (!m_Binding.has_value() || !context.World || !m_Binding->FrameState) {
            return {};
        }
        auto& b = *m_Binding;
        auto& dev = RHIDevice::Get();
        std::unordered_map<std::string, std::string> tmpGraphFingerprints;

        for (const auto& batch : context.World->InstancedBatches) {
            if (!batch.Visible || !batch.EnableNanite || !batch.NativeView || !batch.NativeView->IsValid() ||
                !batch.Instances || batch.Instances->empty()) {
                continue;
            }
            const auto& matRec = batch.Material;
            if (matRec.UseCustomShader && !matRec.UseMaterialGraph) continue;

            SurfaceType surf = SurfaceType::Opaque;
            CullMode cull = CullMode::None;
            std::shared_ptr<const MaterialGraphReadyGeneration> mgGen;
            if (matRec.UseMaterialGraph) {
                if (b.FrameState->ViewOverrides && b.FrameState->ViewOverrides->MaterialGraphGenerationOverride) {
                    mgGen = std::static_pointer_cast<const MaterialGraphReadyGeneration>(
                        b.FrameState->ViewOverrides->MaterialGraphGenerationOverride);
                } else if (b.FrameState->ProgramCache && !matRec.MaterialPath.empty()) {
                    mgGen = b.FrameState->ProgramCache->SelectMaterialGraph(
                        matRec.MaterialPath, dev, tmpGraphFingerprints, matRec.GraphPermutationKey).Generation;
                }
                if (mgGen && mgGen->DeviceEpoch == dev.GetEpoch() && mgGen->Native) {
                    surf = ResolveGraphSurfaceType(*mgGen);
                    cull = ResolveGraphCullMode(*mgGen, matRec.GraphTextureOverrides, matRec.ProceduralTextureOverrides);
                }
            } else {
                const ResolvedSurface resolved = MaterialResolver::Resolve(matRec);
                surf = resolved.Surface;
                cull = resolved.Cull;
            }

            if (surf != SurfaceType::Opaque && surf != SurfaceType::Cutout) continue;

            const bool isSpecializedGraphSlot =
                matRec.UseMaterialGraph &&
                mgGen && mgGen->DeviceEpoch == dev.GetEpoch() && mgGen->Native &&
                mgGen->Native->HasVisMaterialEvalPass &&
                ((mgGen->Native->HasVisWPOPass && mgGen->Native->VisWPORasterVSBytecode.IsValid()) ||
                 (surf == SurfaceType::Cutout && mgGen->Native->HasVisCutoutPass &&
                  mgGen->Native->VisCutoutGraphPSBytecode.IsValid())) &&
                mgGen->Program.Graph.Warnings.empty() &&
                !HasUnresolvedGraphResourceWarnings(*mgGen, matRec.GraphTextureOverrides, matRec.ProceduralTextureOverrides);

            if (isSpecializedGraphSlot) {
                const uint32_t h32 = mgGen->Native->VisMaterialEvalLayoutHash32;
                uint32_t slot = UINT32_MAX;
                for (uint32_t w = 0u; w < kMaxActiveWPOPassSlots; ++w) {
                    if ((m_DeclaredWPOMask & (1u << w)) != 0u) {
                        if (m_ActiveWPOSlots[w].LayoutHash32 == h32 &&
                            m_ActiveWPOSlots[w].Cull == cull) {
                            slot = w;
                            break;
                        }
                    } else if (slot == UINT32_MAX) {
                        slot = w;
                    }
                }
                if (slot != UINT32_MAX) {
                    if (!EnsureWPOCullerInitialized(slot)) {
                        return RenderPassResult::Failed(
                            "VisBufferDAGSelect: failed initializing specialized MaterialGraph culler for instanced batch");
                    }
                    m_ActiveWPOSlots[slot] = {
                        h32,
                        cull,
                        mgGen->Native->HasVisWPOPass ? mgGen->Native->VisWPORasterVSBytecode : RHI::RHIShaderBytecode{},
                        mgGen->Native->HasVisWPOPass ? mgGen->Native->VisWPOMeshMSBytecode : RHI::RHIShaderBytecode{},
                        (surf == SurfaceType::Cutout) ? mgGen->Native->VisCutoutGraphPSBytecode : RHI::RHIShaderBytecode{},
                        (surf == SurfaceType::Cutout) ? mgGen->Native->VisCutoutMeshGraphPSBytecode : RHI::RHIShaderBytecode{}
                    };
                    m_DeclaredWPOMask |= (1u << slot);
                }
                continue;
            }

            if (surf == SurfaceType::Cutout && matRec.UseMaterialGraph) continue;
            const uint32_t cullIdx = BucketIndexForSurfaceAndCull(surf, cull);
            if (!EnsureCullerInitialized(cullIdx)) {
                return RenderPassResult::Failed(
                    "VisBufferDAGSelect: failed initializing cluster culler for instanced batch");
            }
            m_DeclaredCullMask |= (1u << cullIdx);
        }
        return {};
    }

    RenderPassResult VisibilityBufferScenePass::PrepareInstancedBatches(
        const RenderPassContext& context,
        bool useMeshShaderForFrame,
        bool cutoutRasterReady,
        Kite::Detail::DAGAdmission& capacity,
        std::vector<DAGInstanceInput>& dagInputs,
        std::vector<GPUInstanceBucketPatch>& bucketPatches,
        uint32_t& eligibleCount,
        uint32_t& fallbackCount,
        uint32_t& visBindlessGraphCount) {
        if (!m_Binding.has_value() || !context.World || !m_Binding->FrameState) {
            return {};
        }
        auto& b = *m_Binding;
        auto& fs = *b.FrameState;
        auto& reg = RHIBindlessRegistry::Get();
        auto& dev = RHIDevice::Get();

        fs.HandledInstancedBatches.assign(context.World->InstancedBatches.size(), 0u);
        if (context.World->InstancedBatches.empty() || !b.EffectiveRoute) {
            return {};
        }

        std::unordered_map<std::string, std::string> tmpGraphFingerprints;
        for (size_t bi = 0u; bi < context.World->InstancedBatches.size(); ++bi) {
            if (bi >= fs.InstanceSlice.WorldInstancedBatchRanges.size()) break;
            const auto& batch = context.World->InstancedBatches[bi];
            const auto& range = fs.InstanceSlice.WorldInstancedBatchRanges[bi];
            if (!batch.Visible || !batch.EnableNanite || !batch.NativeView || !batch.NativeView->IsValid() ||
                range.InstanceCount == 0u || !range.ArenaHandle.Valid || range.ArenaHandle.IndexCount == 0u ||
                range.FirstInstance + range.InstanceCount > fs.InstanceSlice.InstanceCount) {
                continue;
            }

            const auto& matRec = batch.Material;
            if (matRec.UseCustomShader && !matRec.UseMaterialGraph) {
                ++fallbackCount;
                continue;
            }

            std::shared_ptr<const MaterialGraphReadyGeneration> mgGen;
            ResolvedShaderSurface resolvedGraph{};
            bool hasGraphSurface = false;
            ResolvedSurface resolvedBuiltin{};

            SurfaceType batchSurfType = SurfaceType::Opaque;
            CullMode batchCull = CullMode::None;
            bool isSupportedBindlessGraph = false;
            bool isSSS = false;

            if (matRec.UseMaterialGraph) {
                if (fs.ViewOverrides && fs.ViewOverrides->MaterialGraphGenerationOverride) {
                    mgGen = std::static_pointer_cast<const MaterialGraphReadyGeneration>(
                        fs.ViewOverrides->MaterialGraphGenerationOverride);
                } else if (fs.ProgramCache && !matRec.MaterialPath.empty()) {
                    mgGen = fs.ProgramCache->SelectMaterialGraph(
                        matRec.MaterialPath, dev, tmpGraphFingerprints, matRec.GraphPermutationKey).Generation;
                }
                if (mgGen && mgGen->DeviceEpoch == dev.GetEpoch() && mgGen->Native) {
                    ResolvedSurface baseSurface{};
                    baseSurface.Surface = ResolveGraphSurfaceType(*mgGen);
                    baseSurface.Cull = ResolveGraphCullMode(*mgGen, matRec.GraphTextureOverrides, matRec.ProceduralTextureOverrides);
                    baseSurface.RenderQueue = (baseSurface.Surface == SurfaceType::Transparent) ? 3000
                        : (baseSurface.Surface == SurfaceType::Additive) ? 3100
                        : (baseSurface.Surface == SurfaceType::Cutout) ? 2450 : 2000;

                    MaterialGraphInstance mgInst{};
                    for (const auto& ov : matRec.GraphOverrides) {
                        MaterialValue mv{};
                        mv.Type = static_cast<MaterialValueType>(ov.Type);
                        const size_t count = static_cast<size_t>(ov.Type) + 1u;
                        mv.Components.assign(ov.Value.begin(), ov.Value.begin() + count);
                        mgInst.Overrides.emplace(ov.Name, std::move(mv));
                    }
                    EngineMaterialValues engineVals{};
                    engineVals.Time = b.TimeParams.x;
                    engineVals.PrevTime = b.TimeParams.y;
                    auto variant = MaterialGraphRuntime::ResolveSurface(
                        *mgGen, baseSurface, mgInst, engineVals,
                        matRec.ProceduralTextureOverrides, matRec.GraphTextureOverrides);
                    if (auto* gSurf = std::get_if<ResolvedShaderSurface>(&variant); gSurf && !gSurf->Surface.Fallback) {
                        resolvedGraph = std::move(*gSurf);
                        hasGraphSurface = true;
                        batchSurfType = resolvedGraph.Surface.Surface;
                        batchCull = resolvedGraph.Surface.Cull;
                        isSSS = fs.UseSSS && resolvedGraph.Surface.SubsurfaceEnabled && resolvedGraph.Surface.SubsurfaceRadius > 0.0f;
                        isSupportedBindlessGraph =
                            mgGen->Native->HasVisMaterialEvalPass &&
                            mgGen->Native->VisMaterialEvalCSBytecode.IsValid() &&
                            mgGen->Native->VisMaterialEvalLayoutHash32 != 0u &&
                            mgGen->Native->BindlessMinRequiredTier <= reg.GetTierBudget().Tier &&
                            m_Pass.IsTwoStageResolveAvailable();
                    }
                }
            } else {
                resolvedBuiltin = MaterialResolver::Resolve(matRec);
                batchSurfType = resolvedBuiltin.Surface;
                batchCull = resolvedBuiltin.Cull;
                isSSS = fs.UseSSS && resolvedBuiltin.SubsurfaceEnabled && resolvedBuiltin.SubsurfaceRadius > 0.0f;
            }

            const bool itemDualCoatAndSheen = !matRec.UseMaterialGraph &&
                ((resolvedBuiltin.ClearcoatStrength > 0.001f) || (std::abs(resolvedBuiltin.AnisotropyStrength) > 0.001f)) &&
                resolvedBuiltin.SheenEnabled;

            const auto elig = ClassifyMaterialVisibilityEligibility(
                *b.EffectiveRoute, batchSurfType, false,
                matRec.UseCustomShader, matRec.UseMaterialGraph, isSupportedBindlessGraph, isSSS, false);
            const bool isCutoutEligible = (elig == MaterialVisibilityEligibility::EligibleBuiltInCutout) && cutoutRasterReady;

            uint32_t wpoSlot = UINT32_MAX;
            const bool itemHasWPO =
                (elig == MaterialVisibilityEligibility::EligibleSupportedMaterialGraph) &&
                mgGen && mgGen->Native && mgGen->Native->HasVisWPOPass;
            const bool itemIsCutoutGraph =
                (elig == MaterialVisibilityEligibility::EligibleSupportedMaterialGraph) &&
                (batchSurfType == SurfaceType::Cutout) &&
                mgGen && mgGen->Native && mgGen->Native->HasVisCutoutPass &&
                mgGen->Native->VisCutoutGraphPSBytecode.IsValid();
            const bool itemNeedsSpecializedSlot = itemHasWPO || itemIsCutoutGraph;
            if (itemNeedsSpecializedSlot) {
                const uint32_t h32 = mgGen->Native->VisMaterialEvalLayoutHash32;
                const bool wpoReady = (!itemHasWPO || (m_Pass.HasWPORasterPipelines() &&
                    (!useMeshShaderForFrame || (m_Pass.HasWPOMeshRasterPipelines() &&
                                                mgGen->Native->VisWPOMeshMSBytecode.IsValid()))));
                const bool cutoutReady = (!itemIsCutoutGraph || (m_Pass.HasCutoutGraphRasterPipelines() &&
                    (!useMeshShaderForFrame || (m_Pass.HasCutoutGraphMeshPipelines() &&
                                                mgGen->Native->VisCutoutMeshGraphPSBytecode.IsValid()))));
                if (wpoReady && cutoutReady) {
                    for (uint32_t w = 0u; w < kMaxActiveWPOPassSlots; ++w) {
                        if ((m_DeclaredWPOMask & (1u << w)) != 0u &&
                            m_ActiveWPOSlots[w].LayoutHash32 == h32 &&
                            m_ActiveWPOSlots[w].Cull == batchCull) {
                            wpoSlot = w;
                            break;
                        }
                    }
                }
            }

            const uint32_t cullIdx = BucketIndexForSurfaceAndCull(batchSurfType, batchCull);
            if ((elig != MaterialVisibilityEligibility::EligibleBuiltInOpaque &&
                 elig != MaterialVisibilityEligibility::EligibleSupportedMaterialGraph &&
                 !isCutoutEligible) ||
                itemDualCoatAndSheen ||
                (itemNeedsSpecializedSlot && wpoSlot == UINT32_MAX) ||
                (elig == MaterialVisibilityEligibility::EligibleSupportedMaterialGraph &&
                 batchSurfType == SurfaceType::Cutout && !itemIsCutoutGraph) ||
                (wpoSlot == UINT32_MAX && (m_DeclaredCullMask & (1u << cullIdx)) == 0u) ||
                !capacity.Reserve(range.InstanceCount, range.ArenaHandle.HierarchyByteSize, range.ArenaHandle.IndexCount)) {
                ++fallbackCount;
                continue;
            }

            BindlessResourceHandle matHandle{};
            uint32_t texFlags = (batchCull == CullMode::None) ? kVisMaterialFlagTwoSided : 0u;
            uint32_t dagMatFlags = texFlags;

            if (elig == MaterialVisibilityEligibility::EligibleSupportedMaterialGraph && hasGraphSurface && mgGen && mgGen->Native) {
                const auto& native = *mgGen->Native;
                const uint32_t payloadBytes = std::max(64u, native.VisMaterialEvalParamPayloadBytes);
                std::vector<uint8_t> paramBlock(payloadBytes, 0u);
                auto* header = reinterpret_cast<uint32_t*>(paramBlock.data());
                for (size_t s = 0u; s < 8u; ++s) {
                    header[s] = reg.GetFallbackWhiteIndex();
                    header[8u + s] = RHIBindlessRegistry::SamplerAniso16xIndex;
                }
                for (size_t ti = 0u; ti < resolvedGraph.Textures.size() && ti < 8u; ++ti) {
                    auto& req = resolvedGraph.Textures[ti];
                    const uint32_t slot = std::min<uint32_t>(req.Address.RegisterIndex, 7u);
                    if ((!req.Native || !req.Native->IsValid()) && !req.ResolvedPath.empty() && fs.MaterialTextures) {
                        std::string diag;
                        auto tex = fs.MaterialTextures->Get(req.ResolvedPath, req.Role == TextureRole::Color, &diag);
                        if (tex && tex->IsValid()) req.Native = std::move(tex);
                    }
                    if ((!req.Native || !req.Native->IsValid()) && req.FallbackNative && req.FallbackNative->IsValid()) {
                        req.Native = req.FallbackNative;
                    }
                    if (req.Native && req.Native->IsValid()) {
                        const RHITexture* tex = req.Native.get();
                        const auto texH = tex->GetHandle();
                        const uint64_t slotAndGen = (static_cast<uint64_t>(texH.Slot) << 32u) |
                                                    static_cast<uint64_t>(texH.Generation);
                        auto cacheIt = m_TextureCache.find(tex);
                        if (cacheIt != m_TextureCache.end() &&
                            cacheIt->second.SRV == tex->GetSRV() &&
                            cacheIt->second.SlotAndGen == slotAndGen &&
                            cacheIt->second.Handle.IsValid()) {
                            cacheIt->second.LastUsedFrame = m_CacheFrameCounter;
                            header[slot] = cacheIt->second.Handle.Index;
                        } else {
                            const auto h = reg.RegisterTextureHandle(*tex);
                            if (h.IsValid()) {
                                m_TextureCache[tex] = { h, tex->GetSRV(), slotAndGen, m_CacheFrameCounter };
                                header[slot] = h.Index;
                            }
                        }
                    }
                    uint32_t smpIdx = RHIBindlessRegistry::SamplerAniso16xIndex;
                    for (const auto& sp : mgGen->Program.BindingPlan.Samplers) {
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
                for (const auto& cb : resolvedGraph.Constants.Buffers) {
                    if (cb.Address == ShaderAddress{ 0u, 2u } && !cb.Bytes.empty() && payloadBytes > 64u) {
                        const size_t copyBytes = std::min<size_t>(cb.Bytes.size(), payloadBytes - 64u);
                        std::memcpy(paramBlock.data() + 64u, cb.Bytes.data(), copyBytes);
                        break;
                    }
                }
                if (batchSurfType == SurfaceType::Cutout) {
                    texFlags |= kVisMaterialFlagCutout;
                }
                const float graphAlphaCutoff = (batchSurfType == SurfaceType::Cutout)
                    ? std::clamp(resolvedGraph.Surface.AlphaCutoff, 0.0f, 1.0f)
                    : 0.0f;
                uint32_t candHeightIdx = Detail::FindGraphCandidateHeightTexIdx(resolvedGraph.Textures, header, 8u);
                if (auto height = Detail::GraphHeightOverride(batch.Material, fs.MaterialTextures))
                    candHeightIdx = RegisterCachedBindlessTexture(reg, height.get());
                GPUBindlessMaterialRecord gpRec{};
                const GPUMaterialReliefRecord reliefRec = BuildGraphReliefRecord(
                    reg, resolvedGraph.Surface, candHeightIdx, &batch.Material, gpRec);
                matHandle = RegisterCachedBindlessGraphMaterial(
                    reg, native.VisMaterialEvalLayoutHash32, graphAlphaCutoff, texFlags,
                    std::move(paramBlock), reliefRec, gpRec);
                if (!matHandle.IsValid()) {
                    ++fallbackCount;
                    continue;
                }
                const bool alreadyReg = std::any_of(
                    m_ActiveGraphEvaluators.begin(),
                    m_ActiveGraphEvaluators.end(),
                    [&](const auto& ev) { return ev.LayoutHash == native.VisMaterialEvalLayoutHash; });
                if (!alreadyReg) {
                    m_ActiveGraphEvaluators.push_back({
                        native.VisMaterialEvalLayoutHash,
                        native.VisMaterialEvalLayoutHash32,
                        native.VisMaterialEvalCSBytecode,
                        native.HasVisWPOPass ? native.VisStage1ExtractWPOCSBytecode : RHI::RHIShaderBytecode{}
                    });
                }
                dagMatFlags = kVisMaterialFlagMaterialGraph | texFlags;
                visBindlessGraphCount += range.InstanceCount;
            } else {
                RHIObjectPushConstants pushConsts{};
                resolvedBuiltin.ApplyToPushConstants(pushConsts);
                const uint32_t shadingMode = static_cast<uint32_t>(
                    std::clamp(static_cast<int>(std::lround(pushConsts.Params.y)), 0, 6));
                auto regSlot = [&](RHITextureSlot slot, uint32_t flagBit, uint32_t fbIdx) -> uint32_t {
                    const size_t idx = static_cast<size_t>(slot);
                    std::shared_ptr<const RHITexture> texPtr = resolvedBuiltin.Textures[idx].Native;
                    if ((!texPtr || !texPtr->IsValid()) && !resolvedBuiltin.Textures[idx].Path.empty() && fs.MaterialTextures) {
                        texPtr = fs.MaterialTextures->Get(
                            resolvedBuiltin.Textures[idx].Path,
                            slot == RHITextureSlot::Albedo || slot == RHITextureSlot::Emissive);
                    }
                    if (texPtr && texPtr->IsValid()) {
                        const RHITexture* tex = texPtr.get();
                        const auto texH = tex->GetHandle();
                        const uint64_t slotAndGen = (static_cast<uint64_t>(texH.Slot) << 32u) |
                                                    static_cast<uint64_t>(texH.Generation);
                        auto cacheIt = m_TextureCache.find(tex);
                        if (cacheIt != m_TextureCache.end() &&
                            cacheIt->second.SRV == tex->GetSRV() &&
                            cacheIt->second.SlotAndGen == slotAndGen &&
                            cacheIt->second.Handle.IsValid()) {
                            cacheIt->second.LastUsedFrame = m_CacheFrameCounter;
                            texFlags |= flagBit;
                            return cacheIt->second.Handle.Index;
                        }
                        const auto h = reg.RegisterTextureHandle(*tex);
                        if (h.IsValid()) {
                            m_TextureCache[tex] = { h, tex->GetSRV(), slotAndGen, m_CacheFrameCounter };
                            texFlags |= flagBit;
                            return h.Index;
                        }
                    }
                    return fbIdx;
                };

                const uint32_t albedoIdx   = regSlot(RHITextureSlot::Albedo,    kVisMaterialFlagHasAlbedoTex,   reg.GetFallbackWhiteIndex());
                const uint32_t normalIdx   = regSlot(RHITextureSlot::Normal,    kVisMaterialFlagHasNormalTex,   reg.GetFallbackFlatNormalIndex());
                const uint32_t roughIdx    = regSlot(RHITextureSlot::Roughness, kVisMaterialFlagHasRoughTex,    reg.GetFallbackHalfRoughnessIndex());
                const uint32_t metalIdx    = regSlot(RHITextureSlot::Metallic,  kVisMaterialFlagHasMetalTex,    reg.GetFallbackBlackIndex());
                const uint32_t aoIdx       = regSlot(RHITextureSlot::AO,        kVisMaterialFlagHasAOTex,       reg.GetFallbackWhiteIndex());
                const uint32_t emissiveIdx = regSlot(RHITextureSlot::Emissive,  kVisMaterialFlagHasEmissiveTex, reg.GetFallbackBlackIndex());
                const uint32_t heightIdx   = regSlot(RHITextureSlot::Height,    0u,                             reg.GetFallbackHalfRoughnessIndex());
                const bool hasHeightTex    = ((resolvedBuiltin.TextureFlags & (1u << static_cast<uint32_t>(RHITextureSlot::Height))) != 0u) &&
                                             (heightIdx >= 4u);
                if (shadingMode == 6u && (texFlags & kVisMaterialFlagHasRoughTex) != 0u) {
                    texFlags |= kVisMaterialFlagPackedORM;
                }
                if (batchSurfType == SurfaceType::Cutout) {
                    texFlags |= kVisMaterialFlagCutout;
                }

                GPUBindlessMaterialRecord gpRec{};
                gpRec.BaseColor = pushConsts.ColorPrimary;
                gpRec.SecondaryColor = (shadingMode == 3u || shadingMode >= 5u)
                    ? glm::vec4(resolvedBuiltin.EmissionColor, resolvedBuiltin.EmissionIntensity)
                    : pushConsts.ColorSecondary;
                gpRec.PBRParams = {
                    pushConsts.Params.z,
                    pushConsts.Params.w,
                    resolvedBuiltin.AO,
                    resolvedBuiltin.NormalStrength
                };
                gpRec.UVAndCoat = (shadingMode < 5u)
                    ? glm::vec4(pushConsts.Params.x, pushConsts.Params.x, 0.0f, 0.0f)
                    : glm::vec4(resolvedBuiltin.UVScale.x, resolvedBuiltin.UVScale.y,
                                resolvedBuiltin.UVOffset.x, resolvedBuiltin.UVOffset.y);
                gpRec.ExtraMaterial = {
                    resolvedBuiltin.ClearcoatStrength,
                    resolvedBuiltin.ClearcoatRoughness,
                    resolvedBuiltin.AnisotropyStrength,
                    resolvedBuiltin.SheenEnabled ? resolvedBuiltin.SheenRoughness : -1.0f
                };
                gpRec.SheenAndSSS = resolvedBuiltin.SheenEnabled ? glm::vec4(resolvedBuiltin.SheenColor, 0.0f) : glm::vec4(0.0f);
                if (batchSurfType == SurfaceType::Cutout) {
                    gpRec.SheenAndSSS.w = std::clamp(resolvedBuiltin.AlphaCutoff, 0.0f, 1.0f);
                }
                Detail::BindDetailNormal(resolvedBuiltin, shadingMode, regSlot, reg.GetFallbackWhiteIndex(), texFlags, gpRec);
                gpRec.TextureIndices0 = { albedoIdx, normalIdx, roughIdx, metalIdx };
                gpRec.TextureIndices1AndMeta = {
                    aoIdx,
                    emissiveIdx,
                    PackBindlessMaterialMeta(RHIBindlessRegistry::SamplerAniso16xIndex, shadingMode, texFlags),
                    1u
                };
                const GPUMaterialReliefRecord reliefRec = resolvedBuiltin.ToBindlessReliefRecord(heightIdx, hasHeightTex);

                const uint64_t matHash = HashBindlessMaterialContent(gpRec, reliefRec);
                auto& bucket = m_MaterialCache[matHash];
                for (auto& cached : bucket) {
                    if (cached.Handle.IsValid() &&
                        BindlessMaterialContentEquals(cached.Record, gpRec, cached.ReliefRecord, reliefRec)) {
                        cached.LastUsedFrame = m_CacheFrameCounter;
                        matHandle = cached.Handle;
                        break;
                    }
                }
                if (!matHandle.IsValid()) {
                    matHandle = reg.RegisterMaterialRecord(gpRec, reliefRec);
                    if (!matHandle.IsValid()) {
                        ++fallbackCount;
                        continue;
                    }
                    if (matHandle.Index >= 1u) {
                        bucket.push_back({ gpRec, reliefRec, matHandle, m_CacheFrameCounter });
                        ++m_ActiveCachedMaterials;
                    }
                }
                dagMatFlags = kVisMaterialFlagBuiltInOpaque | texFlags;
            }

            const uint32_t bucketKey = (wpoSlot != UINT32_MAX) ? (kGPUPipelineBucketWPOBase + wpoSlot) : cullIdx;
            const GPUInstanceBucketPatch patch{
                bucketKey,
                static_cast<uint8_t>(batchCull == CullMode::None ? 1u : 0u),
                1u,
                static_cast<uint8_t>(batchSurfType == SurfaceType::Cutout ? 1u : 0u),
                static_cast<uint8_t>(wpoSlot != UINT32_MAX ? 1u : 0u)
            };

            for (uint32_t ii = 0u; ii < range.InstanceCount; ++ii) {
                const uint32_t instIdx = range.FirstInstance + ii;
                if (instIdx >= bucketPatches.size()) break;
                DAGInstanceInput dagIn{};
                dagIn.InstanceIndex = instIdx;
                dagIn.MaterialIndex = matHandle.Index;
                dagIn.MaterialFlags = dagMatFlags;
                dagIn.PartitionBase = 1u + static_cast<uint32_t>(dagInputs.size());
                dagIn.Reserved0 = 0x80000000u;
                dagIn.Reserved1 = 0u;
                dagInputs.push_back(dagIn);
                bucketPatches[instIdx] = patch;
            }

            if (wpoSlot != UINT32_MAX) {
                m_ActiveWPOMask |= (1u << wpoSlot);
            } else {
                m_ActiveCullMask |= (1u << cullIdx);
            }
            fs.HandledInstancedBatches[bi] = 1u;
            eligibleCount += range.InstanceCount;
        }
        return {};
    }

    namespace {
        uint32_t PackTessellationFadeBits(float fadeStart, float fadeEnd) {
            if (fadeEnd <= 0.0f) return 0xFFFF0000u;
            const float fs = std::clamp(fadeStart, 0.0f, 4095.0f);
            const float fe = std::clamp(std::max(fs, fadeEnd), 0.0f, 4095.0f);
            const uint32_t lo = std::min<uint32_t>(0xFFFEu, static_cast<uint32_t>(std::lround(fs * 16.0f)));
            const uint32_t hi = std::min<uint32_t>(0xFFFEu, static_cast<uint32_t>(std::lround(fe * 16.0f)));
            return lo | (hi << 16u);
        }
    }

    uint32_t VisibilityBufferScenePass::ApplyTessellationFramePolicy(const RenderPassContext& context,
                                                                     bool enableSWExport,
                                                                     bool& ioSWActive,
                                                                     std::vector<DAGInstanceInput>& dagInputs,
                                                                     uint32_t& outFadePackedBits) {
        m_LastTessellatedInstanceCount = 0u;
        m_TessDiceActiveForFrame = false;
        m_LastTessellationActive = false;
        m_TessMaxDisplacementMagnitude = 0.0f;
        m_TessDisplacementCenter = 0.5f;
        outFadePackedBits = 0u;

        if (m_ActiveViewRes && context.View && context.View->GetInput().CameraCut) {
            m_ActiveViewRes->ActiveTessInstances.clear();
        }

        if (!context.World || !context.Settings || !context.Settings->EnableNaniteTessellation) {
            if (m_ActiveViewRes) {
                m_ActiveViewRes->ActiveTessInstances.clear();
                m_ActiveViewRes->PackedTessFade = 0u;
            }
            return 0u;
        }

        const float fadeStart = std::max(0.0f, context.Settings->NaniteTessellationFadeStart);
        const float fadeEnd = (context.Settings->NaniteTessellationFadeEnd <= 0.0f)
            ? 0.0f
            : std::max(fadeStart, context.Settings->NaniteTessellationFadeEnd);
        const uint32_t packedFade = PackTessellationFadeBits(fadeStart, fadeEnd);
        outFadePackedBits = packedFade;
        if (m_ActiveViewRes) {
            m_ActiveViewRes->PackedTessFade = packedFade;
        }

        const bool hasFiniteFade = (fadeEnd > 0.0f) && (context.Camera != nullptr);
        const float enterDist = fadeEnd;
        const float exitDist = fadeEnd + std::max(1.5f, fadeEnd * 0.10f);
        const glm::vec3 camPos = context.Camera ? context.Camera->GetPosition() : glm::vec3(0.0f);

        auto* activeSet = m_ActiveViewRes ? &m_ActiveViewRes->ActiveTessInstances : nullptr;
        std::unordered_set<uint64_t> nextActiveTess;
        std::unordered_set<uint32_t> skippedGpuInstances;
        const auto* fs = m_Binding ? m_Binding->FrameState : nullptr;

        uint32_t dispCount = 0u;
        float maxDisp = 0.0f;
        float centerAccum = 0.0f;
        for (size_t mi = 0u; mi < context.World->Meshes.size(); ++mi) {
            const auto& meshInst = context.World->Meshes[mi];
            const auto& matRec = context.World->GetMaterialRecord(meshInst);
            const float instMag = std::max(meshInst.MaxDisplacementExtent, matRec.MaxDisplacementExtent);
            if (!(matRec.UsesDisplacement || instMag > 0.0f)) {
                continue;
            }
            const float effMag = (instMag > 0.0f) ? instMag : 0.25f;
            const uint64_t instKey = (meshInst.StableUUID != 0ull)
                ? static_cast<uint64_t>(meshInst.StableUUID)
                : ((1ull << 62u) | ((static_cast<uint64_t>(meshInst.EntityID) & 0xFFFFFFFFull) << 16u) |
                   static_cast<uint64_t>(mi & 0xFFFFu));

            bool keepActive = true;
            if (hasFiniteFade) {
                if (const auto* meshRec = context.World->FindMeshRecord(meshInst); meshRec && meshRec->NativeView) {
                    const glm::vec3 bmin = meshRec->NativeView->GetBoundingMin();
                    const glm::vec3 bmax = meshRec->NativeView->GetBoundingMax();
                    const glm::vec3 localCenter = 0.5f * (bmin + bmax);
                    const float localRadius = 0.5f * glm::length(bmax - bmin);
                    const glm::mat4& M = meshInst.WorldTransform;
                    const glm::vec3 worldCenter = glm::vec3(M * glm::vec4(localCenter, 1.0f));
                    const float maxScale = std::max({
                        glm::length(glm::vec3(M[0])),
                        glm::length(glm::vec3(M[1])),
                        glm::length(glm::vec3(M[2]))
                    });
                    const float worldRadius = localRadius * std::max(maxScale, 1e-4f) + effMag;
                    const float closestDist = std::max(0.0f, glm::length(worldCenter - camPos) - worldRadius);
                    const bool wasActive = activeSet && (activeSet->find(instKey) != activeSet->end());
                    const float threshold = wasActive ? exitDist : enterDist;
                    keepActive = (closestDist <= threshold);
                }
            }

            if (keepActive) {
                nextActiveTess.insert(instKey);
                ++dispCount;
                maxDisp = std::max(maxDisp, effMag);
                centerAccum += matRec.DisplacementCenter;
            } else if (fs && mi < fs->InstanceSlice.WorldMeshToInstanceIndex.size()) {
                const uint32_t gpuIdx = fs->InstanceSlice.WorldMeshToInstanceIndex[mi];
                if (gpuIdx != UINT32_MAX) {
                    skippedGpuInstances.insert(gpuIdx);
                }
            }
        }
        for (size_t bi = 0u; bi < context.World->InstancedBatches.size(); ++bi) {
            const auto& batch = context.World->InstancedBatches[bi];
            if (!batch.Visible || !batch.Instances || batch.Instances->empty()) continue;
            if (!(batch.Material.UsesDisplacement || batch.Material.MaxDisplacementExtent > 0.0f)) continue;
            const float effMag = (batch.Material.MaxDisplacementExtent > 0.0f) ? batch.Material.MaxDisplacementExtent : 0.25f;
            const uint64_t batchKey = (2ull << 62u) ^ batch.BatchId ^ (batch.OwnerId << 1u) ^ static_cast<uint64_t>(bi);

            bool keepActive = true;
            if (hasFiniteFade && glm::length(batch.BoundsMax - batch.BoundsMin) > 1e-5f) {
                const glm::vec3 center = 0.5f * (batch.BoundsMin + batch.BoundsMax);
                const float radius = 0.5f * glm::length(batch.BoundsMax - batch.BoundsMin) + effMag;
                const float closestDist = std::max(0.0f, glm::length(center - camPos) - radius);
                const bool wasActive = activeSet && (activeSet->find(batchKey) != activeSet->end());
                const float threshold = wasActive ? exitDist : enterDist;
                keepActive = (closestDist <= threshold);
            }

            if (keepActive) {
                nextActiveTess.insert(batchKey);
                const uint32_t n = static_cast<uint32_t>(batch.Instances->size());
                dispCount += n;
                maxDisp = std::max(maxDisp, effMag);
                centerAccum += batch.Material.DisplacementCenter * static_cast<float>(n);
            } else if (fs && bi < fs->InstanceSlice.WorldInstancedBatchRanges.size()) {
                const auto& range = fs->InstanceSlice.WorldInstancedBatchRanges[bi];
                for (uint32_t ii = 0u; ii < range.InstanceCount; ++ii) {
                    skippedGpuInstances.insert(range.FirstInstance + ii);
                }
            }
        }

        if (activeSet) {
            *activeSet = std::move(nextActiveTess);
        }
        if (!skippedGpuInstances.empty()) {
            for (auto& dagIn : dagInputs) {
                if (skippedGpuInstances.find(dagIn.InstanceIndex) != skippedGpuInstances.end()) {
                    dagIn.Reserved0 |= 0x10000u;
                }
            }
        }

        m_LastTessellatedInstanceCount = dispCount;
        if (dispCount == 0u || !enableSWExport || !IsSWRasterAvailable() || !m_SWRasterizer.IsTessellationReady()) {
            return 0u;
        }
        m_TessDiceActiveForFrame = true;
        m_LastTessellationActive = true;
        m_TessMaxDisplacementMagnitude = maxDisp;
        m_TessDisplacementCenter = centerAccum / static_cast<float>(dispCount);
        ioSWActive = true;
        return kDAGCutFlagEnableTessellation;
    }

    uint32_t VisibilityBufferScenePass::RegisterCachedBindlessTexture(
        RHI::RHIBindlessRegistry& reg, const RHI::RHITexture* tex) {
        if (!tex || !tex->IsValid()) return 0u;
        const auto texH = tex->GetHandle();
        const uint64_t slotAndGen = (static_cast<uint64_t>(texH.Slot) << 32u) |
                                    static_cast<uint64_t>(texH.Generation);
        auto cacheIt = m_TextureCache.find(tex);
        if (cacheIt != m_TextureCache.end() &&
            cacheIt->second.SRV == tex->GetSRV() &&
            cacheIt->second.SlotAndGen == slotAndGen &&
            cacheIt->second.Handle.IsValid()) {
            cacheIt->second.LastUsedFrame = m_CacheFrameCounter;
            return cacheIt->second.Handle.Index;
        }
        const auto h = reg.RegisterTextureHandle(*tex);
        if (h.IsValid()) {
            m_TextureCache[tex] = { h, tex->GetSRV(), slotAndGen, m_CacheFrameCounter };
            return h.Index;
        }
        return 0u;
    }

    RHI::GPUMaterialReliefRecord VisibilityBufferScenePass::BuildGraphReliefRecord(
        RHI::RHIBindlessRegistry& reg,
        const ResolvedSurface& surface,
        uint32_t candidateHeightTexIdx,
        const RenderMaterialRecord* srcMatRec,
        RHI::GPUBindlessMaterialRecord& outMatRec) {
        RHI::GPUMaterialReliefRecord reliefRec = surface.ToBindlessReliefRecord(candidateHeightTexIdx, candidateHeightTexIdx >= 4u);
        // A graph may supply the height descriptor without an authored flat material.
        if (candidateHeightTexIdx >= 4u) reliefRec.HeightMapAndMeta.z |= RHI::kMaterialReliefFlagHasHeightTex;
        if (srcMatRec) {
            if (srcMatRec->UsesDisplacement && srcMatRec->MaxDisplacementExtent > 1e-6f) {
                outMatRec.UVAndCoat = Detail::GraphHeightUV(*srcMatRec);
                reliefRec.ReliefParams.w = srcMatRec->MaxDisplacementExtent;
                std::memcpy(&reliefRec.HeightMapAndMeta.y, &srcMatRec->DisplacementCenter, sizeof(float));
            }
            Detail::BindTerrainHeight(*srcMatRec, outMatRec, reliefRec,
                [&](const auto* tex) { return RegisterCachedBindlessTexture(reg, tex); });
        }
        return reliefRec;
    }

    RHI::BindlessResourceHandle VisibilityBufferScenePass::RegisterCachedBindlessGraphMaterial(
        RHI::RHIBindlessRegistry& reg,
        uint32_t layoutHash32,
        float graphAlphaCutoff,
        uint32_t texFlags,
        std::vector<uint8_t> paramBlock,
        const RHI::GPUMaterialReliefRecord& reliefRec,
        RHI::GPUBindlessMaterialRecord& inOutMatRec) {
        // Dicing uses both tiling components and offsets for textured surfaces.
        const uint8_t shadingMode = reliefRec.ReliefParams.w > 1e-6f ? 5u : (graphAlphaCutoff != 0.0f ? 1u : 0u);
        inOutMatRec.SheenAndSSS.w = graphAlphaCutoff;
        inOutMatRec.TextureIndices1AndMeta = {
            0u,
            layoutHash32,
            RHI::PackBindlessMaterialMeta(RHI::RHIBindlessRegistry::SamplerAniso16xIndex,
                shadingMode, static_cast<uint16_t>(texFlags)),
            1u
        };
        const uint64_t paramHash = Detail::HashGraphParamContent(layoutHash32, paramBlock) ^
            Detail::HashBindlessMaterialContent(inOutMatRec, reliefRec) ^
            (static_cast<uint64_t>(std::lround(graphAlphaCutoff * 10000.0f)) * 11400714819323198485ull);
        auto& gBucket = m_GraphParamCache[paramHash];
        for (auto& cached : gBucket) {
            if (cached.LayoutHash32 == layoutHash32 &&
                cached.ParamBytes == paramBlock &&
                Detail::BindlessMaterialContentEquals(cached.Record, inOutMatRec, cached.ReliefRecord, reliefRec) &&
                cached.MatHandle.IsValid() && cached.ParamHandle.IsValid()) {
                cached.LastUsedFrame = m_CacheFrameCounter;
                return cached.MatHandle;
            }
        }
        const RHI::GPUBindlessMaterialRecord cacheKeyRec = inOutMatRec;
        const uint32_t payloadBytes = static_cast<uint32_t>(std::max<size_t>(64u, paramBlock.size()));
        const auto paramHandle = reg.AllocateMaterialGraphParamBlock(paramBlock.data(), payloadBytes);
        if (!paramHandle.IsValid()) {
            return {};
        }
        inOutMatRec.TextureIndices1AndMeta.x = paramHandle.Index;
        const auto matHandle = reg.RegisterMaterialRecord(inOutMatRec, reliefRec);
        if (!matHandle.IsValid()) {
            reg.FreeMaterialGraphParamBlock(paramHandle, {});
            return {};
        }
        if (matHandle.Index >= 1u) {
            gBucket.push_back({
                layoutHash32,
                std::move(paramBlock),
                cacheKeyRec,
                reliefRec,
                paramHandle,
                matHandle,
                m_CacheFrameCounter
            });
            ++m_ActiveCachedMaterials;
        }
        return matHandle;
    }

} // namespace Kite::Passes
