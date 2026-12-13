#include "VSMShadowRaster.hpp"

#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include "GraphDisplacementMaps.hpp"
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include "VSMShadowRasterInternal.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <vector>

namespace Kite::Passes {

    using namespace Kite::Passes::Detail;

    uint32_t VSMShadowRaster::ResolveCutoutMaterialIndex(const RHI::RHIMaterial& mat, bool& outDisplaced) {
        outDisplaced = false;
        auto& reg = RHI::RHIBindlessRegistry::Get();
        if (!reg.IsInitialized()) {
            return 0u;
        }
        if (m_BindlessGeneration != reg.GetInitGeneration()) {
            m_CutoutMaterialCache.clear();
            m_BindlessGeneration = reg.GetInitGeneration();
        }

        outDisplaced = MaterialWantsVSMDisplacement(mat);
        const auto& desc = mat.GetDesc();
        const auto albedo = mat.GetTexture(RHI::RHITextureSlot::Albedo);
        const RHI::RHITexture* albedoPtr = (albedo && albedo->IsValid() && albedo->GetSRV()) ? albedo.get() : nullptr;
        const RHI::RHIResourceHandle albedoHandle = albedoPtr ? albedoPtr->GetHandle() : RHI::RHIResourceHandle{};

        // GetTexture returns default roughness for unbound height. It must never
        // take precedence over a real packed ORM, or displace a missing map.
        const auto heightSlot = mat.HasTexture(RHI::RHITextureSlot::Height)
            ? mat.GetTexture(RHI::RHITextureSlot::Height) : nullptr;
        const auto ormSlot = mat.HasTexture(RHI::RHITextureSlot::Roughness)
            ? mat.GetTexture(RHI::RHITextureSlot::Roughness) : nullptr;
        const bool hasExplicitHeight = (heightSlot && heightSlot->IsValid() && heightSlot->GetSRV());
        const bool useOrmHeight = !hasExplicitHeight && outDisplaced &&
                                  (desc.TextureMode == TextureMode::PackedORM || desc.PackORMHeightInAlpha ||
                                   desc.ShadingModel == RHI::RHIShadingModel::PackedORMTexturedPBR) &&
                                  (ormSlot && ormSlot->IsValid() && ormSlot->GetSRV());
        const RHI::RHITexture* heightPtr = hasExplicitHeight ? heightSlot.get() : (useOrmHeight ? ormSlot.get() : nullptr);
        const RHI::RHIResourceHandle heightHandle = heightPtr ? heightPtr->GetHandle() : RHI::RHIResourceHandle{};
        const uint64_t matGen = ComputeSpace9CasterMaterialGen(mat, outDisplaced);

        const uintptr_t key = reinterpret_cast<uintptr_t>(&mat);
        if (auto it = m_CutoutMaterialCache.find(key); it != m_CutoutMaterialCache.end()) {
            auto& entry = it->second;
            if (entry.Generation == matGen &&
                entry.AlbedoTex == albedoPtr &&
                entry.AlbedoTexHandle.Slot == albedoHandle.Slot &&
                entry.AlbedoTexHandle.Generation == albedoHandle.Generation &&
                entry.HeightTex == heightPtr &&
                entry.HeightTexHandle.Slot == heightHandle.Slot &&
                entry.HeightTexHandle.Generation == heightHandle.Generation &&
                entry.MaterialBindless.IsValid()) {
                return reg.ResolveMaterialIndex(entry.MaterialBindless);
            }
            if (entry.MaterialBindless.IsValid()) {
                (void)reg.UnregisterMaterialRecord(entry.MaterialBindless, {});
            }
            if (entry.AlbedoBindless.IsValid()) {
                (void)reg.UnregisterTextureDeferred(entry.AlbedoBindless, {});
            }
            if (entry.HeightBindless.IsValid()) {
                (void)reg.UnregisterTextureDeferred(entry.HeightBindless, {});
            }
            m_CutoutMaterialCache.erase(it);
        }

        CachedCutoutMaterial entry{};
        entry.Generation = matGen;
        entry.AlbedoTex = albedoPtr;
        entry.AlbedoTexHandle = albedoHandle;
        entry.HeightTex = heightPtr;
        entry.HeightTexHandle = heightHandle;

        uint32_t albedoIdx = reg.GetFallbackWhiteIndex();
        uint32_t ormIdx = reg.GetFallbackHalfRoughnessIndex();
        uint32_t heightIdx = 0u;
        uint16_t texFlags = 0u;
        if (albedoPtr) {
            entry.AlbedoBindless = reg.RegisterTextureHandle(*albedoPtr);
            if (entry.AlbedoBindless.IsValid()) {
                albedoIdx = reg.ResolveTexture2DIndex(entry.AlbedoBindless);
                texFlags |= 8u; // kVisMaterialFlagHasAlbedoTex
            }
        }
        if (heightPtr) {
            entry.HeightBindless = reg.RegisterTextureHandle(*heightPtr);
            if (entry.HeightBindless.IsValid()) {
                const uint32_t resolvedHIdx = reg.ResolveTexture2DIndex(entry.HeightBindless);
                if (hasExplicitHeight) {
                    heightIdx = resolvedHIdx;
                } else {
                    ormIdx = resolvedHIdx;
                    heightIdx = resolvedHIdx;
                    texFlags |= 512u; // kVisMaterialFlagPackedORM
                }
            }
        }

        const uint8_t shadingMode = (desc.TextureMode == TextureMode::PackedORM)
            ? 6u
            : static_cast<uint8_t>(std::min<uint32_t>(static_cast<uint32_t>(desc.ShadingModel), 6u));
        RHI::GPUBindlessMaterialRecord rec{};
        rec.BaseColor = desc.BaseColor;
        rec.UVAndCoat = glm::vec4(desc.UVScale.x, desc.UVScale.y, desc.UVOffset.x, desc.UVOffset.y);
        rec.SheenAndSSS.w = std::clamp(desc.AlphaCutoff, 0.0f, 1.0f);
        rec.TextureIndices0 = { albedoIdx, reg.GetFallbackFlatNormalIndex(), ormIdx, reg.GetFallbackBlackIndex() };
        rec.TextureIndices1AndMeta = {
            reg.GetFallbackWhiteIndex(),
            reg.GetFallbackBlackIndex(),
            RHI::PackBindlessMaterialMeta(RHI::RHIBindlessRegistry::SamplerAniso16xIndex, shadingMode, texFlags),
            1u
        };
        if (outDisplaced) {
            const ResolvedSurface resolved = MaterialResolver::Resolve(mat);
            const RHI::GPUMaterialReliefRecord reliefRec = resolved.ToBindlessReliefRecord(heightIdx, hasExplicitHeight && heightIdx >= 4u);
            entry.MaterialBindless = reg.RegisterMaterialRecord(rec, reliefRec);
        } else {
            entry.MaterialBindless = reg.RegisterMaterialRecord(rec);
        }
        if (!entry.MaterialBindless.IsValid()) {
            if (entry.AlbedoBindless.IsValid()) {
                (void)reg.UnregisterTextureDeferred(entry.AlbedoBindless, {});
            }
            if (entry.HeightBindless.IsValid()) {
                (void)reg.UnregisterTextureDeferred(entry.HeightBindless, {});
            }
            return 0u;
        }
        const uint32_t matIdx = reg.ResolveMaterialIndex(entry.MaterialBindless);
        m_CutoutMaterialCache.emplace(key, std::move(entry));
        return matIdx;
    }

