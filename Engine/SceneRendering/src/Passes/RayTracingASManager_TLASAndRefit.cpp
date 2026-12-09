#include <Kite/RayTracingASManager.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Kite {

    namespace {

        glm::mat4 FoliageRowTransformToMat4(const RenderFoliageInstancePOD& inst) {
            // Convert row-major 3x4 (row0, row1, row2) into GLM column-major mat4
            glm::mat4 m(1.0f);
            m[0][0] = inst.TransformRow0[0]; m[1][0] = inst.TransformRow0[1]; m[2][0] = inst.TransformRow0[2]; m[3][0] = inst.TransformRow0[3];
            m[0][1] = inst.TransformRow1[0]; m[1][1] = inst.TransformRow1[1]; m[2][1] = inst.TransformRow1[2]; m[3][1] = inst.TransformRow1[3];
            m[0][2] = inst.TransformRow2[0]; m[1][2] = inst.TransformRow2[1]; m[2][2] = inst.TransformRow2[2]; m[3][2] = inst.TransformRow2[3];
            return m;
        }

        float ComputeTransformedHalfExtent(const glm::vec3& bMin, const glm::vec3& bMax, const glm::mat4& xform) {
            const glm::vec3 half = (bMax - bMin) * 0.5f;
            const glm::vec3 sx(glm::length(glm::vec3(xform[0])),
                               glm::length(glm::vec3(xform[1])),
                               glm::length(glm::vec3(xform[2])));
            return glm::length(half * sx);
        }

        bool IsFoliageBitVisible(const std::vector<uint64_t>& mask, size_t idx) {
            if (mask.empty()) return true;
            const size_t word = idx >> 6u;
            if (word >= mask.size()) return true;
            return ((mask[word] >> (idx & 63u)) & 1ull) != 0ull;
        }

        uint64_t MakeSkinBLASKey(const RenderSkinInstance& skin, uint32_t skinIdx) {
            const uint64_t raw = skin.StableUUID ? static_cast<uint64_t>(skin.StableUUID)
                                                 : (0x9E3779B97F4A7C15ull ^ static_cast<uint64_t>(skinIdx + 1u));
            return (raw == 0ull) ? 1ull : raw;
        }

    } // namespace

    RenderPassResult RayTracingASManager::ASBuildStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner || !m_Owner->HasActiveWork()) {
            return { RenderPassStatus::Disabled, "RayTracingASBuild: RT disabled or no visible TLAS instances" };
        }
        return {};
    }

    void RayTracingASManager::ASBuildStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner || !m_Owner->HasActiveWork()) return;
        graph.AddPass(GetName(), {});
    }

    RenderPassResult RayTracingASManager::ASBuildStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->HasActiveWork() || !context.Graph) {
            return {};
        }
        if (!context.Graph->RequirePassFeatures(GetName(), { BackendFeature::RayTracing })) {
            return RenderPassResult::Failed("RayTracingASBuild: BackendFeature::RayTracing unsupported");
        }
        if (!m_Owner->DeclareASPass(*context.Graph)) {
            return RenderPassResult::Failed("RayTracingASBuild: DeclareASPass failed: " + context.Graph->GetError());
        }
        return {};
    }

    RenderPassResult RayTracingASManager::ASBuildStagePass::Record(const RenderPassContext& context) {
        KITE_PROFILE_SCOPE("RayTracingASBuild::Record");
        if (!m_Owner || !m_Owner->HasActiveWork() || !context.Commands) {
            return {};
        }
        if (context.Graph && !context.Graph->BeginPass(GetName(), *context.Commands)) {
            return RenderPassResult::Failed("RayTracingASBuild: RenderGraph BeginPass failed: " + context.Graph->GetError());
        }
        if (!m_Owner->RecordASPass(*context.Commands)) {
            return RenderPassResult::Failed("RayTracingASBuild: RecordASPass failed: " + m_Owner->GetDiagnostic());
        }
        return {};
    }

    void RayTracingASManager::ASBuildStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {}

    glm::mat4 RayTracingASManager::ComputeLWCRelativeTransform(const glm::mat4& worldTransform,
                                                               const glm::dvec3& viewOriginD) {
        if (viewOriginD == glm::dvec3(0.0)) {
            return worldTransform;
        }
        glm::mat4 rel = worldTransform;
        rel[3][0] = static_cast<float>(static_cast<double>(worldTransform[3][0]) - viewOriginD.x);
        rel[3][1] = static_cast<float>(static_cast<double>(worldTransform[3][1]) - viewOriginD.y);
        rel[3][2] = static_cast<float>(static_cast<double>(worldTransform[3][2]) - viewOriginD.z);
        return rel;
    }

    bool RayTracingASManager::EnsureSlotBuffers(uint32_t requiredInstanceCount, uint64_t requiredTLASScratch) {
        FrameSlot& slot = m_Slots[m_CurrSlotIndex];
        if (requiredInstanceCount == 0u) return false;

        const uint32_t targetCap = std::max(requiredInstanceCount, 64u);
        if (!slot.TLAS.IsValid() || slot.TLASCapacity < targetCap) {
            uint32_t allocCap = std::max(64u, slot.TLASCapacity * 2u);
            while (allocCap < targetCap) allocCap *= 2u;

            if (slot.TLAS.IsValid() && static_cast<bool>(slot.CompletionToken)) {
                m_ASRetireQueue.Retire(std::move(slot.TLAS), slot.CompletionToken);
            } else {
                slot.TLAS.Shutdown();
            }

            const auto tlasDesc = RHI::RHIAccelerationStructureDesc::TopLevel(
                allocCap,
                RHI::RHIAccelerationStructureFlags::PreferFastTrace,
                "RT_SceneTLAS_Slot" + std::to_string(m_CurrSlotIndex));
            if (!slot.TLAS.Init(tlasDesc)) {
                return false;
            }

            const uint64_t instBytes = static_cast<uint64_t>(allocCap) * sizeof(nri::TopLevelInstance);
            RHI::RHIBuffer newInstBuf;
            if (!newInstBuf.Init(RHI::RHIBufferDesc::ASBuildInput(
                    instBytes, 0u, RHI::RHIMemoryLocation::HostUpload,
                    "RT_TLASInstances_Slot" + std::to_string(m_CurrSlotIndex)))) {
                return false;
            }
            slot.InstanceBuffer = std::move(newInstBuf);

            RHI::RHIBuffer newMetaBuf;
            if (!newMetaBuf.Init(RHI::RHIBufferDesc::Structured(
                    allocCap, static_cast<uint32_t>(sizeof(GPURayTracingInstanceMeta)),
                    false, RHI::RHIMemoryLocation::HostUpload,
                    "RT_InstanceMeta_Slot" + std::to_string(m_CurrSlotIndex)))) {
                return false;
            }
            slot.MetaBuffer = std::move(newMetaBuf);
            slot.TLASCapacity = allocCap;
            slot.MetaCapacity = allocCap;
        }

        const uint64_t scratchReq = std::max<uint64_t>(std::max(requiredTLASScratch, slot.TLAS.GetBuildScratchSize()), 4096ull);
        if (!slot.ScratchBuffer.IsValid() || slot.ScratchCapacityBytes < scratchReq) {
            uint64_t newScratch = std::max<uint64_t>(65536ull, slot.ScratchCapacityBytes * 2ull);
            while (newScratch < scratchReq) newScratch *= 2ull;
            RHI::RHIBuffer newScratchBuf;
            if (!newScratchBuf.Init(RHI::RHIBufferDesc::ScratchBuffer(
                    newScratch, "RT_TLASScratch_Slot" + std::to_string(m_CurrSlotIndex)))) {
                return false;
            }
            slot.ScratchBuffer = std::move(newScratchBuf);
            slot.ScratchCapacityBytes = newScratch;
        }
        return true;
    }

    bool RayTracingASManager::PrepareFrame(const RenderWorld& world,
                                           const PerspectiveCamera& camera,
                                           const ComputeSkinningFrameSlice& skinSlice,
                                           MaterialTextureCache* materialTextures,
                                           const RayTracingBuildConfig& config,
                                           const RHI::RHICompletionToken& previousFrameToken,
                                           bool deformedWrittenInGraph) {
        m_FrameActive = false;
        m_Diagnostic.clear();
        if (!m_Initialized || !m_Device) {
            m_Diagnostic = "RayTracingASManager not initialized";
            return false;
        }

        m_CurrSlotIndex = (m_CurrSlotIndex + 1u) % FrameSlotCount;
        ++m_FrameCounter;
        m_ActiveConfig = config;
        m_CurrSkinSlice = skinSlice;
        m_DeformedWrittenInGraph = deformedWrittenInGraph;
        m_StaticBLASBuildsThisFrame.clear();
        m_DynamicSkinBuildsThisFrame.clear();
        m_TerrainProxyActiveThisFrame = false;
        m_TerrainProxyBLASUpdateOnly = false;
        m_PlannedInstances.clear();
        m_NeedCompactionReadbackInPass = false;

        m_Telemetry = {};
        m_Telemetry.FrameIndex = m_FrameCounter;
        m_Telemetry.Active = true;

        RetireStaleAndFlush(previousFrameToken);
        PrepareCompactions(config);

        const glm::dvec3 activeOriginD = world.HasViewOrigin ? glm::dvec3(0.0) : world.ViewOriginD;
        const glm::vec3 camRelPos = world.HasViewOrigin
            ? camera.MakeRelativeToOrigin(world.ViewOriginD).GetPosition()
            : glm::vec3(camera.GetWorldPositionD() - world.ViewOriginD);

        const uint32_t maxInstances = std::max(1u, config.MaxTLASInstances);
        const float maxRayDist = std::max(1.0f, config.MaxRayDistanceMeters);
        const float maxFoliageDist = std::clamp(config.FoliageCullDistanceMeters, 1.0f, maxRayDist);

        // 1. Static meshes & M43 terrain chunks
        for (const auto& inst : world.Meshes) {
            if (inst.MeshIndex == kInvalidRenderTableIndex || inst.MeshIndex >= world.MeshTable.size()) {
                continue;
            }
            if (inst.RTParticipation == RTParticipationMode::ExcludeFromRT) {
                continue;
            }
            const bool forceInclude = (inst.RTParticipation == RTParticipationMode::ForceInclude);
            const uint8_t instanceMask = static_cast<uint8_t>(
                kRTMaskPrimaryDebug | kRTMaskGIContributor |
                ((forceInclude || (inst.CastsShadows && inst.CastRTShadows)) ? kRTMaskShadowCaster : 0u) |
                ((forceInclude || inst.VisibleInRTReflections) ? kRTMaskReflectionVisible : 0u));
            if (m_PlannedInstances.size() >= maxInstances) {
                ++m_Telemetry.CulledInstanceCount;
                continue;
            }
            const auto& meshRec = world.MeshTable[inst.MeshIndex];
            const glm::mat4 lwcTransform = ComputeLWCRelativeTransform(inst.WorldTransform, activeOriginD);
            const glm::vec3 instCenter = glm::vec3(lwcTransform[3]);
            float boundRadius = 2.0f;
            if (meshRec.NativeView && meshRec.NativeView->IsValid()) {
                boundRadius = ComputeTransformedHalfExtent(meshRec.NativeView->GetBoundingMin(),
                                                           meshRec.NativeView->GetBoundingMax(),
                                                           lwcTransform);
            } else if (meshRec.Source) {
                boundRadius = glm::length(meshRec.Source->HalfExtent) * 1.5f;
            }
            const float distToCam = glm::length(instCenter - camRelPos) - boundRadius;
            if (!forceInclude && distToCam > maxRayDist) {
                ++m_Telemetry.CulledInstanceCount;
                continue;
            }

            RayTracingResolvedMaterial resMat{};
            if (inst.MaterialIndex != kInvalidRenderTableIndex && inst.MaterialIndex < world.MaterialTable.size()) {
                resMat = ResolveMaterial(world.MaterialTable[inst.MaterialIndex], materialTextures);
            }

            bool builtNew = false;
            CachedStaticBLAS* blasEntry = AcquireOrCreateStaticBLAS(meshRec, resMat.IsCutout, config, builtNew);
            if (!blasEntry || !blasEntry->BLAS.IsValid()) {
                continue;
            }
            if (blasEntry->UsedRTPRProxy) ++m_Telemetry.UsedRTPRProxyCount;
            else ++m_Telemetry.FallbackToBaseCount;

            PlannedInstance pi{};
            pi.TLASDesc.Transform = lwcTransform;
            pi.TLASDesc.InstanceID = static_cast<uint32_t>(m_PlannedInstances.size());
            pi.TLASDesc.Mask = instanceMask;
            pi.TLASDesc.SBTOffset = 0u;
            pi.TLASDesc.Flags = resMat.IsCutout
                ? nri::TopLevelInstanceBits::NONE
                : nri::TopLevelInstanceBits::FORCE_OPAQUE;
            pi.TLASDesc.BLASDeviceAddress = GetEffectiveStaticBLASAddress(blasEntry->Key, *blasEntry);

            const bool hasGeoAttrs = !blasEntry->AttrVertices.empty() && !blasEntry->AttrIndices.empty();
            pi.Meta.MaterialIndex = resMat.BindlessMaterialIndex;
            pi.Meta.InstanceFlags = (resMat.IsCutout ? kRTInstanceFlagCutout : 0u) |
                                    (resMat.IsTwoSided ? kRTInstanceFlagTwoSided : 0u) |
                                    (blasEntry->UsedRTPRProxy ? kRTInstanceFlagUsedRTPRProxy : 0u);
            pi.Meta.AlphaCutoff = resMat.AlphaCutoff;
            pi.Meta.EntityID = inst.EntityID;
            pi.Meta.TriVertexOffset = hasGeoAttrs ? blasEntry->TriVertexOffset : 0u;
            pi.Meta.TriIndexOffset = hasGeoAttrs ? blasEntry->TriIndexOffset : 0u;
            pi.Meta.VertexCount = hasGeoAttrs ? static_cast<uint32_t>(blasEntry->AttrVertices.size()) : 0u;
            pi.Meta.TriangleCount = hasGeoAttrs ? static_cast<uint32_t>(blasEntry->AttrIndices.size() / 3u) : 0u;
            m_PlannedInstances.push_back(pi);
        }

        // 2. M45 Foliage instanced batches with distance culling & shadow policy awareness
        if (config.IncludeFoliageInstances) {
            for (const auto& batch : world.InstancedBatches) {
                if (!batch.Visible || !batch.Instances || batch.Instances->empty()) {
                    continue;
                }
                const auto view = (batch.LODNativeViews[0] && batch.LODNativeViews[0]->IsValid())
                    ? batch.LODNativeViews[0]
                    : batch.NativeView;
                if (!view || !view->IsValid()) {
                    continue;
                }

                RenderMeshRecord batchRec{};
                batchRec.MeshURI = !batch.MeshPaths[0].empty() ? batch.MeshPaths[0]
                                                               : ("foliage://" + std::to_string(batch.BatchId));
                batchRec.ProceduralAssetKey = batch.BatchId;
                batchRec.ProceduralContentRevision = batch.ContentRevision;
                batchRec.NativeView = view;

                const RayTracingResolvedMaterial resMat = ResolveMaterial(batch.Material, materialTextures);
                bool builtNew = false;
                CachedStaticBLAS* blasEntry = AcquireOrCreateStaticBLAS(batchRec, resMat.IsCutout, config, builtNew);
                if (!blasEntry || !blasEntry->BLAS.IsValid()) {
                    continue;
                }

                const float effCullDist = std::min(maxFoliageDist, std::max(1.0f, batch.CullDistance));
                const float effCullSq = effCullDist * effCullDist;
                const auto& instances = *batch.Instances;
                for (size_t fi = 0u; fi < instances.size(); ++fi) {
                    if (!IsFoliageBitVisible(batch.VisibilityBitmask, fi)) {
                        continue;
                    }
                    if (m_PlannedInstances.size() >= maxInstances) {
                        ++m_Telemetry.CulledInstanceCount;
                        continue;
                    }
                    const glm::mat4 worldMat = FoliageRowTransformToMat4(instances[fi]);
                    const glm::mat4 lwcTransform = ComputeLWCRelativeTransform(worldMat, activeOriginD);
                    const glm::vec3 d = glm::vec3(lwcTransform[3]) - camRelPos;
                    if (glm::dot(d, d) > effCullSq) {
                        ++m_Telemetry.CulledInstanceCount;
                        continue;
                    }

                    PlannedInstance pi{};
                    pi.TLASDesc.Transform = lwcTransform;
                    pi.TLASDesc.InstanceID = static_cast<uint32_t>(m_PlannedInstances.size());
                    pi.TLASDesc.Mask = (batch.ShadowPolicy == RenderFoliageShadowPolicy::None) ? 0xFEu : 0xFFu;
                    pi.TLASDesc.SBTOffset = 0u;
                    pi.TLASDesc.Flags = resMat.IsCutout
                        ? nri::TopLevelInstanceBits::NONE
                        : nri::TopLevelInstanceBits::FORCE_OPAQUE;
                    pi.TLASDesc.BLASDeviceAddress = GetEffectiveStaticBLASAddress(blasEntry->Key, *blasEntry);

                    const bool hasGeoAttrs = !blasEntry->AttrVertices.empty() && !blasEntry->AttrIndices.empty();
                    pi.Meta.MaterialIndex = resMat.BindlessMaterialIndex;
                    pi.Meta.InstanceFlags = kRTInstanceFlagFoliage |
                                            (resMat.IsCutout ? kRTInstanceFlagCutout : 0u) |
                                            (resMat.IsTwoSided ? kRTInstanceFlagTwoSided : 0u);
                    pi.Meta.AlphaCutoff = resMat.AlphaCutoff;
                    pi.Meta.EntityID = static_cast<uint32_t>(batch.BatchId & 0xFFFFFFFFu);
                    pi.Meta.TriVertexOffset = hasGeoAttrs ? blasEntry->TriVertexOffset : 0u;
                    pi.Meta.TriIndexOffset = hasGeoAttrs ? blasEntry->TriIndexOffset : 0u;
                    pi.Meta.VertexCount = hasGeoAttrs ? static_cast<uint32_t>(blasEntry->AttrVertices.size()) : 0u;
                    pi.Meta.TriangleCount = hasGeoAttrs ? static_cast<uint32_t>(blasEntry->AttrIndices.size() / 3u) : 0u;
                    m_PlannedInstances.push_back(pi);
                    ++m_Telemetry.FoliageInstanceCount;
                }
            }
        }

        // 3. M38 ComputeSkinningArena dynamic skeletal BLAS refit / build
        uint32_t omittedVS = 0u;
        for (size_t si = 0u; si < world.Skins.size(); ++si) {
            const auto& skin = world.Skins[si];
            if (!skin.Visible || skin.RTParticipation == RTParticipationMode::ExcludeFromRT) continue;
            if (!skin.EnableNaniteDeformation || !config.IncludeSkeletalRefit) {
                ++omittedVS;
            }
        }
        if (config.IncludeSkeletalRefit && skinSlice.DeformedArenaBuffer && skinSlice.DeformedArenaBuffer->IsValid()) {
            for (const auto& alloc : skinSlice.SkinAllocations) {
                if (!alloc.Valid || alloc.SkinIndex >= world.Skins.size()) continue;
                const auto& skin = world.Skins[alloc.SkinIndex];
                if (!skin.Visible || !skin.NativeView || !skin.NativeView->IsValid() ||
                    alloc.VertexCount == 0u || skin.NativeView->GetIndexCount() < 3u) {
                    continue;
                }
                if (m_PlannedInstances.size() >= maxInstances) {
                    ++m_Telemetry.CulledInstanceCount;
                    continue;
                }

                RayTracingResolvedMaterial resMat{};
                if (!skin.SubmeshMaterials.empty()) {
                    resMat = ResolveMaterial(skin.SubmeshMaterials[0], materialTextures);
                }

                const uint64_t skinKey = MakeSkinBLASKey(skin, alloc.SkinIndex);
                DynamicSkinBLAS& dyn = m_DynamicSkinBLASCache[skinKey];
                dyn.SkinKey = skinKey;
                dyn.LastUsedFrame = m_FrameCounter;

                RHI::RHIBottomLevelGeometryDesc geom{};
                geom.Flags = resMat.IsCutout ? RHI::RHIBottomLevelGeometryFlags::NoDuplicateAnyHit
                                             : RHI::RHIBottomLevelGeometryFlags::Opaque;
                geom.Type = nri::BottomLevelGeometryType::TRIANGLES;
                geom.Triangles.VertexBuffer = skinSlice.DeformedArenaBuffer->GetNative();
                geom.Triangles.VertexOffset = alloc.VertexByteOffset;
                geom.Triangles.VertexCount = alloc.VertexCount;
                geom.Triangles.VertexStride = static_cast<uint16_t>(sizeof(RHI::RHIVertex3D));
                geom.Triangles.VertexFormat = nri::Format::RGB32_SFLOAT;
                geom.Triangles.IndexBuffer = skin.NativeView->GetIndexBufferNative();
                geom.Triangles.IndexOffset = 0ull;
                geom.Triangles.IndexCount = skin.NativeView->GetIndexCount();
                geom.Triangles.IndexType = nri::IndexType::UINT32;

                const bool topologyMatches =
                    dyn.Built && dyn.BLAS.IsValid() &&
                    dyn.VertexCount == alloc.VertexCount &&
                    dyn.IndexCount == skin.NativeView->GetIndexCount() &&
                    dyn.GeomDesc.Triangles.VertexBuffer == geom.Triangles.VertexBuffer &&
                    dyn.GeomDesc.Triangles.VertexOffset == geom.Triangles.VertexOffset &&
                    dyn.GeomDesc.Triangles.IndexBuffer == geom.Triangles.IndexBuffer;

                if (!dyn.BLAS.IsValid() || dyn.VertexCount != alloc.VertexCount ||
                    dyn.IndexCount != skin.NativeView->GetIndexCount()) {
                    const auto desc = RHI::RHIAccelerationStructureDesc::BottomLevel(
                        { geom },
                        RHI::RHIAccelerationStructureFlags::AllowUpdate | RHI::RHIAccelerationStructureFlags::PreferFastBuild,
                        "RT_DynamicSkinBLAS");
                    if (!dyn.BLAS.Init(desc)) {
                        continue;
                    }
                    dyn.Built = false;
                }

                dyn.VertexCount = alloc.VertexCount;
                dyn.IndexCount = skin.NativeView->GetIndexCount();
                dyn.GeomDesc = geom;
                dyn.UpdateOnly = topologyMatches;
                dyn.RetainedSkinnedView = skin.NativeView;
                dyn.RetainedDeformedArena = skinSlice.DeformedArenaLease.IsLive()
                    ? skinSlice.DeformedArenaLease
                    : skinSlice.DeformedArenaBuffer->AcquireLease();

                m_DynamicSkinBuildsThisFrame.push_back(skinKey);

                const glm::mat4 lwcTransform = ComputeLWCRelativeTransform(skin.WorldTransform, activeOriginD);
                const bool forceSkinRT = (skin.RTParticipation == RTParticipationMode::ForceInclude);
                PlannedInstance pi{};
                pi.TLASDesc.Transform = lwcTransform;
                pi.TLASDesc.InstanceID = static_cast<uint32_t>(m_PlannedInstances.size());
                pi.TLASDesc.Mask = static_cast<uint8_t>(
                    kRTMaskPrimaryDebug | kRTMaskGIContributor |
                    ((forceSkinRT || (skin.CastsShadows && skin.CastRTShadows)) ? kRTMaskShadowCaster : 0u) |
                    ((forceSkinRT || skin.VisibleInRTReflections) ? kRTMaskReflectionVisible : 0u));
                pi.TLASDesc.SBTOffset = 0u;
                pi.TLASDesc.Flags = resMat.IsCutout
                    ? nri::TopLevelInstanceBits::NONE
                    : nri::TopLevelInstanceBits::FORCE_OPAQUE;
                pi.TLASDesc.BLASDeviceAddress = dyn.BLAS.GetDeviceAddress();

                pi.Meta.MaterialIndex = resMat.BindlessMaterialIndex;
                pi.Meta.InstanceFlags = kRTInstanceFlagDynamicSkinned |
                                        (resMat.IsCutout ? kRTInstanceFlagCutout : 0u) |
                                        (resMat.IsTwoSided ? kRTInstanceFlagTwoSided : 0u);
                pi.Meta.AlphaCutoff = resMat.AlphaCutoff;
                pi.Meta.EntityID = skin.EntityID;
                pi.Meta.TriVertexOffset = 0u;
                pi.Meta.TriIndexOffset = 0u;
                pi.Meta.VertexCount = 0u;
                pi.Meta.TriangleCount = 0u;
                m_PlannedInstances.push_back(pi);
                ++m_Telemetry.ActiveDynamicBLASRefits;
            }
        }
        m_Telemetry.OmittedVertexSkinnedCount = omittedVS;

        // 3.5. M49 Coarse Near-Field GPU Terrain RT Proxy BLAS
        if (m_ExternalTerrainProxy.Valid &&
            m_ExternalTerrainProxy.VertexBuffer && m_ExternalTerrainProxy.IndexBuffer &&
            m_ExternalTerrainProxy.VertexBuffer->IsValid() && m_ExternalTerrainProxy.IndexBuffer->IsValid() &&
            m_ExternalTerrainProxy.VertexCount >= 4u && m_ExternalTerrainProxy.IndexCount >= 6u &&
            m_PlannedInstances.size() < maxInstances) {
            RHI::RHIBottomLevelGeometryDesc geom{};
            geom.Flags = RHI::RHIBottomLevelGeometryFlags::Opaque;
            geom.Type = nri::BottomLevelGeometryType::TRIANGLES;
            geom.Triangles.VertexBuffer = m_ExternalTerrainProxy.VertexBuffer->GetNative();
            geom.Triangles.VertexOffset = 0ull;
            geom.Triangles.VertexCount = m_ExternalTerrainProxy.VertexCount;
            geom.Triangles.VertexStride = static_cast<uint16_t>(sizeof(glm::vec3));
            geom.Triangles.VertexFormat = nri::Format::RGB32_SFLOAT;
            geom.Triangles.IndexBuffer = m_ExternalTerrainProxy.IndexBuffer->GetNative();
            geom.Triangles.IndexOffset = 0ull;
            geom.Triangles.IndexCount = m_ExternalTerrainProxy.IndexCount;
            geom.Triangles.IndexType = nri::IndexType::UINT32;

            const bool topologyMatches =
                m_TerrainProxyBLASBuilt && m_TerrainProxyBLAS.IsValid() &&
                m_TerrainProxyGeomDesc.Triangles.VertexBuffer == geom.Triangles.VertexBuffer &&
                m_TerrainProxyGeomDesc.Triangles.VertexCount == geom.Triangles.VertexCount &&
                m_TerrainProxyGeomDesc.Triangles.IndexBuffer == geom.Triangles.IndexBuffer &&
                m_TerrainProxyGeomDesc.Triangles.IndexCount == geom.Triangles.IndexCount;

            if (!topologyMatches) {
                if (m_TerrainProxyBLAS.IsValid() && static_cast<bool>(previousFrameToken)) {
                    m_ASRetireQueue.Retire(std::move(m_TerrainProxyBLAS), previousFrameToken);
                } else {
                    m_TerrainProxyBLAS.Shutdown();
                }
                const auto desc = RHI::RHIAccelerationStructureDesc::BottomLevel(
                    { geom },
                    RHI::RHIAccelerationStructureFlags::AllowUpdate | RHI::RHIAccelerationStructureFlags::PreferFastBuild,
                    "RT_TerrainProxyBLAS");
                if (m_TerrainProxyBLAS.Init(desc)) {
                    m_TerrainProxyBLASBuilt = false;
                }
            }

            if (m_TerrainProxyBLAS.IsValid()) {
                m_TerrainProxyGeomDesc = geom;
                m_TerrainProxyBLASUpdateOnly = topologyMatches;
                m_TerrainProxyActiveThisFrame = true;

                PlannedInstance pi{};
                pi.TLASDesc.Transform = glm::mat4(1.0f);
                pi.TLASDesc.InstanceID = static_cast<uint32_t>(m_PlannedInstances.size());
                pi.TLASDesc.Mask = static_cast<uint8_t>(
                    kRTMaskPrimaryDebug | kRTMaskGIContributor | kRTMaskShadowCaster | kRTMaskReflectionVisible);
                pi.TLASDesc.SBTOffset = 0u;
                pi.TLASDesc.Flags = nri::TopLevelInstanceBits::FORCE_OPAQUE;
                pi.TLASDesc.BLASDeviceAddress = m_TerrainProxyBLAS.GetDeviceAddress();

                pi.Meta.MaterialIndex = 0u;
                pi.Meta.InstanceFlags = 0u;
                pi.Meta.AlphaCutoff = 0.5f;
                pi.Meta.EntityID = 0u;
                pi.Meta.TriVertexOffset = 0u;
                pi.Meta.TriIndexOffset = 0u;
                pi.Meta.VertexCount = 0u;
                pi.Meta.TriangleCount = 0u;
                m_PlannedInstances.push_back(pi);
            }
        }

        // 4. Flush space9 material heap & geometry attr buffers & allocate TLAS slot buffers
        auto& reg = RHI::RHIBindlessRegistry::Get();
        if (reg.IsInitialized()) {
            (void)reg.FlushMaterialHeap();
            m_Telemetry.MaterialLUTEntryCount = reg.GetDiagnostics().ActiveMaterials;
        }
        if (!EnsureGeometryAttributeBuffers()) {
            m_Diagnostic = "Failed to initialize RayTracing geometry attribute buffers";
            return false;
        }

        if (m_PlannedInstances.empty()) {
            m_FrameActive = true;
            m_Telemetry.CachedStaticBLASCount = static_cast<uint32_t>(m_StaticBLASCache.size());
            m_Telemetry.PendingCompactionCount = static_cast<uint32_t>(m_PendingCompactions.size());
            m_Diagnostic = "No visible instances within RT range/budget";
            return true;
        }

        uint64_t requiredBuildScratch = 0ull;
        for (const uint64_t key : m_StaticBLASBuildsThisFrame) {
            if (auto it = m_StaticBLASCache.find(key); it != m_StaticBLASCache.end()) {
                requiredBuildScratch = std::max(requiredBuildScratch, it->second.BLAS.GetBuildScratchSize());
            }
        }
        for (const uint64_t skinKey : m_DynamicSkinBuildsThisFrame) {
            if (auto it = m_DynamicSkinBLASCache.find(skinKey); it != m_DynamicSkinBLASCache.end()) {
                const uint64_t need = it->second.UpdateOnly ? it->second.BLAS.GetUpdateScratchSize()
                                                            : it->second.BLAS.GetBuildScratchSize();
                requiredBuildScratch = std::max(requiredBuildScratch, need);
            }
        }
        if (m_TerrainProxyActiveThisFrame && m_TerrainProxyBLAS.IsValid()) {
            const uint64_t need = m_TerrainProxyBLASUpdateOnly ? m_TerrainProxyBLAS.GetUpdateScratchSize()
                                                               : m_TerrainProxyBLAS.GetBuildScratchSize();
            requiredBuildScratch = std::max(requiredBuildScratch, need);
        }
        if (requiredBuildScratch > 0ull && !EnsureSharedBuildScratch(requiredBuildScratch)) {
            m_Diagnostic = "Failed to resize shared RT BLAS scratch buffer";
            return false;
        }

        const uint32_t instCount = static_cast<uint32_t>(m_PlannedInstances.size());
        if (!EnsureSlotBuffers(instCount, 0ull)) {
            m_Diagnostic = "Failed to allocate RT TLAS slot buffers";
            return false;
        }

        FrameSlot& slot = m_Slots[m_CurrSlotIndex];
        std::vector<nri::TopLevelInstance> packedTLAS(instCount);
        std::vector<GPURayTracingInstanceMeta> packedMeta(instCount);
        for (uint32_t i = 0u; i < instCount; ++i) {
            packedTLAS[i] = RHI::PackTopLevelInstance(m_PlannedInstances[i].TLASDesc);
            packedMeta[i] = m_PlannedInstances[i].Meta;
        }
        if (!slot.InstanceBuffer.UpdateData(packedTLAS.data(), static_cast<uint64_t>(instCount) * sizeof(nri::TopLevelInstance), 0ull) ||
            !slot.MetaBuffer.UpdateData(packedMeta.data(), static_cast<uint64_t>(instCount) * sizeof(GPURayTracingInstanceMeta), 0ull)) {
            m_Diagnostic = "Failed to upload TLAS instance / metadata buffers";
            return false;
        }

        // Check whether static compaction query copy will execute in this pass
        if (config.EnableCompaction && m_CompactionQueryPool && m_CompactionReadbackBuffer.IsValid()) {
            uint32_t pendingNewBuilds = 0u;
            for (const uint64_t key : m_StaticBLASBuildsThisFrame) {
                auto it = m_StaticBLASCache.find(key);
                if (it != m_StaticBLASCache.end() && !it->second.BuildRecorded &&
                    ((it->second.BLAS.GetDesc().Flags & RHI::RHIAccelerationStructureFlags::AllowCompaction) !=
                     RHI::RHIAccelerationStructureFlags::None)) {
                    ++pendingNewBuilds;
                }
            }
            m_NeedCompactionReadbackInPass = (pendingNewBuilds > 0u);
        }

        // Update telemetry snapshot
        uint64_t totalBLASBytes = 0ull;
        for (const auto& [k, b] : m_StaticBLASCache) totalBLASBytes += b.BLAS.GetAllocatedBytes();
        for (const auto& [k, b] : m_DynamicSkinBLASCache) totalBLASBytes += b.BLAS.GetAllocatedBytes();
        if (m_TerrainProxyBLAS.IsValid()) totalBLASBytes += m_TerrainProxyBLAS.GetAllocatedBytes();
        m_Telemetry.CachedStaticBLASCount = static_cast<uint32_t>(m_StaticBLASCache.size());
        m_Telemetry.PendingCompactionCount = static_cast<uint32_t>(m_PendingCompactions.size());
        m_Telemetry.TLASInstanceCount = instCount;
        m_Telemetry.BLASMemoryBytes = totalBLASBytes;
        m_Telemetry.TLASMemoryBytes = slot.TLAS.GetAllocatedBytes();
        m_Telemetry.ScratchMemoryBytes = slot.ScratchCapacityBytes + m_SharedBuildScratchBytes;

        m_FrameActive = true;
        return true;
    }

    bool RayTracingASManager::DeclareASPass(RenderGraph& graph) {
        if (!m_Initialized || !m_FrameActive || m_PlannedInstances.empty()) {
            return true;
        }
        FrameSlot& slot = m_Slots[m_CurrSlotIndex];
        const char* passName = m_StagePass.GetName();

        if (!graph.DeclareAccelerationStructure(passName, slot.TLAS.AcquireLease(),
                                                RHI::RHIAccess::AccelerationStructureWrite,
                                                RenderGraph::Access::Write, false, "RT_SceneTLAS") ||
            !graph.DeclareBuffer(passName, slot.ScratchBuffer.AcquireLease(),
                                 RHI::RHIAccess::Scratch, RenderGraph::Access::Write, false, "RT_TLASScratch") ||
            !graph.DeclareBuffer(passName, slot.InstanceBuffer.AcquireLease(),
                                 RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "RT_TLASInstances")) {
            return false;
        }

        if (m_SharedBuildScratch.IsValid() &&
            (!m_StaticBLASBuildsThisFrame.empty() || !m_DynamicSkinBuildsThisFrame.empty() || m_TerrainProxyActiveThisFrame)) {
            if (!graph.DeclareBuffer(passName, m_SharedBuildScratch.AcquireLease(),
                                     RHI::RHIAccess::Scratch, RenderGraph::Access::Write, false, "RT_BLASScratch")) {
                return false;
            }
        }

        for (const uint64_t key : m_StaticBLASBuildsThisFrame) {
            auto it = m_StaticBLASCache.find(key);
            if (it == m_StaticBLASCache.end() || it->second.BuildRecorded) continue;
            if (!graph.DeclareAccelerationStructure(passName, it->second.BLAS.AcquireLease(),
                                                    RHI::RHIAccess::AccelerationStructure,
                                                    RenderGraph::Access::Write, false, "RT_StaticBLAS")) {
                return false;
            }
            if (it->second.OwnedProxyVB.IsValid() && it->second.OwnedProxyIB.IsValid()) {
                if (!graph.DeclareBuffer(passName, it->second.OwnedProxyVB.AcquireLease(),
                                         RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "RT_StaticVB") ||
                    !graph.DeclareBuffer(passName, it->second.OwnedProxyIB.AcquireLease(),
                                         RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "RT_StaticIB")) {
                    return false;
                }
            } else if (it->second.RetainedMeshView && it->second.RetainedMeshView->IsValid()) {
                if (!graph.DeclareBuffer(passName, it->second.RetainedMeshView->AcquireVertexLease(),
                                         RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "RT_MeshViewVB") ||
                    !graph.DeclareBuffer(passName, it->second.RetainedMeshView->AcquireIndexLease(),
                                         RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "RT_MeshViewIB")) {
                    return false;
                }
            }
        }

        for (auto& comp : m_CompactionsToCopyThisFrame) {
            auto it = m_StaticBLASCache.find(comp.StaticBLASKey);
            if (it == m_StaticBLASCache.end() || !comp.CompactedCandidate.IsValid()) continue;
            if (!graph.DeclareAccelerationStructure(passName, it->second.BLAS.AcquireLease(),
                                                    RHI::RHIAccess::AccelerationStructureRead,
                                                    RenderGraph::Access::Read, true, "RT_CompactSrcBLAS") ||
                !graph.DeclareAccelerationStructure(passName, comp.CompactedCandidate.AcquireLease(),
                                                    RHI::RHIAccess::AccelerationStructure,
                                                    RenderGraph::Access::Write, false, "RT_CompactDstBLAS")) {
                return false;
            }
        }

        if (m_NeedCompactionReadbackInPass && m_CompactionReadbackBuffer.IsValid()) {
            if (!graph.DeclareBuffer(passName, m_CompactionReadbackBuffer.AcquireLease(),
                                     RHI::RHIAccess::CopyDest, RenderGraph::Access::Write, false, "RT_CompactionRB")) {
                return false;
            }
        }

        if (!m_DynamicSkinBuildsThisFrame.empty() && m_CurrSkinSlice.DeformedArenaBuffer && m_CurrSkinSlice.DeformedArenaBuffer->IsValid()) {
            const RHI::RHIResourceLease arenaLease = m_CurrSkinSlice.DeformedArenaLease.IsLive()
                ? m_CurrSkinSlice.DeformedArenaLease
                : m_CurrSkinSlice.DeformedArenaBuffer->AcquireLease();
            const RHI::RHIPipelineStage asBuildInputStage = RHI::RHIPipelineStage::AllCommands;
            if (!graph.DeclareBuffer(passName, arenaLease, RHI::RHIAccess::ShaderResourceRead,
                                     RenderGraph::Access::Read, !m_DeformedWrittenInGraph, "TransientDeformedArena",
                                     asBuildInputStage)) {
                return false;
            }
            for (const uint64_t skinKey : m_DynamicSkinBuildsThisFrame) {
                auto it = m_DynamicSkinBLASCache.find(skinKey);
                if (it == m_DynamicSkinBLASCache.end() || !it->second.BLAS.IsValid()) continue;
                if (!graph.DeclareAccelerationStructure(passName, it->second.BLAS.AcquireLease(),
                                                        RHI::RHIAccess::AccelerationStructure,
                                                        RenderGraph::Access::Write, it->second.UpdateOnly, "RT_DynamicSkinBLAS")) {
                    return false;
                }
                if (it->second.RetainedSkinnedView && it->second.RetainedSkinnedView->AcquireIndexLease().IsLive()) {
                    if (!graph.DeclareBuffer(passName, it->second.RetainedSkinnedView->AcquireIndexLease(),
                                             RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "RT_DynamicSkinIB",
                                             asBuildInputStage)) {
                        return false;
                    }
                }
            }
        }

        if (m_TerrainProxyActiveThisFrame && m_TerrainProxyBLAS.IsValid() &&
            m_ExternalTerrainProxy.VertexBuffer && m_ExternalTerrainProxy.IndexBuffer) {
            const RHI::RHIPipelineStage asBuildInputStage = RHI::RHIPipelineStage::AllCommands;
            if (!graph.DeclareAccelerationStructure(passName, m_TerrainProxyBLAS.AcquireLease(),
                                                    RHI::RHIAccess::AccelerationStructure,
                                                    RenderGraph::Access::Write, m_TerrainProxyBLASUpdateOnly, "RT_TerrainProxyBLAS") ||
                !graph.DeclareBuffer(passName, m_ExternalTerrainProxy.VertexBuffer->AcquireLease(),
                                     RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read,
                                     !m_ExternalTerrainProxy.BuildInputWrittenInGraph, "RT_TerrainProxyVB", asBuildInputStage) ||
                !graph.DeclareBuffer(passName, m_ExternalTerrainProxy.IndexBuffer->AcquireLease(),
                                     RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read,
                                     true, "RT_TerrainProxyIB", asBuildInputStage)) {
                return false;
            }
        }

        // Do not call graph.MarkAccelerationStructureHandleOutput() here:
        // RHISceneRenderer never enables dead-pass culling via MarkOutput(),
        // and adding a single output handle would cull unrelated scene passes.
        return true;
    }

    bool RayTracingASManager::RecordASPass(RHI::RHICommandBuffer& cmd) {
        if (!m_Initialized || !m_FrameActive || m_PlannedInstances.empty() || !cmd.IsRecording()) {
            return true;
        }

        // 1. Static BLAS builds & pending compactions
        if (!RecordStaticBLASBuildAndCompaction(cmd, m_ActiveConfig)) {
            m_Diagnostic = "Static BLAS build or compaction failed";
            return false;
        }

        // 2. M38 Dynamic skeletal BLAS build/refit
        for (const uint64_t skinKey : m_DynamicSkinBuildsThisFrame) {
            auto it = m_DynamicSkinBLASCache.find(skinKey);
            if (it == m_DynamicSkinBLASCache.end() || !it->second.BLAS.IsValid()) continue;
            auto& dyn = it->second;
            const RHI::RHIAccelerationStructure* srcRefit = dyn.UpdateOnly ? &dyn.BLAS : nullptr;
            if (!cmd.BuildBottomLevelAccelerationStructure(dyn.BLAS, { &dyn.GeomDesc, 1u },
                                                           m_SharedBuildScratch, 0ull, srcRefit)) {
                m_Diagnostic = "Dynamic skeletal BLAS build/refit failed";
                return false;
            }
            dyn.Built = true;
        }

        // 2.5. M49 Coarse Near-Field Terrain RT Proxy BLAS build/refit
        if (m_TerrainProxyActiveThisFrame && m_TerrainProxyBLAS.IsValid()) {
            const RHI::RHIAccelerationStructure* srcRefit = m_TerrainProxyBLASUpdateOnly ? &m_TerrainProxyBLAS : nullptr;
            if (!cmd.BuildBottomLevelAccelerationStructure(m_TerrainProxyBLAS, { &m_TerrainProxyGeomDesc, 1u },
                                                           m_SharedBuildScratch, 0ull, srcRefit)) {
                m_Diagnostic = "Terrain RT proxy BLAS build/refit failed";
                return false;
            }
            m_TerrainProxyBLASBuilt = true;
        }

        // Transition freshly built/refitted BLASes to AccelerationStructureRead before TLAS build reads them.
        RHI::RHIBarrierGroup blasToTlasBarriers;
        for (const uint64_t staticKey : m_StaticBLASBuildsThisFrame) {
            auto it = m_StaticBLASCache.find(staticKey);
            if (it != m_StaticBLASCache.end() && it->second.BLAS.IsValid() && !it->second.Compacted) {
                blasToTlasBarriers.AddBuffer(it->second.BLAS.GetBackingBuffer(), RHI::RHIAccess::None,
                                             RHI::RHIAccess::AccelerationStructureRead,
                                             RHI::RHIPipelineStage::None, RHI::RHIPipelineStage::AccelerationStructure);
            }
        }
        for (const uint64_t skinKey : m_DynamicSkinBuildsThisFrame) {
            auto it = m_DynamicSkinBLASCache.find(skinKey);
            if (it != m_DynamicSkinBLASCache.end() && it->second.BLAS.IsValid()) {
                blasToTlasBarriers.AddBuffer(it->second.BLAS.GetBackingBuffer(), RHI::RHIAccess::None,
                                             RHI::RHIAccess::AccelerationStructureRead,
                                             RHI::RHIPipelineStage::None, RHI::RHIPipelineStage::AccelerationStructure);
            }
        }
        if (m_TerrainProxyActiveThisFrame && m_TerrainProxyBLAS.IsValid()) {
            blasToTlasBarriers.AddBuffer(m_TerrainProxyBLAS.GetBackingBuffer(), RHI::RHIAccess::None,
                                         RHI::RHIAccess::AccelerationStructureRead,
                                         RHI::RHIPipelineStage::None, RHI::RHIPipelineStage::AccelerationStructure);
        }
        if (!blasToTlasBarriers.IsEmpty()) {
            cmd.PipelineBarrier(blasToTlasBarriers);
        }

        // 3. Build scene TLAS (updating instance addresses after any dynamic/compacted changes)
        FrameSlot& slot = m_Slots[m_CurrSlotIndex];
        const uint32_t instCount = static_cast<uint32_t>(m_PlannedInstances.size());
        if (!cmd.BuildTopLevelAccelerationStructure(slot.TLAS, slot.InstanceBuffer, 0ull, instCount,
                                                    slot.ScratchBuffer, 0ull, nullptr)) {
            m_Diagnostic = "Top-level acceleration structure build failed";
            return false;
        }

        m_Telemetry.TLASBuilt = true;
        m_Telemetry.BLASMemoryBytes = 0ull;
        for (const auto& [k, b] : m_StaticBLASCache) m_Telemetry.BLASMemoryBytes += b.BLAS.GetAllocatedBytes();
        for (const auto& [k, b] : m_DynamicSkinBLASCache) m_Telemetry.BLASMemoryBytes += b.BLAS.GetAllocatedBytes();
        if (m_TerrainProxyBLAS.IsValid()) m_Telemetry.BLASMemoryBytes += m_TerrainProxyBLAS.GetAllocatedBytes();
        m_Telemetry.TLASMemoryBytes = slot.TLAS.GetAllocatedBytes();
        return true;
    }

    void RayTracingASManager::StampCompletion(const RHI::RHICompletionToken& token) {
        if (!m_Initialized) return;
        for (auto& oldAS : m_PendingRetireOnStamp) {
            if (oldAS.IsValid()) {
                if (static_cast<bool>(token)) {
                    m_ASRetireQueue.Retire(std::move(oldAS), token);
                } else {
                    oldAS.Shutdown();
                }
            }
        }
        m_PendingRetireOnStamp.clear();
        m_Slots[m_CurrSlotIndex].CompletionToken = token;
        RetireStaleAndFlush(token);
    }

} // namespace Kite
