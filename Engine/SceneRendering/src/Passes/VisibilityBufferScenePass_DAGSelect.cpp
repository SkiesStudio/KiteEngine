#include "VisibilityBufferScenePassInternal.hpp"
#include "VisibilityDetailNormal.hpp"
#include "GraphDisplacementMaps.hpp"
#include "../DAGAdmission.hpp"
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/ViewRequest.hpp>
#include <cctype>
#include <cstring>

namespace Kite::Passes {
    using namespace Kite::RHI;
    using namespace Kite::Passes::Detail;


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
            const auto* meshRec = context.World->FindMeshRecord(mi);
            if (!meshRec || !meshRec->NativeView || !meshRec->NativeView->IsValid()) continue;
            const auto& matRec = context.World->GetMaterialRecord(mi);
            if (matRec.UseCustomShader && !matRec.UseMaterialGraph) continue;
            SurfaceType surf = SurfaceType::Opaque;
            CullMode cull = CullMode::None;
            std::shared_ptr<const MaterialGraphReadyGeneration> mgGen;
            if (matRec.UseMaterialGraph) {
                if (b.FrameState->ViewOverrides && b.FrameState->ViewOverrides->MaterialGraphGenerationOverride) {
                    mgGen = std::static_pointer_cast<const MaterialGraphReadyGeneration>(
                        b.FrameState->ViewOverrides->MaterialGraphGenerationOverride);
                } else if (b.FrameState->ProgramCache && !matRec.MaterialPath.empty()) {
                    mgGen = b.FrameState->ProgramCache->SelectMaterialGraph(matRec.MaterialPath, dev, tmpGraphFingerprints, matRec.GraphPermutationKey).Generation;
                }
                if (mgGen && mgGen->DeviceEpoch == dev.GetEpoch() && mgGen->Native) {
                    surf = (mgGen->Program.SurfaceType == "Cutout" || mgGen->Program.SurfaceType == "AlphaCutout") ? SurfaceType::Cutout
                        : (mgGen->Program.SurfaceType == "Transparent") ? SurfaceType::Transparent
                        : (mgGen->Program.SurfaceType == "Additive") ? SurfaceType::Additive
                        : SurfaceType::Opaque;
                    if (mgGen->Program.Graph.Warnings.empty() &&
                        !HasUnresolvedGraphResourceWarnings(*mgGen, matRec.GraphTextureOverrides, matRec.ProceduralTextureOverrides)) {
                        cull = (mgGen->Program.CullMode == "Back") ? CullMode::Back
                            : (mgGen->Program.CullMode == "Front") ? CullMode::Front
                            : CullMode::None;
                    }
                }
            } else {
                const auto& mat = matRec.RHIMaterialAsset;
                surf = mat ? mat->GetSurfaceType() : SurfaceType::Opaque;
                cull = mat ? mat->GetDesc().CullMode : CullMode::None;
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
                        return RenderPassResult::Failed("VisBufferDAGSelect: failed initializing specialized MaterialGraph culler");
                    }
                    m_Owner->m_ActiveWPOSlots[slot] = {
                        h32,
                        cull,
                        mgGen->Native->HasVisWPOPass ? mgGen->Native->VisWPORasterVSBytecode : RHI::RHIShaderBytecode{},
                        mgGen->Native->HasVisWPOPass ? mgGen->Native->VisWPOMeshMSBytecode : RHI::RHIShaderBytecode{},
                        (surf == SurfaceType::Cutout) ? mgGen->Native->VisCutoutGraphPSBytecode : RHI::RHIShaderBytecode{},
                        (surf == SurfaceType::Cutout) ? mgGen->Native->VisCutoutMeshGraphPSBytecode : RHI::RHIShaderBytecode{}
                    };
                    m_Owner->m_DeclaredWPOMask |= (1u << slot);
                }
                continue;
            }
            if (surf == SurfaceType::Cutout && matRec.UseMaterialGraph) continue;
            const uint32_t cullIdx = BucketIndexForSurfaceAndCull(surf, cull);
            if (!m_Owner->EnsureCullerInitialized(cullIdx)) {
                return RenderPassResult::Failed("VisBufferDAGSelect: failed initializing cluster culler for cull mode");
            }
            m_Owner->m_DeclaredCullMask |= (1u << cullIdx);
        }
        if (const auto res = m_Owner->ConfigureDeformedAndSplineMeshes(context); !res) return res;
        if (const auto res = m_Owner->ConfigureInstancedBatches(context); !res) return res;
        m_Owner->m_ProgSWRasterActiveForFrame = false;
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
        const auto& b = *m_Owner->m_Binding;
        const auto& view = *m_Owner->m_ActiveViewRes;
        const bool history = view.OcclusionHiZ.IsHistoryValid(b.Width, b.Height, b.ViewKey, view.HiZTargetGeneration);
        m_Owner->m_DAGSelector.DeclareSelectTextures(graph, GetName(), b.HistoryHiZResources,
                                                    b.FailOpenHiZResource, history);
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
        {
            const uint32_t instEstimate = static_cast<uint32_t>(
                std::max<size_t>(fs.DrawList.OpaqueQueue.size(), fs.InstanceSlice.InstanceCount));
            const uint32_t clusterBudget = (instEstimate > 8192u)
                ? std::min<uint32_t>(kVisBufferMaxDrawRecords, instEstimate * 16u)
                : 32768u;
            if (!m_Owner->EnsureSceneCapacities(instEstimate, clusterBudget)) {
                return RenderPassResult::Failed("VisBufferDAGSelect: EnsureSceneCapacities failed");
            }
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
        Kite::Detail::DAGAdmission capacity{maxInstances, m_Owner->m_DAGSelector.GetMaxQueueNodes(),
                                            m_Owner->m_DAGSelector.GetMaxOutputClusters()};
        struct Group { uint32_t Count = 0; bool Reserved = false, Accepted = false; };
        std::vector<Group> groups(fs.InstanceSlice.InstanceCount);
        for (const auto& item : fs.DrawList.OpaqueQueue) {
            const auto& map = item.IsSkinned ? fs.InstanceSlice.WorldSkinToInstanceIndex :
                                               fs.InstanceSlice.WorldMeshToInstanceIndex;
            const size_t index = item.IsSkinned ? item.SkinIndex : item.WorldMeshIndex;
            if (index < map.size() && map[index] < groups.size()) ++groups[map[index]].Count;
        }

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
            const bool isSplineDeformed = !item.IsSkinned &&
                item.WorldMeshIndex < fs.DeformedSkinSlice.SplineMeshAllocations.size() &&
                fs.DeformedSkinSlice.SplineMeshAllocations[item.WorldMeshIndex].Valid &&
                fs.DeformedSkinSlice.DeformedArenaBuffer &&
                fs.DeformedSkinSlice.DeformedArenaBuffer->IsValid();
            const bool isDeformedGeom = isDeformedSkin || isSplineDeformed;
            const auto elig = ClassifyMaterialVisibilityEligibility(
                *b.EffectiveRoute, item.SurfaceType, item.IsSkinned,
                item.UseCustomShader, isMaterialGraph, isSupportedBindlessGraph,
                itemIsSSS, isDeformedSkin, cutoutRasterReady);
            const bool isCutoutEligible = (elig == MaterialVisibilityEligibility::EligibleBuiltInCutout) && cutoutRasterReady;
            uint32_t wpoSlot = UINT32_MAX;
            const bool itemHasWPO =
                (elig == MaterialVisibilityEligibility::EligibleSupportedMaterialGraph) &&
                item.CustomGeneration && item.CustomGeneration->HasVisWPOPass;
            const bool itemIsCutoutGraph =
                (elig == MaterialVisibilityEligibility::EligibleSupportedMaterialGraph) &&
                (item.SurfaceType == SurfaceType::Cutout) &&
                item.CustomGeneration && item.CustomGeneration->HasVisCutoutPass &&
                item.CustomGeneration->VisCutoutGraphPSBytecode.IsValid();
            const bool itemNeedsSpecializedSlot = itemHasWPO || itemIsCutoutGraph;
            if (itemNeedsSpecializedSlot) {
                const uint32_t h32 = item.CustomGeneration->VisMaterialEvalLayoutHash32;
                const bool wpoReady = (!itemHasWPO || (m_Owner->m_Pass.HasWPORasterPipelines() &&
                    (!useMeshShaderForFrame || (m_Owner->m_Pass.HasWPOMeshRasterPipelines() &&
                                                item.CustomGeneration->VisWPOMeshMSBytecode.IsValid()))));
                const bool cutoutReady = (!itemIsCutoutGraph || (m_Owner->m_Pass.HasCutoutGraphRasterPipelines() &&
                    (!useMeshShaderForFrame || (m_Owner->m_Pass.HasCutoutGraphMeshPipelines() &&
                                                item.CustomGeneration->VisCutoutMeshGraphPSBytecode.IsValid()))));
                if (wpoReady && cutoutReady) {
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
                (itemNeedsSpecializedSlot && wpoSlot == UINT32_MAX) ||
                (elig == MaterialVisibilityEligibility::EligibleSupportedMaterialGraph &&
                 item.SurfaceType == SurfaceType::Cutout && !itemIsCutoutGraph)) {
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
                if (isSplineDeformed) {
                    drawIndexCount = fs.DeformedSkinSlice.SplineMeshAllocations[item.WorldMeshIndex].TotalIndexCount;
                    if (instIdx == UINT32_MAX || instIdx >= fs.InstanceSlice.InstanceCount || drawIndexCount == 0u) {
                        ++fallbackCount;
                        continue;
                    }
                } else {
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
            }
            const uint32_t cullIdx = BucketIndexForSurfaceAndCull(item.SurfaceType, item.CullMode);
            if (isDeformedGeom) {
                if (wpoSlot != UINT32_MAX) {
                    if (!useMeshShaderForFrame) {
                        if (isDeformedSkin) ++skeletalCount; else ++fallbackCount;
                        continue;
                    }
                } else if (cullIdx >= 6u || (m_Owner->m_DeclaredDeformedCullMask & (1u << cullIdx)) == 0u) {
                    if (isDeformedSkin) ++skeletalCount; else ++fallbackCount;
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

            auto& group = groups[instIdx];
            if (!group.Reserved) {
                group.Reserved = true;
                if (isDeformedGeom) {
                    const auto& allocation = isDeformedSkin ? fs.DeformedSkinSlice.SkinAllocations[item.SkinIndex] :
                        fs.DeformedSkinSlice.SplineMeshAllocations[item.WorldMeshIndex];
                    group.Accepted = capacity.Reserve(group.Count, allocation.CBVHByteSize, allocation.TotalIndexCount);
                } else {
                    const auto& geo = fs.InstanceSlice.WorldMeshArenaHandles[item.WorldMeshIndex];
                    group.Accepted = capacity.Reserve(group.Count, geo.HierarchyByteSize, geo.IndexCount);
                }
            }
            if (drawIndexCount == 0u || !group.Accepted) {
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
                    auto& req = item.TextureRequests[ti];
                    const uint32_t slot = std::min<uint32_t>(req.Address.RegisterIndex, 7u);
                    if ((!req.Native || !req.Native->IsValid()) && !req.ResolvedPath.empty() && b.FrameState->MaterialTextures) {
                        std::string diag;
                        auto tex = b.FrameState->MaterialTextures->Get(req.ResolvedPath, req.Role == TextureRole::Color, &diag);
                        if (tex && tex->IsValid()) {
                            req.Native = std::move(tex);
                        } else if (req.FallbackNative && req.FallbackNative->IsValid()) {
                            req.Native = req.FallbackNative;
                            if (b.FrameState->ViewCtx) {
                                b.FrameState->ViewCtx->Diagnostics().AddFallback(
                                    "material_instance_texture_missing: fell back to parent master default");
                            }
                        } else if (!diag.empty() && b.FrameState->ViewCtx) {
                            b.FrameState->ViewCtx->Diagnostics().AddFallback(diag);
                        }
                    } else if ((!req.Native || !req.Native->IsValid()) && req.FallbackNative && req.FallbackNative->IsValid()) {
                        req.Native = req.FallbackNative;
                        if (b.FrameState->ViewCtx) {
                            b.FrameState->ViewCtx->Diagnostics().AddFallback(
                                "material_instance_texture_missing: fell back to parent master default");
                        }
                    }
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

                if (item.SurfaceType == SurfaceType::Cutout) {
                    texFlags |= kVisMaterialFlagCutout;
                }
                const float graphAlphaCutoff = (item.SurfaceType == SurfaceType::Cutout)
                    ? std::clamp(item.Surface.AlphaCutoff, 0.0f, 1.0f)
                    : 0.0f;
                uint32_t candHeightIdx = Detail::FindGraphCandidateHeightTexIdx(item.TextureRequests, header, 8u);
                const RenderMaterialRecord* srcMatPtr =
                    (!isDeformedSkin && b.FrameState->World && item.WorldMeshIndex < b.FrameState->World->Meshes.size())
                    ? &b.FrameState->World->GetMaterialRecord(b.FrameState->World->Meshes[item.WorldMeshIndex])
                    : nullptr;
                if (const auto* material = srcMatPtr; material) {
                    if (auto height = Detail::GraphHeightOverride(*material, b.FrameState->MaterialTextures))
                        candHeightIdx = m_Owner->RegisterCachedBindlessTexture(reg, height.get());
                }
                GPUBindlessMaterialRecord matRec{};
                const GPUMaterialReliefRecord reliefRec = m_Owner->BuildGraphReliefRecord(
                    reg, item.Surface, candHeightIdx, srcMatPtr, matRec);
                matHandle = m_Owner->RegisterCachedBindlessGraphMaterial(
                    reg, gen.VisMaterialEvalLayoutHash32, graphAlphaCutoff, texFlags,
                    std::move(paramBlock), reliefRec, matRec);
                if (!matHandle.IsValid()) {
                    ++fallbackCount;
                    ++visGraphFallbackCount;
                    continue;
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
                const uint32_t heightIdx   = regSlot(RHITextureSlot::Height,    0u,                             reg.GetFallbackHalfRoughnessIndex());
                const bool hasHeightTex    = ((surf.TextureFlags & (1u << static_cast<uint32_t>(RHITextureSlot::Height))) != 0u) &&
                                             (heightIdx >= 4u);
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
                    surf.AO,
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
                Detail::BindDetailNormal(surf, shadingMode, regSlot, reg.GetFallbackWhiteIndex(), texFlags, matRec);
                matRec.TextureIndices0 = { albedoIdx, normalIdx, roughIdx, metalIdx };
                matRec.TextureIndices1AndMeta = {
                    aoIdx,
                    emissiveIdx,
                    PackBindlessMaterialMeta(RHIBindlessRegistry::SamplerAniso16xIndex, shadingMode, texFlags),
                    1u
                };
                const GPUMaterialReliefRecord reliefRec = surf.ToBindlessReliefRecord(heightIdx, hasHeightTex);

                const uint64_t matHash = HashBindlessMaterialContent(matRec, reliefRec);
                auto& bucket = m_Owner->m_MaterialCache[matHash];
                for (auto& cached : bucket) {
                    if (cached.Handle.IsValid() &&
                        BindlessMaterialContentEquals(cached.Record, matRec, cached.ReliefRecord, reliefRec)) {
                        cached.LastUsedFrame = m_Owner->m_CacheFrameCounter;
                        matHandle = cached.Handle;
                        break;
                    }
                }
                if (!matHandle.IsValid()) {
                    matHandle = reg.RegisterMaterialRecord(matRec, reliefRec);
                    if (!matHandle.IsValid()) {
                        ++fallbackCount;
                        continue;
                    }
                    if (matHandle.Index >= 1u) {
                        bucket.push_back({ matRec, reliefRec, matHandle, m_Owner->m_CacheFrameCounter });
                        ++m_Owner->m_ActiveCachedMaterials;
                    }
                }
                dagMatFlags = kVisMaterialFlagBuiltInOpaque | texFlags;
            }

            if (isDeformedGeom) {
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
            } else if (isDeformedGeom) {
                m_Owner->m_ActiveDeformedCullMask |= (1u << cullIdx);
            } else {
                m_Owner->m_ActiveCullMask |= (1u << cullIdx);
            }
            seenInstanceSubmesh[submeshKey] = 1u;
            item.HandledByVisibilityBuffer = true;
            ++eligibleCount;
        }

        if (const auto res = m_Owner->PrepareInstancedBatches(
                context, useMeshShaderForFrame, cutoutRasterReady, capacity,
                dagInputs, bucketPatches, eligibleCount, fallbackCount, visBindlessGraphCount); !res) return res;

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

        if (fs.World) {
            reg.UpdateMaterialCollectionHeader(
                fs.World->Wind.MaterialCollections.data(),
                static_cast<uint32_t>(sizeof(fs.World->Wind.MaterialCollections)));
        }
        if (!reg.FlushMaterialHeap()) {
            return RenderPassResult::Failed("VisBufferDAGSelect: failed flushing space9 material heap");
        }
        if (!m_Owner->m_Pass.BeginFrame()) {
            return RenderPassResult::Failed("VisBufferDAGSelect: VisibilityBufferPass BeginFrame failed");
        }
        if (fs.World) {
            RenderWindEnvironment windEnv = fs.World->Wind;
            const uint32_t bendTexIdx = m_Owner->SyncGrassBendBindlessTexture(fs.World->GrassBendMap);
            if (bendTexIdx != UINT32_MAX && fs.World->GrassBendMap.CoverageMeters > 0.0f) {
                windEnv.GrassBendOriginAndInvCov = glm::vec4(
                    fs.World->GrassBendMap.WorldOriginXZ.x,
                    fs.World->GrassBendMap.WorldOriginXZ.y,
                    1.0f / fs.World->GrassBendMap.CoverageMeters,
                    1.0f);
                windEnv.GrassBendBindlessMeta = glm::uvec4(
                    bendTexIdx,
                    RHIBindlessRegistry::SamplerLinearClampIndex,
                    fs.World->GrassBendMap.Resolution,
                    static_cast<uint32_t>(fs.World->GrassBendMap.ContentRevision & 0xFFFFFFFFull));
            } else {
                windEnv.GrassBendOriginAndInvCov = glm::vec4(0.0f, 0.0f, 0.0f, 0.0f);
                windEnv.GrassBendBindlessMeta = glm::uvec4(0xFFFFFFFFu, RHIBindlessRegistry::SamplerLinearClampIndex, 0u, 0u);
            }
            if (!m_Owner->m_Pass.SetWindEnvironment(windEnv)) {
                return RenderPassResult::Failed("VisBufferDAGSelect: VisibilityBufferPass SetWindEnvironment failed");
            }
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

            const bool histHiZValid = !context.View->GetInput().CameraCut &&
                b.FailOpenHiZResource != UINT32_MAX && !b.HistoryHiZResources.empty() &&
                !b.CurrentHiZResources.empty() && viewRes.OcclusionHiZ.IsHistoryValid(
                viewRes.OcclusionHiZ.GetWidth(), viewRes.OcclusionHiZ.GetHeight(), b.ViewKey, viewRes.HiZTargetGeneration);

            bool swActive = b.EnableSWRasterAndDepthExport && m_Owner->IsSWRasterAvailable() &&
                            (context.Settings->NaniteSWThresholdPx > 0.0f ||
                             (!m_Owner->m_UseMeshShaderForFrame && b.VGBindings.Active));
            uint32_t packedTessFade = 0u;
            const uint32_t tessCutFlags = m_Owner->ApplyTessellationFramePolicy(
                context, b.EnableSWRasterAndDepthExport, swActive, dagInputs, packedTessFade);
            const bool progSWActive = swActive && m_Owner->m_SWRasterizer.IsProgrammableReady();
            m_Owner->m_ProgSWRasterActiveForFrame = progSWActive;
            const RHI::RHIBuffer* vgPool = b.VGBindings.Active ? b.VGBindings.PagePool : nullptr;
            uint32_t cutFlags = kDAGCutFlagEnableFrustum | kDAGCutFlagEnableNormalCone |
                                kDAGCutFlagEnableQueueRoute | tessCutFlags |
                                (progSWActive ? kDAGCutFlagEnableProgSW : 0u);
            if (b.VGBindings.Active) {
                cutFlags |= kDAGCutFlagEnableVPAGStreaming;
                if (!m_Owner->m_UseMeshShaderForFrame && swActive) {
                    cutFlags |= kDAGCutFlagForceVPAGToSW;
                }
            }

            glm::vec3 lodCamPos = context.Camera->GetPosition();
            float lodProjScalePx = projScalePx;
            if (context.Settings->FreezeNaniteLODCut) {
                if (!viewRes.HasFrozenLODCut) {
                    viewRes.FrozenLODCamWorldPosD = b.ViewOriginD + glm::dvec3(context.Camera->GetPosition());
                    viewRes.FrozenLODProjScalePx = projScalePx;
                    viewRes.FrozenLODIsPerspective = isPersp;
                    viewRes.HasFrozenLODCut = true;
                }
                lodCamPos = glm::vec3(viewRes.FrozenLODCamWorldPosD - b.ViewOriginD);
                lodProjScalePx = viewRes.FrozenLODProjScalePx;
                cutFlags |= kDAGCutFlagFreezeLODCut |
                            (viewRes.FrozenLODIsPerspective ? kDAGCutFlagFreezeLODPerspective : 0u);
            } else {
                viewRes.HasFrozenLODCut = false;
            }

            DAGCutConstants cutCB{};
            cutCB.CameraPosAndNear = glm::vec4(context.Camera->GetPosition(), std::max(0.001f, context.Camera->GetNearClip()));
            cutCB.ProjectionParams = glm::vec4(projScalePx, errThresh, static_cast<float>(std::max(1u, b.Height)), isPersp ? 1.0f : 0.0f);
            cutCB.Budgets = glm::uvec4(
                static_cast<uint32_t>(dagInputs.size()),
                m_Owner->m_DAGSelector.GetMaxOutputClusters(),
                512u,
                m_Owner->m_DAGSelector.GetMaxOutputClusters());
            if (histHiZValid) cutFlags |= kDAGCutFlagEnableHiZ;
            cutCB.FlagsAndArena = glm::uvec4(
                cutFlags,
                static_cast<uint32_t>(fs.GeometryArena->GetBuffer()->GetSize()),
                packedTessFade,
                0u);
            PackMatrixColumns(b.ViewProjectionZO, cutCB.ViewProjCol0, cutCB.ViewProjCol1, cutCB.ViewProjCol2, cutCB.ViewProjCol3);
            const glm::mat4 histPrevVP = histHiZValid
                ? (viewRes.HasPrevViewOrigin
                    ? LWCContract::RebaseViewProjectionForOriginShift(
                        viewRes.OcclusionHiZ.GetHistoryViewProj(), viewRes.PrevViewOriginD, b.ViewOriginD)
                    : viewRes.OcclusionHiZ.GetHistoryViewProj())
                : b.ViewProjectionZO;
            PackMatrixColumns(
                histPrevVP,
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
            cutCB.LODCameraPosAndScale = glm::vec4(lodCamPos, lodProjScalePx);

            const uint32_t arenaDepth = fs.GeometryArena->GetMaxAdmittedBVHDepth();
            const uint32_t minDepth = fs.DeformedSkinSlice.DeformedArenaBuffer ? 5u : 1u;
            const uint32_t maxActiveBVHDepth = std::clamp(std::max(arenaDepth + 1u, minDepth), 1u, kClusterDAGBVHMaxDepth);
            DAGInstanceCullOptions cull{};
            cull.Metadata = fs.InstanceSlice.CullMetaBuffer;
            // Keep compaction available for the paired suite B runs.
            cull.Strategy = DAGSeedStrategy::Fused;
            cull.RetestInstances = histHiZValid;
            cull.Identity = {b.ViewKey, context.View->GetFrameIndex(), fs.InstanceSlice.SliceGeneration,
                             capacity.Requested, capacity.Fallback};
            if (context.Settings->EnableSmallFeatureInstanceCull)
                cull.DefaultMinScreenSizePx = context.Settings->DefaultMinScreenSizePx;
            if (fs.ViewOverrides) {
                cull.DistanceScale = fs.ViewOverrides->MeshCulling.Distance;
                cull.ScreenSizeScale = fs.ViewOverrides->MeshCulling.ScreenSize;
            }
            if (fs.CaptureActive || fs.PlanarActive) cull.DistanceScale = cull.ScreenSizeScale = 0;
            if (!m_Owner->m_DAGSelector.Prepare(cutCB, dagInputs, *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer, &viewRes.OcclusionHiZ, fs.DeformedSkinSlice.DeformedArenaBuffer, b.VGBindings.Active ? &b.VGBindings : nullptr, maxActiveBVHDepth, fs.InstanceSlice.FoliageMetaBuffer, cull) ||
                !m_Owner->m_DAGSelector.DeclareSelectReads(*context.Graph, GetName(), *fs.GeometryArena->GetBuffer(), *fs.InstanceSlice.Buffer, fs.DeformedSkinSlice.DeformedArenaBuffer, b.VGBindings.Active ? &b.VGBindings : nullptr, fs.InstanceSlice.FoliageMetaBuffer)) {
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
                if ((!isCutout && swActive) || (isCutout && progSWActive)) cullParams.ModeFlags |= kGPUClusterCullSkipSWRaster;
                else cullParams.ModeFlags &= ~kGPUClusterCullSkipSWRaster;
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
                               m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p1Arg, p1Lkp, b.TimeParams, nullptr, vgPool) &&
                           m_Owner->m_Pass.PrepareCutoutMeshIndirectSlot(
                               c, b.ViewProjectionZO, context.Camera->GetPosition(),
                               fs.GeometryArena->GetBuffer(), fs.InstanceSlice.Buffer,
                               m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p2Arg, p2Lkp, b.TimeParams, nullptr, vgPool))
                        : (m_Owner->m_Pass.PrepareMeshIndirectSlot(
                               c, b.ViewProjectionZO, context.Camera->GetPosition(),
                               fs.GeometryArena->GetBuffer(), fs.InstanceSlice.Buffer,
                               m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p1Arg, p1Lkp, nullptr, vgPool) &&
                           m_Owner->m_Pass.PrepareMeshIndirectSlot(
                               3u + c, b.ViewProjectionZO, context.Camera->GetPosition(),
                               fs.GeometryArena->GetBuffer(), fs.InstanceSlice.Buffer,
                               m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p2Arg, p2Lkp, nullptr, vgPool));
                    if (!preparedMeshSlots) {
                        return RenderPassResult::Failed("VisBufferDAGSelect: PrepareMeshIndirectSlot failed: " + m_Owner->m_Pass.GetDiagnostic());
                    }
                }
            }

            cullParams.ModeFlags &= ~kGPUClusterCullSkipSWRaster;
            for (uint32_t w = 0u; w < kMaxActiveWPOPassSlots; ++w) {
                if ((m_Owner->m_ActiveWPOMask & (1u << w)) == 0u) continue;
                cullParams.RequiredFlags = kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident;
                cullParams.ExcludedFlags = useMeshShaderForFrame ? 0u : kGPUInstanceFlagDeformedArena;
                cullParams.BucketFilter = kGPUPipelineBucketWPOBase + w;
                if (!m_Owner->m_WPOCullers[w].PrepareTwoPhaseDAG(
                        fs.InstanceSlice, *fs.GeometryArena,
                        *m_Owner->m_DAGSelector.GetSelectedClustersBuffer(),
                        *m_Owner->m_DAGSelector.GetMeshTaskArgBuffer(),
                        m_Owner->m_DAGSelector.GetMaxOutputClusters(),
                        cullParams, viewRes.OcclusionHiZ,
                        useMeshShaderForFrame ? fs.DeformedSkinSlice.DeformedArenaBuffer : nullptr)) {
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
                            m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p1Arg, p1Lkp, b.TimeParams,
                            fs.DeformedSkinSlice.DeformedArenaBuffer, vgPool) &&
                        m_Owner->m_Pass.PrepareWPOMeshIndirectSlot(
                            kMaxActiveWPOPassSlots + w, b.ViewProjectionZO, context.Camera->GetPosition(),
                            fs.GeometryArena->GetBuffer(), fs.InstanceSlice.Buffer,
                            m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p2Arg, p2Lkp, b.TimeParams,
                            fs.DeformedSkinSlice.DeformedArenaBuffer, vgPool);
                    if (!preparedWPOSlots) {
                        return RenderPassResult::Failed("VisBufferDAGSelect: PrepareWPOMeshIndirectSlot failed: " + m_Owner->m_Pass.GetDiagnostic());
                    }
                }
            }
            for (uint32_t d = 0u; d < 6u; ++d) {
                if ((m_Owner->m_ActiveDeformedCullMask & (1u << d)) == 0u) continue;
                const bool isCutout = IsCutoutBucket(d);
                cullParams.RequiredFlags = kGPUInstanceFlagVisible | kGPUInstanceFlagDeformedArena |
                                           (isCutout ? kGPUInstanceFlagCutout : 0u);
                cullParams.ExcludedFlags = kGPUInstanceFlagHasWPO | (isCutout ? 0u : kGPUInstanceFlagCutout);
                if ((!isCutout && swActive) || (isCutout && progSWActive)) cullParams.ModeFlags |= kGPUClusterCullSkipSWRaster;
                else cullParams.ModeFlags &= ~kGPUClusterCullSkipSWRaster;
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
                    const bool preparedDeformedSlots = isCutout
                        ? (m_Owner->m_Pass.PrepareCutoutMeshIndirectSlot(
                               6u + (d - 3u), b.ViewProjectionZO, context.Camera->GetPosition(),
                               fs.GeometryArena->GetBuffer(), fs.InstanceSlice.Buffer,
                               m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p1Arg, p1Lkp, b.TimeParams,
                               fs.DeformedSkinSlice.DeformedArenaBuffer, vgPool) &&
                           m_Owner->m_Pass.PrepareCutoutMeshIndirectSlot(
                               9u + (d - 3u), b.ViewProjectionZO, context.Camera->GetPosition(),
                               fs.GeometryArena->GetBuffer(), fs.InstanceSlice.Buffer,
                               m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p2Arg, p2Lkp, b.TimeParams,
                               fs.DeformedSkinSlice.DeformedArenaBuffer, vgPool))
                        : (m_Owner->m_Pass.PrepareMeshIndirectSlot(
                               6u + d, b.ViewProjectionZO, context.Camera->GetPosition(),
                               fs.GeometryArena->GetBuffer(), fs.InstanceSlice.Buffer,
                               m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p1Arg, p1Lkp,
                               fs.DeformedSkinSlice.DeformedArenaBuffer, vgPool) &&
                           m_Owner->m_Pass.PrepareMeshIndirectSlot(
                               9u + d, b.ViewProjectionZO, context.Camera->GetPosition(),
                               fs.GeometryArena->GetBuffer(), fs.InstanceSlice.Buffer,
                               m_Owner->m_DAGSelector.GetSelectedClustersBuffer(), p2Arg, p2Lkp,
                               fs.DeformedSkinSlice.DeformedArenaBuffer, vgPool));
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
            m_Owner->m_ProgSWRasterActiveForFrame = false;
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
        if (!m_Recorder.BeginPass(GetName())) return RenderPassResult::Failed("VisBufferDAGSelect: BeginPass failed");
        if (m_Owner->m_HasEligibleDraws && m_Owner->m_DAGSelector.IsPrepared()) {
            if (!m_Owner->m_DAGSelector.RecordSelect(*context.Commands)) {
                return RenderPassResult::Failed("VisBufferDAGSelect: RecordSelect failed: " + m_Owner->m_DAGSelector.GetDiagnostic());
            }
            if (m_Owner->m_Binding->FrameState) m_Owner->m_Binding->FrameState->DispatchCount += 3u;
        }
        return {};
    }

    void VisibilityBufferScenePass::DAGSelectStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

} // namespace Kite::Passes
