#include "GPUInstanceStreamInternal.hpp"

#include <algorithm>
#include <cstring>
#include <limits>

namespace Kite {
    namespace {
        void ResetSlotSync(auto& slot) {
            slot.LastSyncedViewKey = UINT64_MAX;
            slot.LastSyncedLayoutEpoch = 0ull;
            slot.LastSyncedInstanceCount = 0u;
            slot.LastSyncedEpoch = 0ull;
            slot.BaseReservedTags.clear();
            slot.CachedReservedTags.clear();
            slot.CachedBucketKeys.clear();
            slot.CachedBucketFlags.clear();
        }
    }

    GPUInstanceStream::GPUInstanceStream() = default;

    GPUInstanceStream::~GPUInstanceStream() {
        Shutdown();
    }

    bool GPUInstanceStream::InitSlotBuffer(Slot& slot, uint32_t instanceCapacity, size_t slotIdx) {
        const uint32_t cap = std::max(1u, instanceCapacity);
        RHI::RHIBufferDesc bufDesc = RHI::RHIBufferDesc::Structured(
            cap,
            sizeof(GPUInstanceData),
            false,
            RHI::RHIMemoryLocation::HostUpload,
            (m_Desc.DebugName.empty() ? "GPUInstanceStream" : m_Desc.DebugName) + "_Slot" + std::to_string(slotIdx));
        RHI::RHIBuffer candidate;
        if (!candidate.Init(bufDesc)) {
            return false;
        }
        RHI::RHIBufferDesc metaDesc = RHI::RHIBufferDesc::Structured(
            cap,
            sizeof(GPUFoliageInstanceMeta),
            false,
            RHI::RHIMemoryLocation::HostUpload,
            (m_Desc.DebugName.empty() ? "GPUInstanceStream" : m_Desc.DebugName) + "_FoliageMeta_Slot" + std::to_string(slotIdx));
        RHI::RHIBuffer candidateMeta;
        if (!candidateMeta.Init(metaDesc)) {
            candidate.Shutdown();
            return false;
        }
        RHI::RHIBuffer cullMeta;
        if (!cullMeta.Init(RHI::RHIBufferDesc::Structured(cap, sizeof(GPUInstanceCullMeta), false,
                RHI::RHIMemoryLocation::HostUpload, m_Desc.DebugName + "_CullMeta_Slot" + std::to_string(slotIdx))))
            return false;
        slot.CullMetaBuffer = std::move(cullMeta);
        slot.Buffer = std::move(candidate);
        slot.FoliageMetaBuffer = std::move(candidateMeta);
        slot.InstanceCapacity = cap;
        ResetSlotSync(slot);
        return true;
    }

    bool GPUInstanceStream::Init(const GPUInstanceStreamDesc& desc) {
        Shutdown();
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources()) {
            m_LastDiagnostic = "INSTANCE_STREAM_DEVICE_UNREADY: RHIDevice cannot create buffers.";
            return false;
        }

        m_Desc = desc;
        m_Desc.InitialInstanceCapacity = std::max(1u, desc.InitialInstanceCapacity);
        m_Desc.MinSlots = std::max(1u, desc.MinSlots);
        m_Desc.MaxSlots = std::max(m_Desc.MinSlots, desc.MaxSlots);

        // Slices expose pointers into the ring, including during ring growth.
        m_Slots.reserve(m_Desc.MaxSlots);
        m_Slots.resize(m_Desc.MinSlots);
        for (size_t i = 0; i < m_Slots.size(); ++i) {
            if (!InitSlotBuffer(m_Slots[i], m_Desc.InitialInstanceCapacity, i)) {
                Shutdown();
                m_LastDiagnostic = "INSTANCE_STREAM_INIT_FAILED: failed to allocate slot ring buffer.";
                return false;
            }
        }