    uint32_t VSMShadowRaster::ResolveGraphMaterialIndex(const RenderMaterialData& matData,
                                                        bool& outHasWPO,
                                                        bool& outHasDisplacement,
                                                        ActiveVSMWPOGraphPass& outPass) {
        outHasWPO = false;
        outHasDisplacement = false;
        outPass = {};
        if (!matData.UseMaterialGraph || !m_Frame || !m_Frame->ProgramCache || !m_Device || matData.MaterialPath.empty()) {
            return 0u;
        }
        auto& reg = RHI::RHIBindlessRegistry::Get();
        if (!reg.IsInitialized()) {
            return 0u;
        }
        if (m_BindlessGeneration != reg.GetInitGeneration()) {
            m_CutoutMaterialCache.clear();
            m_BindlessGeneration = reg.GetInitGeneration();
        }

        const auto selected = m_Frame->ProgramCache->SelectMaterialGraph(
            matData.MaterialPath, *m_Device, m_FrameGraphFingerprints, matData.GraphPermutationKey);
        if (!selected.Generation || !selected.Generation->Native) {
            return 0u;
        }
        const auto& gen = *selected.Generation;
        const auto& native = *gen.Native;
        const bool isCutout = (gen.Program.SurfaceType == "Cutout" || gen.Program.SurfaceType == "AlphaCutout");
        const bool hasWPO = (native.HasVisWPOPass || gen.Program.Graph.UsesWPO) &&
                            native.VisMaterialEvalLayoutHash32 != 0u &&
                            native.VSMWPORasterVSBytecode.IsValid();
        const bool hasDisp = matData.UsesDisplacement || (matData.MaxDisplacementExtent > 1e-5f);
        if (!hasWPO && !isCutout && !hasDisp) {
            return 0u;
        }

        outHasWPO = hasWPO;
        outHasDisplacement = hasDisp;
        if (hasWPO) {
            outPass.LayoutHash32 = native.VisMaterialEvalLayoutHash32;
            outPass.WPOVS = native.VSMWPORasterVSBytecode;
            outPass.WPOMS = native.VSMWPOMeshMSBytecode;
        }

        MaterialGraphInstance instance{};
        for (const auto& ov : matData.GraphOverrides) {
            MaterialValue val{};
            val.Type = static_cast<MaterialValueType>(ov.Type);
            const size_t count = static_cast<size_t>(ov.Type) + 1u;
            val.Components.assign(ov.Value.begin(), ov.Value.begin() + count);
            instance.Overrides.emplace(ov.Name, std::move(val));
        }

        ResolvedSurface baseSurface{};
        baseSurface.Surface = StringToSurfaceType(gen.Program.SurfaceType);
        baseSurface.RenderQueue = (baseSurface.Surface == SurfaceType::Transparent) ? 3000
            : (baseSurface.Surface == SurfaceType::Additive) ? 3100
            : (baseSurface.Surface == SurfaceType::Cutout) ? 2450 : 2000;

        EngineMaterialValues engineVals{};
        engineVals.Time = m_Frame->TimeSeconds;
        engineVals.PrevTime = m_Frame->TimeSeconds;

        auto resolved = MaterialGraphRuntime::ResolveSurface(
            gen, baseSurface, instance, engineVals,
            matData.ProceduralTextureOverrides, matData.GraphTextureOverrides);
        auto* surface = std::get_if<ResolvedShaderSurface>(&resolved);
        if (!surface || surface->Surface.Fallback) {
            return 0u;
        }

        const uint32_t payloadBytes = (std::max)(uint32_t{ 64u }, native.VisMaterialEvalParamPayloadBytes);
        std::vector<uint8_t> paramBlock(payloadBytes, 0u);
        uint32_t header[16]{};
        for (uint32_t slot = 0u; slot < 8u; ++slot) {
            header[slot] = reg.GetFallbackWhiteIndex();
            header[8u + slot] = RHI::RHIBindlessRegistry::SamplerAniso16xIndex;
        }

        const RHI::RHITexture* firstAlbedoTex = nullptr;
        uint32_t firstAlbedoIdx = reg.GetFallbackWhiteIndex();
        uint16_t texFlags = 0u;
        std::array<std::shared_ptr<const RHI::RHITexture>, 8u> resolvedTexPtrs{};

        for (size_t i = 0u; i < surface->Textures.size() && i < 8u; ++i) {
            const auto& req = surface->Textures[i];
            const uint32_t slot = std::min<uint32_t>(req.Address.RegisterIndex, 7u);
            std::shared_ptr<const RHI::RHITexture> texPtr = req.Native;
            if ((!texPtr || !texPtr->IsValid()) && !req.ResolvedPath.empty() && m_Frame->MaterialTextures) {
                texPtr = m_Frame->MaterialTextures->Get(req.ResolvedPath, req.Role == TextureRole::Color);
            }
            if ((!texPtr || !texPtr->IsValid()) && req.FallbackNative && req.FallbackNative->IsValid()) {
                texPtr = req.FallbackNative;
            }
            if (texPtr && texPtr->IsValid() && texPtr->GetSRV()) {
                resolvedTexPtrs[slot] = texPtr;
                if (!firstAlbedoTex) {
                    firstAlbedoTex = texPtr.get();
                    texFlags |= 8u;
                }
            }

            uint32_t smpIdx = RHI::RHIBindlessRegistry::SamplerAniso16xIndex;
            for (const auto& sp : gen.Program.BindingPlan.Samplers) {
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
            header[8u + slot] = smpIdx;
        }

        // Pack CB payload before computing cache key (texture slots in header hashed by pointer identity)
        for (size_t i = 0u; i < 8u; ++i) {
            const auto& tp = resolvedTexPtrs[i];
            const uint64_t ptrVal = tp ? reinterpret_cast<uint64_t>(tp.get()) : 0ull;
            header[i] = static_cast<uint32_t>(ptrVal ^ (ptrVal >> 32u));
        }
        std::memcpy(paramBlock.data(), header, sizeof(header));
        for (const auto& cb : surface->Constants.Buffers) {
            if (cb.Address == ShaderAddress{ 0u, 2u } && !cb.Bytes.empty() && payloadBytes > 64u) {
                const size_t copyBytes = std::min<size_t>(cb.Bytes.size(), payloadBytes - 64u);
                std::memcpy(paramBlock.data() + 64u, cb.Bytes.data(), copyBytes);
                break;
            }
        }

        const float alphaCutoff = matData.RHIMaterialAsset
            ? std::clamp(matData.RHIMaterialAsset->GetDesc().AlphaCutoff, 0.0f, 1.0f)
            : 0.5f;

        uint64_t paramHash = 14695981039346656037ull;
        auto mixU64 = [&](uint64_t v) {
            paramHash ^= v;
            paramHash *= 1099511628211ull;
        };
        const auto graphHeight = Detail::GraphHeightOverride(matData, m_Frame->MaterialTextures);
        if (graphHeight) {
            mixU64(graphHeight->GetHandle().Slot);
            mixU64(graphHeight->GetHandle().Generation);
        }
        const auto heightUV = Detail::GraphHeightUV(matData);
        if (hasDisp) {
            for (int i = 0; i < 4; ++i) mixU64(std::bit_cast<uint32_t>(heightUV[i]));
            mixU64(matData.ContentRevision);
            for (const auto& ov : matData.ProceduralTextureOverrides) {
                if (!ov.Texture || !ov.SlotName.starts_with("TerrainTess")) continue;
                mixU64(ov.Texture->GetHandle().Slot);
                mixU64(ov.Texture->GetHandle().Generation);
                mixU64(ov.ContentRevision);
            }
        }
        mixU64(gen.ID);
        mixU64(native.VisMaterialEvalLayoutHash32);
        for (uint8_t b : paramBlock) {
            paramHash ^= b;
            paramHash *= 1099511628211ull;
        }
        mixU64(std::bit_cast<uint32_t>(alphaCutoff));
        mixU64(hasDisp ? std::bit_cast<uint32_t>(matData.MaxDisplacementExtent) : 0u);
        mixU64(hasDisp ? std::bit_cast<uint32_t>(matData.DisplacementCenter) : 0u);

        const uintptr_t key = reinterpret_cast<uintptr_t>(&matData);
        if (auto it = m_CutoutMaterialCache.find(key); it != m_CutoutMaterialCache.end()) {
            auto& existing = it->second;
            if (existing.Generation == paramHash &&
                existing.AlbedoTex == firstAlbedoTex &&
                existing.MaterialBindless.IsValid()) {
                return reg.ResolveMaterialIndex(existing.MaterialBindless);
            }
            if (existing.MaterialBindless.IsValid()) {
                (void)reg.UnregisterMaterialRecord(existing.MaterialBindless, {});
            }
            if (existing.ParamBlockBindless.IsValid()) {
                (void)reg.FreeMaterialGraphParamBlock(existing.ParamBlockBindless, {});
            }
            for (const auto& th : existing.ExtraTexBindless) {
                if (th.IsValid()) {
                    (void)reg.UnregisterTextureDeferred(th, {});
                }
            }
            m_CutoutMaterialCache.erase(it);
        }

        CachedCutoutMaterial entry{};
        entry.Generation = paramHash;
        entry.AlbedoTex = firstAlbedoTex;
        for (size_t i = 0u; i < 8u; ++i) {
            uint32_t texIdx = reg.GetFallbackWhiteIndex();
            if (i < resolvedTexPtrs.size() && resolvedTexPtrs[i]) {
                const auto th = reg.RegisterTextureHandle(*resolvedTexPtrs[i]);
                if (th.IsValid()) {
                    texIdx = reg.ResolveTexture2DIndex(th);
                    entry.ExtraTexBindless.push_back(th);
                    if (resolvedTexPtrs[i].get() == firstAlbedoTex) {
                        firstAlbedoIdx = texIdx;
                    }
                }
            }
            header[i] = texIdx;
        }
        std::memcpy(paramBlock.data(), header, sizeof(header));
        entry.ParamBlockBindless = reg.AllocateMaterialGraphParamBlock(paramBlock.data(), static_cast<uint32_t>(paramBlock.size()));
        if (!entry.ParamBlockBindless.IsValid()) {
            for (const auto& th : entry.ExtraTexBindless) {
                (void)reg.UnregisterTextureDeferred(th, {});
            }
            return 0u;
        }

        RHI::GPUBindlessMaterialRecord rec{};
        rec.BaseColor = matData.AlbedoColor;
        rec.UVAndCoat = heightUV;
        rec.SheenAndSSS.w = isCutout ? alphaCutoff : 0.0f;
        rec.TextureIndices0 = {
            firstAlbedoIdx,
            reg.GetFallbackFlatNormalIndex(),
            reg.GetFallbackHalfRoughnessIndex(),
            reg.GetFallbackBlackIndex()
        };
        rec.TextureIndices1AndMeta = {
            entry.ParamBlockBindless.Index,
            native.VisMaterialEvalLayoutHash32,
            RHI::PackBindlessMaterialMeta(RHI::RHIBindlessRegistry::SamplerAniso16xIndex, 5u, texFlags),
            1u
        };
        entry.MaterialBindless = hasDisp
            ? [&]() {
                  uint32_t hIdx = FindVSMGraphHeightTexIdx(surface->Textures, header, 8u);
                  if (graphHeight) {
                      const auto handle = reg.RegisterTextureHandle(*graphHeight);
                      if (handle.IsValid()) {
                          entry.ExtraTexBindless.push_back(handle);
                          hIdx = reg.ResolveTexture2DIndex(handle);
                      }
                  }
                  RHI::GPUMaterialReliefRecord reliefRec = surface->Surface.ToBindlessReliefRecord(hIdx, hIdx >= 4u);
                  if (hIdx >= 4u) reliefRec.HeightMapAndMeta.z |= RHI::kMaterialReliefFlagHasHeightTex;
                  if (matData.MaxDisplacementExtent > 1e-5f) {
                      reliefRec.ReliefParams.w = matData.MaxDisplacementExtent;
                      std::memcpy(&reliefRec.HeightMapAndMeta.y, &matData.DisplacementCenter, sizeof(float));
                  }
                  if ((reliefRec.HeightMapAndMeta.z & 0xFu) == 0u) {
                      reliefRec.HeightMapAndMeta.z = (reliefRec.HeightMapAndMeta.z & ~0xFu) | 2u;
                  }
                  if (!isCutout) {
                      Detail::BindTerrainHeight(matData, rec, reliefRec, [&](const auto* texture) {
                          const auto handle = reg.RegisterTextureHandle(*texture);
                          if (!handle.IsValid()) return 0u;
                          entry.ExtraTexBindless.push_back(handle);
                          return reg.ResolveTexture2DIndex(handle);
                      });
                  }
                  return reg.RegisterMaterialRecord(rec, reliefRec);
              }()
            : reg.RegisterMaterialRecord(rec);
        if (!entry.MaterialBindless.IsValid()) {
            (void)reg.FreeMaterialGraphParamBlock(entry.ParamBlockBindless, {});
            for (const auto& th : entry.ExtraTexBindless) {
                (void)reg.UnregisterTextureDeferred(th, {});
            }
            return 0u;
        }
        const uint32_t matIdx = reg.ResolveMaterialIndex(entry.MaterialBindless);
        m_CutoutMaterialCache.emplace(key, std::move(entry));
        return matIdx;
    }

    void VSMShadowRaster::RegisterSpace9CasterForMaterial(const RenderMaterialData& matData, uint32_t& outEntry) {
        outEntry = 0u;
        if (matData.UseMaterialGraph) {
            bool hasWPO = false;
            bool hasDisp = false;
            ActiveVSMWPOGraphPass pass{};
            const uint32_t matIdx = ResolveGraphMaterialIndex(matData, hasWPO, hasDisp, pass);
            if (matIdx != 0u) {
                outEntry = matIdx | (hasWPO ? kVSMInstMatFlagGraphWPO : 0u) | (hasDisp ? kVSMInstMatFlagDisplaced : 0u);
                m_FrameHasSpace9Casters = true;
                if (hasWPO && pass.LayoutHash32 != 0u) {
                    const bool found = std::any_of(
                        m_FrameWPOGraphPasses.begin(), m_FrameWPOGraphPasses.end(),
                        [&](const auto& existing) { return existing.LayoutHash32 == pass.LayoutHash32; });
                    if (!found) {
                        m_FrameWPOGraphPasses.push_back(std::move(pass));
                    }
                }
            }
        } else if (const auto& rhiMat = matData.RHIMaterialAsset) {
            const bool wantsDisp = matData.UsesDisplacement || (matData.MaxDisplacementExtent > 1e-5f) ||
                                   MaterialWantsVSMDisplacement(*rhiMat);
            if (rhiMat->GetSurfaceType() == SurfaceType::Cutout || wantsDisp) {
                bool isDisplaced = false;
                const uint32_t matIdx = ResolveCutoutMaterialIndex(*rhiMat, isDisplaced);
                if (matIdx != 0u) {
                    outEntry = matIdx | (isDisplaced ? kVSMInstMatFlagDisplaced : 0u);
                    m_FrameHasSpace9Casters = true;
                }
            }
        }
    }

    RenderPassResult VSMShadowRaster::ShadowRasterStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner->m_Initialized || !m_Owner->m_RasterReady ||
            !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled ||
            !m_Owner->m_Frame->Manager || !m_Owner->m_Frame->Manager->IsInitialized() ||
            !m_Owner->m_Frame->ClusterCull || !m_Owner->m_Frame->ClusterCull->IsComputeReady() ||
            m_Owner->m_Frame->Manager->GetDirtyTileCount() == 0u ||
            !context.Capabilities.Compute) {
            return { RenderPassStatus::Disabled, "VSMShadowRaster bypassed (no dirty tiles)" };
        }
        return {};
    }

    void VSMShadowRaster::ShadowRasterStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled ||
            !m_Owner->m_Frame->Manager || !m_Owner->m_Frame->ClusterCull) {
            return;
        }
        size_t slotIdx = 0u;
        if (m_Owner->AcquireSlot(slotIdx)) {
            m_Owner->m_ActiveSlot = slotIdx;
        }
        auto& slot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];
        const auto& f = *m_Owner->m_Frame;
        auto* mgr = f.Manager;
        auto* cull = f.ClusterCull;
        auto& mgrSlot = mgr->GetActiveSlot();

        (void)m_Owner->EnsureSlotMaterialBufferCapacity(slot, f.InstanceCount);

        const auto physPoolRes = graph.Import(
            "VSMPhysicalPagePool",
            mgr->GetPhysicalPagePoolTexture().GetNative(),
            mgr->IsPhysicalPoolInitializedOnGPU());
        graph.AddPass(
            GetName(),
            { { physPoolRes, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite } },
            { "VSMClusterCull" });

        (void)graph.DeclareBuffer(GetName(), mgrSlot.ViewDescUploadBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        (void)graph.DeclareBuffer(GetName(), mgr->GetVirtualPageTableBuffer().AcquireLease(),
                                  RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::ShaderResourceRead,
                                  RenderGraph::Access::ReadWrite, true);
        (void)graph.DeclareBuffer(GetName(), cull->GetSWQueueBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(GetName(), cull->GetHWQueueBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(GetName(), cull->GetSelectedClustersBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(GetName(), cull->GetIndirectArgsBuffer().AcquireLease(), RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(GetName(), slot.InstanceMaterialIndexBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        if (f.WindCBV) {
            (void)graph.DeclareRead(GetName(), f.WindCBV);
        } else if (slot.WindCB.IsValid()) {
            (void)graph.DeclareBuffer(GetName(), slot.WindCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer);
        }

        if (f.GeometryArenaBuffer && f.GeometryArenaBuffer->IsValid() &&
            f.InstancesBuffer && f.InstancesBuffer->IsValid() && f.InstanceCount > 0u) {
            (void)graph.DeclareBuffer(GetName(), f.InstancesBuffer->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            (void)graph.DeclareBuffer(GetName(), f.GeometryArenaBuffer->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            if (f.DeformedArenaBuffer && f.DeformedArenaBuffer->IsValid() && f.DeformedArenaBuffer != f.GeometryArenaBuffer) {
                (void)graph.DeclareBuffer(GetName(), f.DeformedArenaBuffer->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            } else {
                (void)graph.DeclareBuffer(
                    GetName(), m_Owner->m_FallbackSpace8Buffer.AcquireLease(),
                    RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
            }
            if (f.VGPagePoolBuffer && f.VGPagePoolBuffer->IsValid() && f.VGPagePoolBuffer != f.GeometryArenaBuffer) {
                (void)graph.DeclareBuffer(GetName(), f.VGPagePoolBuffer->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            }
        } else {
            (void)graph.DeclareBuffer(
                GetName(), m_Owner->m_FallbackSpace8Buffer.AcquireLease(),
                RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        }

        m_Owner->m_FrameInstMatIndices.assign(f.InstanceCount, 0u);
        m_Owner->m_FrameWPOGraphPasses.clear();
        m_Owner->m_FrameGraphFingerprints.clear();
        m_Owner->m_FrameHasSpace9Casters = false;
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (m_Owner->m_HWSpace9Enabled && bindless.IsInitialized()) {
            if (f.InstanceCount > 0u && f.World && f.InstanceSlice && f.InstanceSlice->Valid) {
                const auto& map = f.InstanceSlice->WorldMeshToInstanceIndex;
                for (size_t mi = 0u; mi < f.World->Meshes.size() && mi < map.size(); ++mi) {
                    const uint32_t gpuInst = map[mi];
                    if (gpuInst >= f.InstanceCount) continue;
                    m_Owner->RegisterSpace9CasterForMaterial(
                        f.World->GetMaterialRecord(f.World->Meshes[mi]), m_Owner->m_FrameInstMatIndices[gpuInst]);
                }
                const auto& instRanges = f.InstanceSlice->WorldInstancedBatchRanges;
                for (size_t bi = 0u; bi < f.World->InstancedBatches.size() && bi < instRanges.size(); ++bi) {
                    const auto& batch = f.World->InstancedBatches[bi];
                    const auto& range = instRanges[bi];
                    if (!batch.Visible || batch.ShadowPolicy == RenderFoliageShadowPolicy::None ||
                        range.InstanceCount == 0u ||
                        range.FirstInstance + range.InstanceCount > f.InstanceCount) {
                        continue;
                    }
                    uint32_t batchEntry = 0u;
                    m_Owner->RegisterSpace9CasterForMaterial(batch.Material, batchEntry);
                    if (batchEntry != 0u) {
                        for (uint32_t ii = 0u; ii < range.InstanceCount; ++ii) {
                            m_Owner->m_FrameInstMatIndices[range.FirstInstance + ii] = batchEntry;
                        }
                    }
                }
                const auto& skinMap = f.InstanceSlice->WorldSkinToInstanceIndex;
                for (size_t si = 0u; si < f.World->Skins.size() && si < skinMap.size(); ++si) {
                    const uint32_t gpuInst = skinMap[si];
                    if (gpuInst >= f.InstanceCount) continue;
                    const auto& skin = f.World->Skins[si];
                    if (!skin.Visible || skin.SubmeshMaterials.empty()) continue;
                    m_Owner->RegisterSpace9CasterForMaterial(
                        skin.SubmeshMaterials[0], m_Owner->m_FrameInstMatIndices[gpuInst]);
                }
            }
            if (m_Owner->m_FrameHasSpace9Casters) {
                // Freeze the descriptor set before declaring its resources. Later visibility
                // passes can register new textures before Prepare runs (e.g. a detail mask).
                const bool useMeshHW = !f.ForceHWIndexedFallback && m_Owner->m_RasterHWMeshPSO &&
                                       slot.HWMeshSpace2Set && slot.HWMeshSpace8Set;
                auto* hwS9 = useMeshHW ? slot.HWMeshSpace9Set : slot.HWFallbackSpace9Set;
                m_Space9Ready = false;
                if (!hwS9 || !bindless.FlushMaterialHeap()) return;
                const auto& reg = RHI::RHIBindlessRegistry::Get();
                const uint64_t initGen = reg.GetInitGeneration();
                const uint64_t resGen = reg.GetResourceGeneration();
                const size_t s9Mode = useMeshHW ? 1u : 0u;
                const bool needsInit = (slot.HWSpace9InitGen[s9Mode] != initGen);
                const bool needsRefresh = (slot.HWSpace9ResGen[s9Mode] != resGen);
                if (needsInit || needsRefresh) {
                    if (!RHI::RHIBindlessRegistry::Get().PopulateSpace9DescriptorSet(slot.Pool, hwS9)) {
                        return;
                    }
                    slot.HWSpace9InitGen[s9Mode] = initGen;
                    slot.HWSpace9ResGen[s9Mode] = resGen;
                }
                m_Space9Ready = true;
                (void)graph.DeclareBuffer(
                    GetName(), bindless.GetMaterialHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
                if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
                    (void)graph.DeclareBuffer(
                        GetName(), bindless.GetMaterialGraphParamHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
                }
                if (bindless.GetMaterialReliefHeapBuffer().IsValid()) {
                    (void)graph.DeclareBuffer(
                        GetName(), bindless.GetMaterialReliefHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
                }
                for (nri::Descriptor* texSRV : bindless.CollectActiveTextureSRVs()) {
                    if (texSRV) {
                        (void)graph.DeclareRead(GetName(), texSRV);
                    }
                }
            }
        }
    }

    RenderPassResult VSMShadowRaster::ShadowRasterStagePass::Prepare(const RenderPassContext&) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled ||
            !m_Owner->m_Frame->Manager || !m_Owner->m_Frame->ClusterCull) {
            return RenderPassResult::Failed("VSMShadowRaster: missing frame binding");
        }
        const auto& f = *m_Owner->m_Frame;
        auto* mgr = f.Manager;
        auto* cull = f.ClusterCull;
        auto& mgrSlot = mgr->GetActiveSlot();
        auto& slot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];

        if (f.InstanceCount > 0u) {
            if (!slot.InstanceMaterialIndexBuffer.UpdateData(
                    m_Owner->m_FrameInstMatIndices.data(), m_Owner->m_FrameInstMatIndices.size() * sizeof(uint32_t))) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating instance material indices");
            }
        }
        if (!f.WindCBV && slot.WindCB.IsValid()) {
            const RenderWindEnvironment wind = f.World ? f.World->Wind : RenderWindEnvironment{};
            std::array<uint8_t, (sizeof(RenderWindEnvironment) + 255u) & ~255u> paddedWind{};
            std::memcpy(paddedWind.data(), &wind, sizeof(RenderWindEnvironment));
            if (!slot.WindCB.UpdateData(paddedWind.data(), paddedWind.size())) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating fallback WindCB");
            }
        }

        const std::array<nri::Descriptor*, 1> poolUav = { mgr->GetPhysicalPagePoolTexture().GetUAV() };
        const std::array<nri::Descriptor*, 3> swS2Srvs = {
            mgrSlot.ViewDescUploadBuffer.GetSRV(),
            cull->GetSWQueueBuffer().GetSRV(),
            cull->GetSelectedClustersBuffer().GetSRV()
        };
        const std::array<nri::Descriptor*, 3> hwS2Srvs = {
            mgrSlot.ViewDescUploadBuffer.GetSRV(),
            cull->GetHWQueueBuffer().GetSRV(),
            cull->GetSelectedClustersBuffer().GetSRV()
        };
        const std::array<nri::Descriptor*, 1> finUavs = { mgr->GetVirtualPageTableBuffer().GetUAV() };
        if (!poolUav[0] || !swS2Srvs[0] || !swS2Srvs[1] || !swS2Srvs[2] || !hwS2Srvs[1] || !finUavs[0]) {
            return RenderPassResult::Failed("VSMShadowRaster: missing SW/Finalize descriptor handles");
        }
        if (slot.LastSWPoolUAV != poolUav[0]) {
            if (!slot.Pool.UpdateTextureRange(slot.SWSpace2Set, 0u, 0u, poolUav)) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating SW pool UAV descriptor");
            }
            slot.LastSWPoolUAV = poolUav[0];
        }
        if (slot.LastSWS2SRVs[0] != swS2Srvs[0] || slot.LastSWS2SRVs[1] != swS2Srvs[1] || slot.LastSWS2SRVs[2] != swS2Srvs[2]) {
            if (!slot.Pool.UpdateBufferRange(slot.SWSpace2Set, 1u, 0u, swS2Srvs)) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating SW space2 SRVs");
            }
            for (size_t i = 0u; i < 3u; ++i) slot.LastSWS2SRVs[i] = swS2Srvs[i];
        }
        if (slot.LastFinUAV != finUavs[0]) {
            if (!slot.Pool.UpdateBufferRange(slot.FinalizeSpace2Set, 0u, 0u, finUavs)) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating Finalize UAV");
            }
            slot.LastFinUAV = finUavs[0];
        }

        const bool useLiveGeo = f.GeometryArenaBuffer && f.GeometryArenaBuffer->IsValid() &&
                                f.InstancesBuffer && f.InstancesBuffer->IsValid() && f.InstanceCount > 0u;
        const bool useLiveDeform = useLiveGeo && f.DeformedArenaBuffer && f.DeformedArenaBuffer->IsValid();
        const bool useLiveVGPool = useLiveGeo && f.VGPagePoolBuffer && f.VGPagePoolBuffer->IsValid();
        nri::Descriptor* deformSrv = useLiveDeform ? f.DeformedArenaBuffer->GetSRV() : m_Owner->m_FallbackSpace8Buffer.GetSRV();
        nri::Descriptor* vgPoolSrv = useLiveVGPool
            ? f.VGPagePoolBuffer->GetSRV()
            : (useLiveGeo ? f.GeometryArenaBuffer->GetSRV() : m_Owner->m_FallbackSpace8Buffer.GetSRV());
        const std::array<nri::Descriptor*, 4> swS8Srvs = {
            useLiveGeo ? f.InstancesBuffer->GetSRV() : m_Owner->m_FallbackSpace8Buffer.GetSRV(),
            useLiveGeo ? f.GeometryArenaBuffer->GetSRV() : m_Owner->m_FallbackSpace8Buffer.GetSRV(),
            deformSrv,
            vgPoolSrv
        };
        const std::array<nri::Descriptor*, 5> hwS8Srvs = {
            swS8Srvs[0],
            swS8Srvs[1],
            slot.InstanceMaterialIndexBuffer.GetSRV(),
            deformSrv,
            vgPoolSrv
        };
        if (!swS8Srvs[0] || !swS8Srvs[1] || !swS8Srvs[2] || !swS8Srvs[3] ||
            !hwS8Srvs[2] || !hwS8Srvs[3] || !hwS8Srvs[4]) {
            return RenderPassResult::Failed("VSMShadowRaster: missing space8 descriptor handles");
        }
        if (slot.LastSWS8SRVs[0] != swS8Srvs[0] || slot.LastSWS8SRVs[1] != swS8Srvs[1] ||
            slot.LastSWS8SRVs[2] != swS8Srvs[2] || slot.LastSWS8SRVs[3] != swS8Srvs[3]) {
            if (!slot.Pool.UpdateBufferRange(slot.SWSpace8Set, 0u, 0u, swS8Srvs)) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating SW space8 descriptor set");
            }
            for (size_t i = 0u; i < 4u; ++i) slot.LastSWS8SRVs[i] = swS8Srvs[i];
        }

        const bool useMeshHW = !f.ForceHWIndexedFallback && (m_Owner->m_RasterHWMeshPSO != nullptr) &&
                               slot.HWMeshSpace2Set && slot.HWMeshSpace8Set;
        const bool useOpaqueHW = m_Owner->m_HWSpace9Enabled && !m_Owner->m_FrameHasSpace9Casters &&
                                 (useMeshHW
                                     ? (m_Owner->m_RasterHWMeshOpaquePSO != nullptr && slot.HWMeshOpaqueSpace2Set && slot.HWMeshOpaqueSpace8Set)
                                     : (m_Owner->m_RasterHWFallbackOpaquePSO != nullptr && slot.HWFallbackOpaqueSpace2Set && slot.HWFallbackOpaqueSpace8Set));
        const size_t hwMode = (useMeshHW ? 1u : 0u) + (useOpaqueHW ? 2u : 0u);
        nri::DescriptorSet* hwS2 = useOpaqueHW
            ? (useMeshHW ? slot.HWMeshOpaqueSpace2Set : slot.HWFallbackOpaqueSpace2Set)
            : (useMeshHW ? slot.HWMeshSpace2Set : slot.HWFallbackSpace2Set);
        nri::DescriptorSet* hwS8 = useOpaqueHW
            ? (useMeshHW ? slot.HWMeshOpaqueSpace8Set : slot.HWFallbackOpaqueSpace8Set)
            : (useMeshHW ? slot.HWMeshSpace8Set : slot.HWFallbackSpace8Set);
        nri::DescriptorSet* hwS9 = useOpaqueHW ? nullptr : (useMeshHW ? slot.HWMeshSpace9Set : slot.HWFallbackSpace9Set);
        if (slot.LastHWS2PoolUAV[hwMode] != poolUav[0]) {
            if (!slot.Pool.UpdateTextureRange(hwS2, 0u, 0u, poolUav)) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating HW pool UAV descriptor");
            }
            slot.LastHWS2PoolUAV[hwMode] = poolUav[0];
        }
        if (slot.LastHWS2SRVs[hwMode][0] != hwS2Srvs[0] || slot.LastHWS2SRVs[hwMode][1] != hwS2Srvs[1] || slot.LastHWS2SRVs[hwMode][2] != hwS2Srvs[2]) {
            if (!slot.Pool.UpdateBufferRange(hwS2, 1u, 0u, hwS2Srvs)) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating HW space2 SRVs");
            }
            for (size_t i = 0u; i < 3u; ++i) slot.LastHWS2SRVs[hwMode][i] = hwS2Srvs[i];
        }
        if (slot.LastHWS8SRVs[hwMode][0] != hwS8Srvs[0] || slot.LastHWS8SRVs[hwMode][1] != hwS8Srvs[1] ||
            slot.LastHWS8SRVs[hwMode][2] != hwS8Srvs[2] || slot.LastHWS8SRVs[hwMode][3] != hwS8Srvs[3] ||
            slot.LastHWS8SRVs[hwMode][4] != hwS8Srvs[4]) {
            if (!slot.Pool.UpdateBufferRange(hwS8, 0u, 0u, hwS8Srvs)) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating HW space8 descriptor set");
            }
            for (size_t i = 0u; i < 5u; ++i) slot.LastHWS8SRVs[hwMode][i] = hwS8Srvs[i];
        }
        if (m_Owner->m_FrameHasSpace9Casters && (!hwS9 || !m_Space9Ready))
            return RenderPassResult::Failed("VSMShadowRaster: failed populating HW space9 descriptor set");
        return {};
    }

    RenderPassResult VSMShadowRaster::ShadowRasterStagePass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Owner->m_Frame.has_value() ||
            !m_Owner->m_Frame->Manager || !m_Owner->m_Frame->ClusterCull) {
            return RenderPassResult::Failed("VSMShadowRaster: missing command buffer or frame binding");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VSMShadowRaster: RenderGraph BeginPass failed");
        }

        auto& cmd = *context.Commands;
        const auto& f = *m_Owner->m_Frame;
        auto* mgr = f.Manager;
        auto* cull = f.ClusterCull;
        auto& mgrSlot = mgr->GetActiveSlot();
        auto& slot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];

        slot.InFlight = true;
        slot.Completion = {};
        m_Owner->m_RecordedThisFrame = true;

        cmd.KeepAlive(slot.Pool.AcquireLease());
        cmd.KeepAlive(mgr->GetPhysicalPagePoolTexture().AcquireLease());
        cmd.KeepAlive(mgrSlot.ViewDescUploadBuffer.AcquireLease());
        cmd.KeepAlive(mgr->GetVirtualPageTableBuffer().AcquireLease());
        cmd.KeepAlive(cull->GetSWQueueBuffer().AcquireLease());
        cmd.KeepAlive(cull->GetHWQueueBuffer().AcquireLease());
        cmd.KeepAlive(cull->GetSelectedClustersBuffer().AcquireLease());
        cmd.KeepAlive(cull->GetIndirectArgsBuffer().AcquireLease());
        cmd.KeepAlive(slot.InstanceMaterialIndexBuffer.AcquireLease());
        if (!f.WindCBV && slot.WindCB.IsValid()) {
            cmd.KeepAlive(slot.WindCB.AcquireLease());
        }
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        const bool space9Ready = m_Owner->m_HWSpace9Enabled && bindless.IsInitialized();
        const bool space9Required = m_Owner->m_HWSpace9Enabled && m_Owner->m_FrameHasSpace9Casters;
        if (space9Ready && space9Required) {
            cmd.KeepAlive(bindless.GetMaterialHeapBuffer().AcquireLease());
            if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
                cmd.KeepAlive(bindless.GetMaterialGraphParamHeapBuffer().AcquireLease());
            }
            if (bindless.GetMaterialReliefHeapBuffer().IsValid()) {
                cmd.KeepAlive(bindless.GetMaterialReliefHeapBuffer().AcquireLease());
            }
        }
        if (f.GeometryArenaBuffer && f.GeometryArenaBuffer->IsValid() &&
            f.InstancesBuffer && f.InstancesBuffer->IsValid() && f.InstanceCount > 0u) {
            cmd.KeepAlive(f.InstancesBuffer->AcquireLease());
            cmd.KeepAlive(f.GeometryArenaBuffer->AcquireLease());
            if (f.DeformedArenaBuffer && f.DeformedArenaBuffer->IsValid()) {
                cmd.KeepAlive(f.DeformedArenaBuffer->AcquireLease());
            } else {
                cmd.KeepAlive(m_Owner->m_FallbackSpace8Buffer.AcquireLease());
            }
            if (f.VGPagePoolBuffer && f.VGPagePoolBuffer->IsValid()) {
                cmd.KeepAlive(f.VGPagePoolBuffer->AcquireLease());
            }
        } else {
            cmd.KeepAlive(m_Owner->m_FallbackSpace8Buffer.AcquireLease());
        }

        const auto& cfg = mgr->GetPoolConfig();
        const bool canDrawHW = !m_Owner->m_HWSpace9Enabled || space9Ready;
        if (f.InstanceCount > 0u && !mgr->GetViews().empty()) {
            // 1. Compute SW micro-cluster raster
            const VSMSWRasterPushConstants swPc{ cfg.PoolDim, cfg.PageSizeTexels, cfg.TilesPerAxis, kVSMMaxTileBins };
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner->m_SWLayout);
            slot.Pool.Bind(cmd.GetNative());
            RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, slot.SWSpace2Set, nri::BindPoint::COMPUTE);
            RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 1u, slot.SWSpace8Set, nri::BindPoint::COMPUTE);
            cmd.SetPipeline(m_Owner->m_RasterSWPSO);
            cmd.SetRootConstants(0u, &swPc, sizeof(swPc), nri::BindPoint::COMPUTE);
            cmd.DispatchIndirect(cull->GetIndirectArgsBuffer(), 8ull * sizeof(uint32_t));

            // 2. UAV sync CS -> FS on VSMPhysicalPagePool before attachmentless HW pass
            if (canDrawHW) {
                RHI::RHIBarrierGroup csToFs;
                csToFs.AddTexture({
                    mgr->GetPhysicalPagePoolTexture().GetNative(),
                    RHI::RHIResourceLayout::ShaderResourceStorage,
                    RHI::RHIResourceLayout::ShaderResourceStorage,
                    RHI::RHIAccess::ShaderResourceStorage,
                    RHI::RHIAccess::ShaderResourceStorage,
                    RHI::RHIPipelineStage::ComputeShader,
                    RHI::RHIPipelineStage::FragmentShader });
                cmd.PipelineBarrier(csToFs);

                // 3. Attachmentless UAV-only HW tile raster (MeshShader preferred, VS fallback supported; Opaque PSO skips space9)
                const bool useMeshHW = !f.ForceHWIndexedFallback && (m_Owner->m_RasterHWMeshPSO != nullptr) &&
                                       slot.HWMeshSpace2Set && slot.HWMeshSpace8Set;
                const bool useOpaqueHW = m_Owner->m_HWSpace9Enabled && !m_Owner->m_FrameHasSpace9Casters &&
                                         (useMeshHW
                                             ? (m_Owner->m_RasterHWMeshOpaquePSO != nullptr && slot.HWMeshOpaqueSpace2Set && slot.HWMeshOpaqueSpace8Set)
                                             : (m_Owner->m_RasterHWFallbackOpaquePSO != nullptr && slot.HWFallbackOpaqueSpace2Set && slot.HWFallbackOpaqueSpace8Set));
                const auto& hwLayout = useOpaqueHW
                    ? (useMeshHW ? m_Owner->m_HWMeshOpaqueLayout : m_Owner->m_HWFallbackOpaqueLayout)
                    : (useMeshHW ? m_Owner->m_HWMeshLayout : m_Owner->m_HWFallbackLayout);
                nri::Pipeline* hwPSO = useOpaqueHW
                    ? (useMeshHW ? m_Owner->m_RasterHWMeshOpaquePSO : m_Owner->m_RasterHWFallbackOpaquePSO)
                    : (useMeshHW ? m_Owner->m_RasterHWMeshPSO : m_Owner->m_RasterHWFallbackPSO);
                nri::DescriptorSet* hwS2 = useOpaqueHW
                    ? (useMeshHW ? slot.HWMeshOpaqueSpace2Set : slot.HWFallbackOpaqueSpace2Set)
                    : (useMeshHW ? slot.HWMeshSpace2Set : slot.HWFallbackSpace2Set);
                nri::DescriptorSet* hwS8 = useOpaqueHW
                    ? (useMeshHW ? slot.HWMeshOpaqueSpace8Set : slot.HWFallbackOpaqueSpace8Set)
                    : (useMeshHW ? slot.HWMeshSpace8Set : slot.HWFallbackSpace8Set);
                nri::DescriptorSet* hwS9 = useOpaqueHW ? nullptr : (useMeshHW ? slot.HWMeshSpace9Set : slot.HWFallbackSpace9Set);

                const VSMHWRasterPushConstants hwPc{
                    cfg.PoolDim, cfg.PageSizeTexels, cfg.TilesPerAxis, kVSMMaxTileBins,
                    PackShaderTimeBits(f.TimeSeconds), (space9Ready && !useOpaqueHW && m_Owner->m_FrameHasSpace9Casters) ? 1u : 0u, 0u, 0u
                };

                const nri::RenderingDesc emptyRender{};
                cmd.BeginRendering(emptyRender);
                cmd.SetViewport({ 0.0f, 0.0f, static_cast<float>(cfg.PoolDim), static_cast<float>(cfg.PoolDim), 0.0f, 1.0f });
                cmd.SetScissor({ 0, 0, static_cast<nri::Dim_t>(cfg.PoolDim), static_cast<nri::Dim_t>(cfg.PoolDim) });
                cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, hwLayout);
                cmd.SetRootDescriptor(0u, f.WindCBV ? f.WindCBV : slot.WindCB.GetCBV(), 0u, nri::BindPoint::GRAPHICS);
                slot.Pool.Bind(cmd.GetNative());
                RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, hwS2, nri::BindPoint::GRAPHICS);
                RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 1u, hwS8, nri::BindPoint::GRAPHICS);
                if (!useOpaqueHW && m_Owner->m_HWSpace9Enabled && hwS9) {
                    RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 2u, hwS9, nri::BindPoint::GRAPHICS);
                }
                cmd.SetPipeline(hwPSO);
                cmd.SetRootConstants(0u, &hwPc, sizeof(hwPc), nri::BindPoint::GRAPHICS);
                if (useMeshHW) {
                    (void)cmd.DrawMeshTasksIndirect(
                        cull->GetIndirectArgsBuffer(), 12ull * sizeof(uint32_t), 1u, sizeof(nri::DrawMeshTasksDesc));
                } else {
                    (void)cmd.RecordDrawIndirect(
                        cull->GetIndirectArgsBuffer(), 16ull * sizeof(uint32_t), 1u, sizeof(nri::DrawDesc));
                }
                for (const auto& wpoPass : m_Owner->m_FrameWPOGraphPasses) {
                    const auto& shaderCode = useMeshHW ? wpoPass.WPOMS : wpoPass.WPOVS;
                    if (wpoPass.LayoutHash32 == 0u || !shaderCode.IsValid()) {
                        continue;
                    }
                    nri::Pipeline* wpoPSO = m_Owner->GetOrCreateWPOGraphHWPipeline(
                        wpoPass.LayoutHash32, useMeshHW, shaderCode);
                    if (!wpoPSO) {
                        continue;
                    }
                    auto wpoPc = hwPc;
                    wpoPc.Pad0 = wpoPass.LayoutHash32;
                    cmd.SetPipeline(wpoPSO);
                    cmd.SetRootConstants(0u, &wpoPc, sizeof(wpoPc), nri::BindPoint::GRAPHICS);
                    if (useMeshHW) {
                        (void)cmd.DrawMeshTasksIndirect(
                            cull->GetIndirectArgsBuffer(), 12ull * sizeof(uint32_t), 1u, sizeof(nri::DrawMeshTasksDesc));
                    } else {
                        (void)cmd.RecordDrawIndirect(
                            cull->GetIndirectArgsBuffer(), 16ull * sizeof(uint32_t), 1u, sizeof(nri::DrawDesc));
                    }
                    if (f.DispatchCount) {
                        *f.DispatchCount += 1u;
                    }
                }
                cmd.EndRendering();
            }

            if (f.DispatchCount) {
                *f.DispatchCount += canDrawHW ? 2u : 1u;
            }
        }

        // 4. Flip Dirty -> Valid on GPU VSMVirtualPageTable so downstream readers see Valid==1, Dirty==0
        const uint32_t ptEntryCount = static_cast<uint32_t>(
            std::min<size_t>(mgr->GetCPUPageTable().size(), kVSMPageTableMaxEntries));
        if (ptEntryCount > 0u) {
            const VSMFinalizePageTablePush finPc{ ptEntryCount, kVSMPageFlagValid, kVSMPageFlagDirty, 0u };
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner->m_FinalizePTLayout);
            slot.Pool.Bind(cmd.GetNative());
            RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, slot.FinalizeSpace2Set, nri::BindPoint::COMPUTE);
            cmd.SetPipeline(m_Owner->m_FinalizePTPSO);
            cmd.SetRootConstants(0u, &finPc, sizeof(finPc), nri::BindPoint::COMPUTE);
            cmd.Dispatch((ptEntryCount + 63u) / 64u, 1u, 1u);
            if (f.DispatchCount) {
                *f.DispatchCount += 1u;
            }
        }
        cmd.TransitionBuffer(
            mgr->GetVirtualPageTableBuffer().GetNative(),
            RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIAccess::ShaderResourceRead,
            RHI::RHIPipelineStage::ComputeShader,
            RHI::RHIPipelineStage::ComputeShader | RHI::RHIPipelineStage::FragmentShader);

        mgr->MarkDirtyPagesRasterized();

        if (!cmd.IsRecording()) {
            return RenderPassResult::Failed("VSMShadowRaster: command recording failed: " + context.Graph->GetError());
        }
        return {};
    }

    void VSMShadowRaster::ShadowRasterStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

} // namespace Kite::Passes