        m_DeviceEpoch = device.GetEpoch();
        m_Initialized = true;
        m_LastDiagnostic.clear();
        return true;
    }

    void GPUInstanceStream::ReleaseSlotRetentions(Slot& slot) {
        slot.RetainedMeshViews.clear();
        slot.RetainedSkinnedViews.clear();
        slot.RetainedMaterials.clear();
        slot.RetainedArenaLeases.clear();
    }

    void GPUInstanceStream::Shutdown() {
        for (auto& slot : m_Slots) {
            ReleaseSlotRetentions(slot);
            slot.Buffer.Shutdown();
            slot.FoliageMetaBuffer.Shutdown();
            slot.CullMetaBuffer.Shutdown();
            slot.InFlightToken = {};
            slot.Recording = false;
            slot.InstanceCount = 0u;
            slot.InstanceCapacity = 0u;
            slot.SliceGeneration = 0ull;
            ResetSlotSync(slot);
        }
        m_Slots.clear();
        m_ViewMirrors.clear();
        m_DeviceEpoch = 0ull;
        m_Initialized = false;
    }

    void GPUInstanceStream::RetireView(uint64_t viewKey) {
        m_ViewMirrors.erase(viewKey);
        for (auto& slot : m_Slots) {
            if (slot.LastSyncedViewKey == viewKey) {
                ResetSlotSync(slot);
            }
        }
    }

    bool GPUInstanceStream::EnsureDeviceEpoch() {
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources()) {
            return false;
        }
        const uint64_t currentEpoch = device.GetEpoch();
        if (m_Initialized && currentEpoch == m_DeviceEpoch) {
            return true;
        }

        if (m_DeviceEpoch != 0ull && m_DeviceEpoch != currentEpoch) {
            ++m_DeviceResetCount;
            m_LastDiagnostic = "INSTANCE_STREAM_DEVICE_RESET: rebuilt stream slots after device epoch change.";
        }

        const uint64_t savedReclaimed = m_ReclaimedSliceCount;
        const uint64_t savedAbandoned = m_AbandonedSliceCount;
        const uint64_t savedExhausted = m_ExhaustionCount;
        const uint32_t savedResets = m_DeviceResetCount;
        const std::string savedDiag = m_LastDiagnostic;

        const bool ok = Init(m_Desc);
        m_ReclaimedSliceCount = savedReclaimed;
        m_AbandonedSliceCount = savedAbandoned;
        m_ExhaustionCount = savedExhausted;
        m_DeviceResetCount = savedResets;
        if (ok && !savedDiag.empty()) {
            m_LastDiagnostic = savedDiag;
        }
        return ok;
    }

    void GPUInstanceStream::ReclaimCompletedSlices() {
        auto& device = RHI::RHIDevice::Get();
        if (!device.IsNativeReady()) return;
        device.PollCompletedSubmissions();

        for (auto& slot : m_Slots) {
            if (slot.Recording) continue;
            if (!slot.Buffer.IsValid()) {
                ReleaseSlotRetentions(slot);
                slot.InFlightToken = {};
                slot.InstanceCount = 0u;
                ResetSlotSync(slot);
                continue;
            }
            const bool busyByToken = slot.InFlightToken && !device.IsCompleted(slot.InFlightToken);
            const bool busyByResources = device.GetResources().IsInUse(slot.Buffer.AcquireLease()) ||
                device.GetResources().IsInUse(slot.CullMetaBuffer.AcquireLease()) ||
                device.GetResources().IsInUse(slot.FoliageMetaBuffer.AcquireLease());
            if (!busyByToken && !busyByResources) {
                const bool hadRetentions = slot.InFlightToken ||
                                           !slot.RetainedMeshViews.empty() ||
                                           !slot.RetainedSkinnedViews.empty() ||
                                           !slot.RetainedMaterials.empty() ||
                                           !slot.RetainedArenaLeases.empty();
                ReleaseSlotRetentions(slot);
                slot.InFlightToken = {};
                slot.InstanceCount = 0u;
                if (hadRetentions) {
                    ++m_ReclaimedSliceCount;
                }
            }
        }
    }

    GPUInstanceStreamSlice GPUInstanceStream::BeginUploadSlice(const RenderWorld& world,
                                                               UnifiedGeometryArena* arena,
                                                               const ViewContext* viewCtx,
                                                               RHI::RHICommandBuffer* uploadCmd,
                                                               const ComputeSkinningFrameSlice* deformedSkins) {
        GPUInstanceStreamSlice result{};
        if (!EnsureDeviceEpoch()) {
            result.Diagnostic = "INSTANCE_STREAM_UNINITIALIZED: device or stream is not ready.";
            m_LastDiagnostic = result.Diagnostic;
            return result;
        }

        ReclaimCompletedSlices();

        auto& device = RHI::RHIDevice::Get();
        auto isSlotIdle = [&](const Slot& slot) -> bool {
            if (slot.Recording) return false;
            if (device.GetResources().IsInUse(slot.CullMetaBuffer.AcquireLease()) ||
                device.GetResources().IsInUse(slot.FoliageMetaBuffer.AcquireLease())) return false;
            if (slot.InFlightToken && !device.IsCompleted(slot.InFlightToken)) return false;
            if (slot.Buffer.IsValid() && device.GetResources().IsInUse(slot.Buffer.AcquireLease())) return false;
            return true;
        };

        size_t chosenSlotIdx = m_Slots.size();
        for (size_t i = 0; i < m_Slots.size(); ++i) {
            if (isSlotIdle(m_Slots[i])) {
                chosenSlotIdx = i;
                break;
            }
        }

        if (chosenSlotIdx == m_Slots.size()) {
            if (m_Slots.size() < m_Desc.MaxSlots) {
                Slot newSlot{};
                const uint32_t reqCap = std::max(
                    m_Desc.InitialInstanceCapacity,
                    static_cast<uint32_t>(world.Meshes.size() + world.Skins.size()));
                if (!InitSlotBuffer(newSlot, reqCap, m_Slots.size())) {
                    result.Diagnostic = "INSTANCE_STREAM_GROW_FAILED: failed to allocate new stream ring slot.";
                    m_LastDiagnostic = result.Diagnostic;
                    return result;
                }
                chosenSlotIdx = m_Slots.size();
                m_Slots.push_back(std::move(newSlot));
            } else if (m_Desc.AllowWaitOnExhaustion) {
                size_t oldestIdx = m_Slots.size();
                uint64_t oldestVal = std::numeric_limits<uint64_t>::max();
                for (size_t i = 0; i < m_Slots.size(); ++i) {
                    if (m_Slots[i].Recording) continue;
                    const uint64_t v = m_Slots[i].InFlightToken ? m_Slots[i].InFlightToken.Value : 0ull;
                    if (v < oldestVal) {
                        oldestVal = v;
                        oldestIdx = i;
                    }
                }
                if (oldestIdx < m_Slots.size() &&
                    (!m_Slots[oldestIdx].InFlightToken || device.WaitForCompletion(m_Slots[oldestIdx].InFlightToken))) {
                    ReclaimCompletedSlices();
                    if (isSlotIdle(m_Slots[oldestIdx])) {
                        chosenSlotIdx = oldestIdx;
                    }
                }
            }
        }

        if (chosenSlotIdx >= m_Slots.size()) {
            ++m_ExhaustionCount;
            result.Diagnostic = "INSTANCE_STREAM_RING_EXHAUSTED: all stream ring slots remain busy/recording.";
            m_LastDiagnostic = result.Diagnostic;
            return result;
        }

        size_t instancedVisibleCount = 0u;
        for (const auto& batch : world.InstancedBatches) {
            if (!batch.Visible || !batch.Instances || !batch.NativeView || !batch.NativeView->IsValid()) continue;
            instancedVisibleCount += batch.Instances->size();
        }
        Slot& slot = m_Slots[chosenSlotIdx];
        const uint32_t neededInstances = std::max(
            1u, static_cast<uint32_t>(world.Meshes.size() + world.Skins.size() + instancedVisibleCount));
        bool slotResized = false;
        if (!slot.Buffer.IsValid() || slot.InstanceCapacity < neededInstances) {
            uint32_t newCap = std::max(m_Desc.InitialInstanceCapacity, slot.InstanceCapacity * 2u);
            while (newCap < neededInstances) {
                newCap *= 2u;
            }
            if (!InitSlotBuffer(slot, newCap, chosenSlotIdx)) {
                result.Diagnostic = "INSTANCE_STREAM_RESIZE_FAILED: failed to expand slot buffer.";
                m_LastDiagnostic = result.Diagnostic;
                return result;
            }
            slotResized = true;
        }

        const uint64_t viewKey = (viewCtx && viewCtx->GetInput().ViewInstanceKey != 0ull)
            ? viewCtx->GetInput().ViewInstanceKey
            : static_cast<uint64_t>(reinterpret_cast<uintptr_t>(viewCtx));
        auto& mirrorPtr = m_ViewMirrors[viewKey];
        if (!mirrorPtr) {
            mirrorPtr = std::make_shared<Detail::InstanceStreamViewMirror>();
        }
        Detail::InstanceStreamViewMirror& vs = *mirrorPtr;
        ++vs.FrameSeq;
        const bool viewOriginChanged = vs.HasLastViewOrigin && (vs.LastViewOriginD != world.ViewOriginD);
        vs.LastViewOriginD = world.ViewOriginD;
        vs.HasLastViewOrigin = true;

        const size_t prevShadowCount = vs.ShadowInstances.size();
        const uint64_t nextEpoch = vs.MutationEpoch + 1ull;
        bool anyMutation = false;

        vs.WorldToInst.assign(world.Meshes.size(), UINT32_MAX);
        vs.WorldArena.assign(world.Meshes.size(), ArenaGeometryHandle{});
        vs.WorldSkinToInst.assign(world.Skins.size(), UINT32_MAX);
        vs.WorldInstancedBatchRanges.assign(world.InstancedBatches.size(), InstancedBatchInstanceRange{});

        std::vector<std::shared_ptr<const RHI::RHIMeshView>> retainedMeshes;
        std::vector<std::shared_ptr<const RHI::RHISkinnedMeshView>> retainedSkinned;
        std::vector<std::shared_ptr<const RHI::RHIMaterial>> retainedMaterials;
        std::vector<RHI::RHIResourceLease> retainedArenaLeases;
        retainedMeshes.reserve(world.Meshes.size());
        retainedSkinned.reserve(world.Skins.size());
        retainedMaterials.reserve(world.Meshes.size() + world.Skins.size());
        bool arenaAdmittedAny = false;
        bool deformedArenaUsed = false;

        size_t instCursor = 0u;
        auto ensureCapacityForIndex = [&](size_t idx) {
            if (idx >= vs.ShadowInstances.size()) {
                vs.ShadowInstances.resize(idx + 1u);
                vs.ShadowFoliageMeta.resize(idx + 1u);
                vs.SlotChangedEpoch.resize(idx + 1u, 0ull);
            }
        };

        // 1. Static meshes
        size_t staticCursor = 0u;
        for (size_t meshIdx = 0u; meshIdx < world.Meshes.size(); ++meshIdx) {
            const auto& meshInst = world.Meshes[meshIdx];
            const auto* meshRec = world.FindMeshRecord(meshInst);
            const auto& nativeView = meshRec ? meshRec->NativeView : nullptr;
            if (!nativeView || !nativeView->IsValid()) continue;

            const auto& matRec = world.GetMaterialRecord(meshInst);
            SurfaceType surf = SurfaceType::Opaque;
            CullMode cull = CullMode::None;
            uint32_t matGen = 0u;
            uint64_t matGen64 = 0ull;
            if (matRec.RHIMaterialAsset) {
                const auto& rhiMat = matRec.RHIMaterialAsset;
                surf = rhiMat->GetSurfaceType();
                cull = rhiMat->GetDesc().CullMode;
                matGen64 = MaterialResolver::ComputeGeneration(*rhiMat);
                matGen = static_cast<uint32_t>(matGen64 ^ (matGen64 >> 32u));
                retainedMaterials.push_back(rhiMat);
            }

            uint8_t selectedLOD = 0u;
            if (viewCtx) {
                if (const auto sel = viewCtx->FindLastLODSelection(meshInst.EntityID, meshInst.StableUUID); sel.has_value()) {
                    selectedLOD = static_cast<uint8_t>(std::min<uint32_t>(sel->PrimaryLOD, 255u));
                }
            }

            const ArenaGeometryHandle geo = arena ? arena->AdmitMeshView(nativeView, uploadCmd) : ArenaGeometryHandle{};
            if (geo.Valid) {
                vs.WorldArena[meshIdx] = geo;
                arenaAdmittedAny = true;
            }
            const bool hasSplineDeform =
                deformedSkins &&
                meshIdx < deformedSkins->SplineMeshAllocations.size() &&
                deformedSkins->SplineMeshAllocations[meshIdx].Valid;

            const float maxWPO = std::max(0.0f, meshInst.MaxWPOExtent);
            const float maxDisp = std::max({ 0.0f, meshInst.MaxDisplacementExtent, matRec.MaxDisplacementExtent });
            const bool usesDisp = matRec.UsesDisplacement || (maxDisp > 0.0f);
            const float totalOffsetExtent = maxWPO + maxDisp;
            uint32_t maxWPOBits = 0u;
            std::memcpy(&maxWPOBits, &totalOffsetExtent, sizeof(maxWPOBits));
            const uint64_t geomGen64 = nativeView->GetGeometryGeneration();
            const uint32_t geomGen = static_cast<uint32_t>(geomGen64 & 0xFFFFFFFFull);
            const uint8_t lodCount = static_cast<uint8_t>(std::min<uint32_t>(nativeView->GetLODCount(), 255u));
            const uint32_t packedSurfCull = PackLODSurfaceCull(lodCount, selectedLOD, surf, cull);
            const uintptr_t vertexBufNative = reinterpret_cast<uintptr_t>(nativeView->GetVertexBufferNative());
            const uintptr_t indexBufNative = reinterpret_cast<uintptr_t>(nativeView->GetIndexBufferNative());

            const size_t slotOut = instCursor++;
            ensureCapacityForIndex(slotOut);
            anyMutation |= vs.CullMirror.Set(slotOut, hasSplineDeform ? GPUInstanceCullMeta{} :
                Detail::PackCullMeta(meshInst), nextEpoch);
            if (staticCursor >= vs.StaticMeta.size()) {
                vs.StaticMeta.resize(staticCursor + 1u);
            }
            Detail::StaticSlotMeta& meta = vs.StaticMeta[staticCursor];

            const bool transformMatches = !viewOriginChanged && ((meshInst.TransformEpoch != 0ull)
                ? (meta.LastTransformEpoch == meshInst.TransformEpoch &&
                   meta.HasMotionHistory == meshInst.HasMotionHistory &&
                   (!meshInst.HasMotionHistory || meta.LastPrevWorldTransform == meshInst.PrevWorldTransform))
                : (meta.LastTransformEpoch == 0ull &&
                   meta.HasMotionHistory == meshInst.HasMotionHistory &&
                   meta.LastWorldTransform == meshInst.WorldTransform &&
                   (!meshInst.HasMotionHistory || meta.LastPrevWorldTransform == meshInst.PrevWorldTransform)));

            const bool metaMatches =
                slotOut < prevShadowCount &&
                !meta.WasSplineDeformed &&
                meta.EntityID == meshInst.EntityID &&
                meta.StableUUID == meshInst.StableUUID &&
                transformMatches &&
                meta.VertexBufNative == vertexBufNative &&
                meta.IndexBufNative == indexBufNative &&
                meta.GeomGen64 == geomGen64 &&
                meta.MatGen64 == matGen64 &&
                meta.SurfaceAndCullPacked == packedSurfCull &&
                meta.DecalMask == meshInst.DecalReceiverMask &&
                meta.LightChannelMask == meshInst.LightChannelMask &&
                meta.MaxWPOBits == maxWPOBits &&
                meta.CastsShadows == meshInst.CastsShadows &&
                meta.UseCustomShader == matRec.UseCustomShader &&
                meta.UsesDisplacement == usesDisp &&
                meta.ArenaHandle.Valid == geo.Valid &&
                (!geo.Valid || (meta.ArenaHandle.VertexByteOffset == geo.VertexByteOffset &&
                                meta.ArenaHandle.IndexByteOffset == geo.IndexByteOffset &&
                                meta.ArenaHandle.MeshletCount == geo.MeshletCount &&
                                meta.ArenaHandle.HierarchyByteOffset == geo.HierarchyByteOffset));

            if (!metaMatches || hasSplineDeform) {
                vs.ShadowFoliageMeta[slotOut] = {};
                GPUInstanceData data{};
                PackMatrixColumns(meshInst.WorldTransform,
                                  data.WorldCol0, data.WorldCol1, data.WorldCol2, data.WorldCol3);
                const glm::mat4& prevTransform = meshInst.HasMotionHistory ? meshInst.PrevWorldTransform : meshInst.WorldTransform;
                PackMatrixColumns(prevTransform,
                                  data.PrevWorldCol0, data.PrevWorldCol1, data.PrevWorldCol2, data.PrevWorldCol3);

                const ConservativeWorldSphere sphere = ComputeConservativeWorldSphere(
                    nativeView->GetBoundingMin(),
                    nativeView->GetBoundingMax(),
                    meshInst.WorldTransform);
                data.WorldBoundsSphere = glm::vec4(sphere.Center, sphere.Radius + totalOffsetExtent);
                data.LocalBoundsMinAndScale = glm::vec4(nativeView->GetBoundingMin(), sphere.MaxAxisScale);
                data.LocalBoundsMaxAndPad = glm::vec4(nativeView->GetBoundingMax(), totalOffsetExtent);

                const uint64_t uuidVal = static_cast<uint64_t>(meshInst.StableUUID);
                data.IdentityAndGeneration = glm::uvec4(
                    meshInst.EntityID,
                    static_cast<uint32_t>(uuidVal & 0xFFFFFFFFull),
                    meshInst.LightChannelMask,
                    geomGen);

                uint32_t flags = kGPUInstanceFlagVisible | kGPUInstanceFlagHasLightChannelMask;
                if (meshInst.CastsShadows &&
                    !matRec.UseCustomShader &&
                    surf != SurfaceType::Transparent &&
                    surf != SurfaceType::Additive) {
                    flags |= kGPUInstanceFlagCastsShadows;
                }
                if (meshInst.HasMotionHistory) flags |= kGPUInstanceFlagHasMotionHistory;
                if (cull == CullMode::None) flags |= kGPUInstanceFlagTwoSided;
                if (surf == SurfaceType::Cutout) flags |= kGPUInstanceFlagCutout;
                if (maxWPO > 0.0f) flags |= kGPUInstanceFlagHasWPO;
                if (usesDisp) flags |= kGPUInstanceFlagHasDisplacement;

                uint32_t bucketKey = kGPUPipelineBucketFallbackDirect;
                data.MaterialAndFlags = glm::uvec4(0u, packedSurfCull, flags, bucketKey);

                if (hasSplineDeform) {
                    const auto& sAlloc = deformedSkins->SplineMeshAllocations[meshIdx];
                    const ConservativeWorldSphere defSphere = ComputeConservativeWorldSphere(
                        sAlloc.ConservativeLocalMin, sAlloc.ConservativeLocalMax, meshInst.WorldTransform);
                    data.WorldBoundsSphere = glm::vec4(defSphere.Center, defSphere.Radius);
                    data.LocalBoundsMinAndScale = glm::vec4(sAlloc.ConservativeLocalMin, defSphere.MaxAxisScale);
                    data.LocalBoundsMaxAndPad = glm::vec4(sAlloc.ConservativeLocalMax, maxWPO);
                    data.ArenaOffsets = glm::uvec4(
                        sAlloc.VertexByteOffset, sAlloc.IndicesByteOffset, 0u, sAlloc.PrevPosByteOffset);
                    data.ClusterAndReserved = glm::uvec4(
                        sAlloc.ClusterCount, sAlloc.CBVHByteOffset, sAlloc.CBVHByteSize, meshInst.DecalReceiverMask);
                    data.PrimaryGeometryAndMatGen = glm::uvec4(
                        sAlloc.IndicesByteOffset >> 2u, sAlloc.TotalIndexCount, sAlloc.VertexByteOffset >> 6u, matGen);
                    flags |= kGPUInstanceFlagArenaResident | kGPUInstanceFlagDeformedArena | kGPUInstanceFlagHasClusterDAG;
                    flags &= ~kGPUInstanceFlagHasMeshlets;
                    if (!matRec.UseCustomShader &&
                        surf != SurfaceType::Transparent &&
                        surf != SurfaceType::Additive) {
                        const uint32_t cullIdx = (cull == CullMode::Back)
                            ? 1u
                            : ((cull == CullMode::Front) ? 2u : 0u);
                        bucketKey = (surf == SurfaceType::Cutout) ? (3u + cullIdx) : cullIdx;
                    }
                    data.MaterialAndFlags.z = flags;
                    data.MaterialAndFlags.w = bucketKey;
                    deformedArenaUsed = true;
                } else if (geo.Valid) {
                    data.ArenaOffsets = glm::uvec4(
                        static_cast<uint32_t>(geo.VertexByteOffset),
                        static_cast<uint32_t>(geo.IndexByteOffset),
                        geo.HasMeshlets ? static_cast<uint32_t>(geo.MeshletDescByteOffset) : 0u,
                        static_cast<uint32_t>(geo.LODRecordByteOffset));
                    data.ClusterAndReserved = glm::uvec4(
                        geo.HasMeshlets ? geo.MeshletCount : 0u,
                        geo.HierarchyByteSize > 0ull ? static_cast<uint32_t>(geo.HierarchyByteOffset) : 0u,
                        geo.HierarchyByteSize > 0ull ? static_cast<uint32_t>(geo.HierarchyByteSize) : 0u,
                        meshInst.DecalReceiverMask);
                    const auto& slices = nativeView->GetLODSlices();
                    const uint32_t slice0IdxCount = !slices.empty() ? slices[0].IndexCount : geo.IndexCount;
                    const uint32_t slice0BaseIndex = geo.BaseIndex + (!slices.empty() ? slices[0].IndexOffset : 0u);
                    const int32_t slice0BaseVert = geo.BaseVertex + (!slices.empty() ? static_cast<int32_t>(slices[0].VertexOffset) : 0);
                    data.PrimaryGeometryAndMatGen = glm::uvec4(
                        slice0BaseIndex,
                        slice0IdxCount,
                        static_cast<uint32_t>(slice0BaseVert),
                        matGen);
                    flags |= kGPUInstanceFlagArenaResident;
                    if (geo.HasMeshlets) flags |= kGPUInstanceFlagHasMeshlets;
                    if (geo.HierarchyByteSize > 0ull) flags |= kGPUInstanceFlagHasClusterDAG;
                    if (!matRec.UseCustomShader &&
                        surf != SurfaceType::Transparent &&
                        surf != SurfaceType::Additive) {
                        const uint32_t cullIdx = (cull == CullMode::Back)
                            ? 1u
                            : ((cull == CullMode::Front) ? 2u : 0u);
                        bucketKey = (surf == SurfaceType::Cutout) ? (3u + cullIdx) : cullIdx;
                    }
                    data.MaterialAndFlags.z = flags;
                    data.MaterialAndFlags.w = bucketKey;
                } else {
                    data.PrimaryGeometryAndMatGen = glm::uvec4(0u, nativeView->GetLODIndexCount(0u), 0u, matGen);
                    data.ClusterAndReserved.w = meshInst.DecalReceiverMask;
                }

                vs.ShadowInstances[slotOut] = data;
                vs.SlotChangedEpoch[slotOut] = nextEpoch;
                anyMutation = true;

                meta.WasSplineDeformed = hasSplineDeform;
                meta.EntityID = meshInst.EntityID;
                meta.StableUUID = meshInst.StableUUID;
                meta.LastTransformEpoch = meshInst.TransformEpoch;
                meta.HasMotionHistory = meshInst.HasMotionHistory;
                meta.CastsShadows = meshInst.CastsShadows;
                meta.UseCustomShader = matRec.UseCustomShader;
                meta.UsesDisplacement = usesDisp;
                meta.LightChannelMask = meshInst.LightChannelMask;
                meta.DecalMask = meshInst.DecalReceiverMask;
                meta.MaxWPOBits = maxWPOBits;
                meta.SelectedLOD = selectedLOD;
                meta.MatGen64 = matGen64;
                meta.GeomGen64 = geomGen64;
                meta.VertexBufNative = vertexBufNative;
                meta.IndexBufNative = indexBufNative;
                meta.SurfaceAndCullPacked = packedSurfCull;
                meta.ArenaHandle = geo;
                meta.LastWorldTransform = meshInst.WorldTransform;
                meta.LastPrevWorldTransform = prevTransform;
            }

            vs.WorldToInst[meshIdx] = static_cast<uint32_t>(slotOut);
            retainedMeshes.push_back(nativeView);
            ++staticCursor;
        }
        vs.StaticMeta.resize(staticCursor);

        // 2. Skeletal meshes
        for (size_t skinIdx = 0u; skinIdx < world.Skins.size(); ++skinIdx) {
            if (!deformedSkins || skinIdx >= deformedSkins->SkinAllocations.size()) continue;
            const auto& alloc = deformedSkins->SkinAllocations[skinIdx];
            const auto& skin = world.Skins[skinIdx];
            if (!alloc.Valid || !skin.Visible || !skin.NativeView || !skin.NativeView->IsValid()) continue;

            GPUInstanceData data{};
            PackMatrixColumns(skin.WorldTransform,
                              data.WorldCol0, data.WorldCol1, data.WorldCol2, data.WorldCol3);
            const glm::mat4& prevTransform = alloc.HasMotionHistory ? alloc.PrevWorldTransform : skin.WorldTransform;
            PackMatrixColumns(prevTransform,
                              data.PrevWorldCol0, data.PrevWorldCol1, data.PrevWorldCol2, data.PrevWorldCol3);

            const ConservativeWorldSphere sphere = ComputeConservativeWorldSphere(
                alloc.ConservativeLocalMin,
                alloc.ConservativeLocalMax,
                skin.WorldTransform);
            data.WorldBoundsSphere = glm::vec4(sphere.Center, sphere.Radius);
            data.LocalBoundsMinAndScale = glm::vec4(alloc.ConservativeLocalMin, sphere.MaxAxisScale);
            data.LocalBoundsMaxAndPad = glm::vec4(alloc.ConservativeLocalMax, 0.0f);

            const uint64_t uuidVal = static_cast<uint64_t>(skin.StableUUID);
            const uint32_t skinGeomGen = static_cast<uint32_t>(
                (skin.NativeView->GetVertexHandle().Generation ^
                 (skin.NativeView->GetClusterMetadataHandle().Generation << 16u)) & 0xFFFFFFFFull);
            data.IdentityAndGeneration = glm::uvec4(
                skin.EntityID,
                static_cast<uint32_t>(uuidVal & 0xFFFFFFFFull),
                skin.LightChannelMask,
                skinGeomGen);

            SurfaceType surf = SurfaceType::Opaque;
            CullMode cull = CullMode::None;
            uint32_t matGen = 0u;
            bool isCustomNonGraph = false;
            if (!skin.SubmeshMaterials.empty()) {
                isCustomNonGraph = skin.SubmeshMaterials[0].UseCustomShader && !skin.SubmeshMaterials[0].UseMaterialGraph;
                if (const auto& rhiMat = skin.SubmeshMaterials[0].RHIMaterialAsset) {
                    surf = rhiMat->GetSurfaceType();
                    cull = rhiMat->GetDesc().CullMode;
                    const uint64_t matGen64 = MaterialResolver::ComputeGeneration(*rhiMat);
                    matGen = static_cast<uint32_t>(matGen64 ^ (matGen64 >> 32u));
                    retainedMaterials.push_back(rhiMat);
                }
            }

            uint32_t flags = kGPUInstanceFlagVisible |
                             kGPUInstanceFlagIsSkinned |
                             kGPUInstanceFlagDeformedArena |
                             kGPUInstanceFlagHasClusterDAG |
                             kGPUInstanceFlagHasLightChannelMask;
            if (skin.CastsShadows && !isCustomNonGraph &&
                surf != SurfaceType::Transparent && surf != SurfaceType::Additive) {
                flags |= kGPUInstanceFlagCastsShadows;
            }
            if (alloc.HasMotionHistory) flags |= kGPUInstanceFlagHasMotionHistory;
            if (cull == CullMode::None) flags |= kGPUInstanceFlagTwoSided;
            if (surf == SurfaceType::Cutout) flags |= kGPUInstanceFlagCutout;

            uint32_t bucketKey = kGPUPipelineBucketFallbackDirect;
            if (!isCustomNonGraph && (surf == SurfaceType::Opaque || surf == SurfaceType::Cutout)) {
                const uint32_t cullIdx = (cull == CullMode::Back)
                    ? 1u
                    : ((cull == CullMode::Front) ? 2u : 0u);
                bucketKey = (surf == SurfaceType::Cutout) ? (3u + cullIdx) : cullIdx;
            }

            data.MaterialAndFlags = glm::uvec4(0u, PackLODSurfaceCull(1u, 0u, surf, cull), flags, bucketKey);
            data.ArenaOffsets = glm::uvec4(alloc.VertexByteOffset, alloc.IndicesByteOffset, 0u, alloc.PrevPosByteOffset);
            data.ClusterAndReserved = glm::uvec4(alloc.ClusterCount, alloc.CBVHByteOffset, alloc.CBVHByteSize, skin.DecalReceiverMask);
            data.PrimaryGeometryAndMatGen = glm::uvec4(alloc.IndicesByteOffset >> 2u, alloc.TotalIndexCount, alloc.VertexByteOffset >> 6u, matGen);

            const size_t slotOut = instCursor++;
            ensureCapacityForIndex(slotOut);
            anyMutation |= vs.CullMirror.Set(slotOut, {}, nextEpoch);
            vs.ShadowFoliageMeta[slotOut] = {};
            if (slotOut >= prevShadowCount || std::memcmp(&vs.ShadowInstances[slotOut], &data, sizeof(GPUInstanceData)) != 0) {
                vs.ShadowInstances[slotOut] = data;
                vs.SlotChangedEpoch[slotOut] = nextEpoch;
                anyMutation = true;
            }

            vs.WorldSkinToInst[skinIdx] = static_cast<uint32_t>(slotOut);
            retainedSkinned.push_back(skin.NativeView);
            deformedArenaUsed = true;
        }

        // 3. Foliage instanced batches (revision + visibility bitmask cached per view)
        for (size_t batchIdx = 0u; batchIdx < world.InstancedBatches.size(); ++batchIdx) {
            const auto& batch = world.InstancedBatches[batchIdx];
            if (!batch.Visible || !batch.Instances || batch.Instances->empty()) continue;

            uint32_t matGen = 0u;
            if (batch.Material.RHIMaterialAsset) {
                const uint64_t matGen64 = MaterialResolver::ComputeGeneration(*batch.Material.RHIMaterialAsset);
                matGen = static_cast<uint32_t>(matGen64 ^ (matGen64 >> 32u));
                retainedMaterials.push_back(batch.Material.RHIMaterialAsset);
            }
            if (batch.NativeView && batch.NativeView->IsValid()) {
                retainedMeshes.push_back(batch.NativeView);
            }

            const uint64_t visHash = Detail::ComputeFoliageBatchVisibilityHash(batch);
            const uint64_t geomGen = (batch.NativeView && batch.NativeView->IsValid())
                ? batch.NativeView->GetGeometryGeneration()
                : 0ull;
            uint32_t scaleBits = 0u;
            uint32_t cullBits = 0u;
            uint32_t naniteMaxDistBits = 0u;
            const float scaleZero = std::max(0.0f, batch.ScaleToZeroStart);
            const float cullDist = std::max(0.0f, batch.CullDistance);
            const float naniteMaxDist = Detail::ComputeFoliageNaniteMaxDistance(batch);
            std::memcpy(&scaleBits, &scaleZero, sizeof(scaleBits));
            std::memcpy(&cullBits, &cullDist, sizeof(cullBits));
            std::memcpy(&naniteMaxDistBits, &naniteMaxDist, sizeof(naniteMaxDistBits));

            const ArenaGeometryHandle batchGeo = (arena && batch.NativeView && batch.NativeView->IsValid())
                ? arena->AdmitMeshView(batch.NativeView, uploadCmd)
                : ArenaGeometryHandle{};
            if (batchGeo.Valid) {
                arenaAdmittedAny = true;
            }

            const Detail::FoliageBatchKey key{ batch.OwnerId, batch.BatchId };
            auto& cached = vs.FoliageBatches[key];
            const bool batchValid =
                !viewOriginChanged &&
                !cached.Instances.empty() &&
                cached.LastUsedFrame != 0ull &&
                cached.ContentRevision == batch.ContentRevision &&
                cached.VisibilityBitmaskHash == visHash &&
                cached.NativeViewGeomGen == geomGen &&
                cached.MatGen == matGen &&
                cached.ShadowPolicy == static_cast<uint32_t>(batch.ShadowPolicy) &&
                cached.ScaleStartBits == scaleBits &&
                cached.CullDistBits == cullBits &&
                cached.NaniteMaxDistBits == naniteMaxDistBits &&
                cached.ArenaHandle.Valid == batchGeo.Valid &&
                (!batchGeo.Valid || (cached.ArenaHandle.VertexByteOffset == batchGeo.VertexByteOffset &&
                                     cached.ArenaHandle.IndexByteOffset == batchGeo.IndexByteOffset));

            bool rebuilt = false;
            if (batchValid) {
                ++m_FoliageBatchCacheHits;
            } else {
                ++m_FoliageBatchCacheMisses;
                cached.Instances.clear();
                cached.FoliageMeta.clear();
                Detail::BuildSingleInstancedBatchGPUData(batch, cached.Instances, &cached.FoliageMeta, cached.ArenaHandle, arena, uploadCmd);
                cached.ContentRevision = batch.ContentRevision;
                cached.VisibilityBitmaskHash = visHash;
                cached.NativeViewGeomGen = geomGen;
                cached.MatGen = matGen;
                cached.ShadowPolicy = static_cast<uint32_t>(batch.ShadowPolicy);
                cached.ScaleStartBits = scaleBits;
                cached.CullDistBits = cullBits;
                cached.NaniteMaxDistBits = naniteMaxDistBits;
                rebuilt = true;
            }
            // A missing batch may have lent the same range to a regular mesh.
            const bool continuous = cached.LastUsedFrame + 1ull == vs.FrameSeq;
            cached.LastUsedFrame = vs.FrameSeq;

            const size_t n = cached.Instances.size();
            const size_t baseOffset = instCursor;
            instCursor += n;
            ensureCapacityForIndex(instCursor > 0u ? instCursor - 1u : 0u);
            vs.WorldInstancedBatchRanges[batchIdx] = InstancedBatchInstanceRange{
                static_cast<uint32_t>(baseOffset),
                static_cast<uint32_t>(n),
                cached.ArenaHandle
            };

            if (rebuilt || !continuous ||
                cached.LastShadowOffset != baseOffset ||
                cached.LastShadowSize != n ||
                baseOffset + n > prevShadowCount) {
                for (size_t i = 0u; i < n; ++i) {
                    const size_t dstIdx = baseOffset + i;
                    anyMutation |= vs.CullMirror.Set(dstIdx, {}, nextEpoch);
                    const GPUFoliageInstanceMeta emptyMeta{};
                    const GPUFoliageInstanceMeta& srcMeta = (i < cached.FoliageMeta.size()) ? cached.FoliageMeta[i] : emptyMeta;
                    if (dstIdx >= prevShadowCount ||
                        std::memcmp(&vs.ShadowInstances[dstIdx], &cached.Instances[i], sizeof(GPUInstanceData)) != 0 ||
                        std::memcmp(&vs.ShadowFoliageMeta[dstIdx], &srcMeta, sizeof(GPUFoliageInstanceMeta)) != 0) {
                        vs.ShadowInstances[dstIdx] = cached.Instances[i];
                        vs.ShadowFoliageMeta[dstIdx] = srcMeta;
                        vs.SlotChangedEpoch[dstIdx] = nextEpoch;
                        anyMutation = true;
                    }
                }
            }
            cached.LastShadowOffset = baseOffset;
            cached.LastShadowSize = n;
        }
        if (vs.FoliageBatches.size() > world.InstancedBatches.size() * 2u + 16u) {
            std::erase_if(vs.FoliageBatches, [&](const auto& kv) {
                return kv.second.LastUsedFrame != vs.FrameSeq;
            });
        }

        const size_t totalCount = instCursor;
        const bool layoutChanged = (totalCount != vs.LastTotalInstances);
        if (layoutChanged) {
            vs.CullMirror.Resize(totalCount);
            vs.ShadowInstances.resize(totalCount);
            vs.ShadowFoliageMeta.resize(totalCount);
            vs.SlotChangedEpoch.resize(totalCount);
            vs.LastTotalInstances = totalCount;
            ++vs.LayoutEpoch;
        }
        if (anyMutation) {
            vs.MutationEpoch = nextEpoch;
        }

        if (arena && arenaAdmittedAny && arena->IsValid()) {
            retainedArenaLeases.push_back(arena->AcquireBufferLease());
        }
        if (deformedArenaUsed && deformedSkins && deformedSkins->DeformedArenaLease.IsLive()) {
            retainedArenaLeases.push_back(deformedSkins->DeformedArenaLease);
        }

        const uint64_t totalBytes = static_cast<uint64_t>(totalCount) * sizeof(GPUInstanceData);
        const uint64_t totalMetaBytes = static_cast<uint64_t>(totalCount) * sizeof(GPUFoliageInstanceMeta);
        m_LastTotalInstanceCount = totalCount;
        m_LastTotalBytes = totalBytes;

        const bool canDelta = !slotResized &&
                              totalCount > 0u &&
                              slot.LastSyncedViewKey == viewKey &&
                              slot.LastSyncedLayoutEpoch == vs.LayoutEpoch &&
                              slot.LastSyncedInstanceCount == static_cast<uint32_t>(totalCount);

        if (!Detail::UploadCullMeta(slot.CullMetaBuffer, vs.CullMirror,
                canDelta ? slot.LastSyncedEpoch : 0ull, m_LastCullMetaUploadedBytes)) {
            ResetSlotSync(slot);
            result.Diagnostic = m_LastDiagnostic = "INSTANCE_STREAM_UPLOAD_FAILED: cull metadata.";
            return result;
        }
        if (canDelta) {
            uint64_t uploadedInsts = 0ull;
            uint64_t uploadedBytes = 0ull;
            if (!Detail::UploadDirtyRuns(
                    slot.Buffer,
                    &slot.FoliageMetaBuffer,
                    vs.ShadowInstances,
                    vs.ShadowFoliageMeta,
                    vs.SlotChangedEpoch,
                    slot.LastSyncedEpoch,
                    slot.BaseReservedTags,
                    slot.CachedReservedTags,
                    slot.CachedBucketKeys,
                    slot.CachedBucketFlags,
                    uploadedInsts,
                    uploadedBytes)) {
                ResetSlotSync(slot);
                result.Diagnostic = "INSTANCE_STREAM_UPLOAD_FAILED: delta UpdateData failed on active slot.";
                m_LastDiagnostic = result.Diagnostic;
                return result;
            }
            slot.LastSyncedEpoch = vs.MutationEpoch;
            ++m_DeltaUploadCount;
            m_LastUploadedInstanceCount = uploadedInsts;
            m_LastUploadedBytes = uploadedBytes;
        } else {
            if (totalCount > 0u) {
                if (!slot.Buffer.UpdateData(vs.ShadowInstances.data(), totalBytes, 0ull) ||
                    !slot.FoliageMetaBuffer.UpdateData(vs.ShadowFoliageMeta.data(), totalMetaBytes, 0ull)) {
                    ResetSlotSync(slot);
                    result.Diagnostic = "INSTANCE_STREAM_UPLOAD_FAILED: UpdateData failed on active slot.";
                    m_LastDiagnostic = result.Diagnostic;
                    return result;
                }
            }
            slot.BaseReservedTags.resize(totalCount);
            slot.CachedReservedTags.resize(totalCount);
            slot.CachedBucketKeys.resize(totalCount);
            slot.CachedBucketFlags.resize(totalCount);
            for (size_t i = 0u; i < totalCount; ++i) {
                slot.BaseReservedTags[i] = vs.ShadowInstances[i].MaterialAndFlags.x;
                slot.CachedReservedTags[i] = vs.ShadowInstances[i].MaterialAndFlags.x;
                slot.CachedBucketKeys[i] = vs.ShadowInstances[i].MaterialAndFlags.w;
                slot.CachedBucketFlags[i] = vs.ShadowInstances[i].MaterialAndFlags.z;
            }
            slot.LastSyncedViewKey = viewKey;
            slot.LastSyncedLayoutEpoch = vs.LayoutEpoch;
            slot.LastSyncedInstanceCount = static_cast<uint32_t>(totalCount);
            slot.LastSyncedEpoch = vs.MutationEpoch;
            ++m_FullUploadCount;
            m_LastUploadedInstanceCount = totalCount;
            m_LastUploadedBytes = totalBytes;
        }

        slot.Recording = true;
        slot.InFlightToken = {};
        slot.SliceGeneration = m_NextSliceGeneration++;
        slot.InstanceCount = static_cast<uint32_t>(totalCount);
        slot.RetainedMeshViews = std::move(retainedMeshes);
        slot.RetainedSkinnedViews = std::move(retainedSkinned);
        slot.RetainedMaterials = std::move(retainedMaterials);
        slot.RetainedArenaLeases = std::move(retainedArenaLeases);

        result.SlotIndex = static_cast<uint32_t>(chosenSlotIdx);
        result.SliceGeneration = slot.SliceGeneration;
        result.InstanceCount = slot.InstanceCount;
        result.Buffer = &slot.Buffer;
        result.BufferLease = slot.Buffer.AcquireLease();
        // Keep every ring slot synchronized, but let both cullers bind the neutral
        // record when the entire slice opts out. Size zero inherits view policy.
        result.CullMetaBuffer = vs.CullMirror.NonNeutral ? &slot.CullMetaBuffer : nullptr;
        result.CullMetaLease = slot.CullMetaBuffer.AcquireLease();
        result.FoliageMetaBuffer = &slot.FoliageMetaBuffer;
        result.FoliageMetaLease = slot.FoliageMetaBuffer.AcquireLease();
        result.WorldMeshToInstanceIndex = vs.WorldToInst;
        result.WorldMeshArenaHandles = vs.WorldArena;
        result.WorldSkinToInstanceIndex = vs.WorldSkinToInst;
        result.WorldInstancedBatchRanges = vs.WorldInstancedBatchRanges;
        result.Valid = true;
        return result;
    }

    bool GPUInstanceStream::PatchReservedTags(const GPUInstanceStreamSlice& slice,
                                              std::span<const uint32_t> reservedTagsByInstance) {
        if (!slice.Valid || slice.SlotIndex >= m_Slots.size()) return false;
        Slot& slot = m_Slots[slice.SlotIndex];
        if (!slot.Recording || slot.SliceGeneration != slice.SliceGeneration) return false;
        return Detail::PatchReservedTagsDelta(
            slot.Buffer,
            slot.InstanceCount,
            slot.BaseReservedTags,
            slot.CachedReservedTags,
            reservedTagsByInstance,
            m_PatchMapCalls,
            m_PatchUploadedBytes);
    }

    bool GPUInstanceStream::PatchMaterialBuckets(const GPUInstanceStreamSlice& slice,
                                                 std::span<const GPUInstanceBucketPatch> patchesByInstance) {
        if (!slice.Valid || slice.SlotIndex >= m_Slots.size()) return false;
        Slot& slot = m_Slots[slice.SlotIndex];
        if (!slot.Recording || slot.SliceGeneration != slice.SliceGeneration) return false;
        return Detail::PatchMaterialBucketsDelta(
            slot.Buffer,
            slot.InstanceCount,
            slot.CachedBucketKeys,
            slot.CachedBucketFlags,
            patchesByInstance,
            m_PatchMapCalls,
            m_PatchUploadedBytes);
    }

    bool GPUInstanceStream::PatchStreamingFlags(const GPUInstanceStreamSlice& slice,
                                                std::span<const uint8_t> hasVPAGByInstance) {
        if (!slice.Valid || slice.SlotIndex >= m_Slots.size()) return false;
        Slot& slot = m_Slots[slice.SlotIndex];
        if (!slot.Recording || slot.SliceGeneration != slice.SliceGeneration) return false;
        return Detail::PatchStreamingFlagsDelta(
            slot.Buffer,
            slot.InstanceCount,
            slot.CachedBucketFlags,
            hasVPAGByInstance,
            m_PatchMapCalls,
            m_PatchUploadedBytes);
    }

    void GPUInstanceStream::CommitSlice(const GPUInstanceStreamSlice& slice, RHI::RHICompletionToken token) {
        if (!slice.Valid || slice.SlotIndex >= m_Slots.size()) return;
        Slot& slot = m_Slots[slice.SlotIndex];
        if (slot.SliceGeneration != slice.SliceGeneration) return;
        slot.Recording = false;
        slot.InFlightToken = token;
    }

    void GPUInstanceStream::AbandonSlice(const GPUInstanceStreamSlice& slice, std::string_view reason) {
        if (!slice.Valid || slice.SlotIndex >= m_Slots.size()) return;
        Slot& slot = m_Slots[slice.SlotIndex];
        if (slot.SliceGeneration != slice.SliceGeneration) return;
        slot.Recording = false;
        slot.InFlightToken = {};
        slot.InstanceCount = 0u;
        ReleaseSlotRetentions(slot);
        ++m_AbandonedSliceCount;
        m_LastDiagnostic = reason.empty()
            ? "INSTANCE_STREAM_SUBMISSION_ABANDONED: unsubmitted slice released."
            : std::string("INSTANCE_STREAM_SUBMISSION_ABANDONED: ") + std::string(reason);
    }

    GPUInstanceStreamStats GPUInstanceStream::GetStats() const {
        auto& device = RHI::RHIDevice::Get();
        GPUInstanceStreamStats stats{};
        stats.SlotCount = static_cast<uint32_t>(m_Slots.size());
        stats.ReclaimedSliceCount = m_ReclaimedSliceCount;
        stats.AbandonedSliceCount = m_AbandonedSliceCount;
        stats.ExhaustionCount = m_ExhaustionCount;
        stats.DeviceResetCount = m_DeviceResetCount;
        stats.FullUploadCount = m_FullUploadCount;
        stats.DeltaUploadCount = m_DeltaUploadCount;
        stats.LastUploadedInstanceCount = m_LastUploadedInstanceCount;
        stats.LastTotalInstanceCount = m_LastTotalInstanceCount;
        stats.LastUploadedBytes = m_LastUploadedBytes;
        stats.LastCullMetaUploadedBytes = m_LastCullMetaUploadedBytes;
        for (const auto& slot : m_Slots)
            stats.CullMetaCapacityBytes += uint64_t(slot.InstanceCapacity) * sizeof(GPUInstanceCullMeta);
        stats.LastTotalBytes = m_LastTotalBytes;
        stats.FoliageBatchCacheHits = m_FoliageBatchCacheHits;
        stats.FoliageBatchCacheMisses = m_FoliageBatchCacheMisses;
        stats.PatchMapCalls = m_PatchMapCalls;
        stats.PatchUploadedBytes = m_PatchUploadedBytes;
        stats.LastDiagnostic = m_LastDiagnostic;

        for (const auto& slot : m_Slots) {
            if (slot.Recording) {
                ++stats.RecordingSliceCount;
            } else if (slot.InFlightToken && (!device.IsNativeReady() || !device.IsCompleted(slot.InFlightToken))) {
                ++stats.InFlightSliceCount;
            }
            stats.TotalRetainedGenerations +=
                slot.RetainedMeshViews.size() + slot.RetainedMaterials.size() + slot.RetainedArenaLeases.size();
        }
        return stats;
    }

    bool GPUInstanceStream::IsInstancedMemberVisible(const RenderInstancedBatch& batch, size_t instanceIndex) {
        if (!batch.Visible || !batch.Instances || instanceIndex >= batch.Instances->size()) return false;
        const auto& pod = (*batch.Instances)[instanceIndex];
        if ((pod.DensityAndMaskFlags & 0x1u) == 0u) return false;
        if (!batch.VisibilityBitmask.empty()) {
            const size_t wordIdx = instanceIndex >> 6u;
            const size_t bitIdx = instanceIndex & 63u;
            if (wordIdx < batch.VisibilityBitmask.size()) {
                return ((batch.VisibilityBitmask[wordIdx] >> bitIdx) & 1ull) != 0ull;
            }
        }
        return true;
    }

    void GPUInstanceStream::BuildInstancedBatchGPUData(const RenderWorld& world,
                                                       std::vector<GPUInstanceData>& outInstances,
                                                       UnifiedGeometryArena* arena,
                                                       RHI::RHICommandBuffer* uploadCmd,
                                                       std::vector<GPUFoliageInstanceMeta>* outFoliageMeta) {
        for (const auto& batch : world.InstancedBatches) {
            ArenaGeometryHandle unusedGeo{};
            Detail::BuildSingleInstancedBatchGPUData(batch, outInstances, outFoliageMeta, unusedGeo, arena, uploadCmd);
        }
    }

} // namespace Kite
