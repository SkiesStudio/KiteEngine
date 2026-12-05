#include <Kite/GPUInstanceStream.hpp>
#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/LODSelection.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/ViewContext.hpp>

#include <algorithm>
#include <cstring>
#include <limits>

namespace Kite {
    namespace {
        uint32_t FloatAsUIntBits(float value) {
            uint32_t bits = 0u;
            std::memcpy(&bits, &value, sizeof(bits));
            return bits;
        }
    }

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
        slot.Buffer = std::move(candidate);
        slot.InstanceCapacity = cap;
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
            slot.InFlightToken = {};
            slot.Recording = false;
            slot.InstanceCount = 0u;
            slot.InstanceCapacity = 0u;
            slot.SliceGeneration = 0ull;
        }
        m_Slots.clear();
        m_DeviceEpoch = 0ull;
        m_Initialized = false;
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
                continue;
            }
            const bool busyByToken = slot.InFlightToken && !device.IsCompleted(slot.InFlightToken);
            const bool busyByResources = device.GetResources().IsInUse(slot.Buffer.AcquireLease());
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
        }

        std::vector<GPUInstanceData> packed;
        packed.reserve(world.Meshes.size() + world.Skins.size() + instancedVisibleCount);
        std::vector<uint32_t> worldToInst(world.Meshes.size(), UINT32_MAX);
        std::vector<ArenaGeometryHandle> worldArena(world.Meshes.size());
        std::vector<uint32_t> worldSkinToInst(world.Skins.size(), UINT32_MAX);

        std::vector<std::shared_ptr<const RHI::RHIMeshView>> retainedMeshes;
        std::vector<std::shared_ptr<const RHI::RHISkinnedMeshView>> retainedSkinned;
        std::vector<std::shared_ptr<const RHI::RHIMaterial>> retainedMaterials;
        std::vector<RHI::RHIResourceLease> retainedArenaLeases;
        retainedMeshes.reserve(world.Meshes.size());
        retainedSkinned.reserve(world.Skins.size());
        retainedMaterials.reserve(world.Meshes.size() + world.Skins.size());
        bool arenaAdmittedAny = false;
        bool deformedArenaUsed = false;

        for (size_t meshIdx = 0u; meshIdx < world.Meshes.size(); ++meshIdx) {
            const auto& meshInst = world.Meshes[meshIdx];
            const auto* meshRec = world.FindMeshRecord(meshInst);
            const auto& nativeView = meshRec ? meshRec->NativeView : nullptr;
            if (!nativeView || !nativeView->IsValid()) continue;

            GPUInstanceData data{};
            PackMatrixColumns(meshInst.WorldTransform,
                              data.WorldCol0, data.WorldCol1, data.WorldCol2, data.WorldCol3);
            const glm::mat4& prevTransform = meshInst.HasMotionHistory ? meshInst.PrevWorldTransform : meshInst.WorldTransform;
            PackMatrixColumns(prevTransform,
                              data.PrevWorldCol0, data.PrevWorldCol1, data.PrevWorldCol2, data.PrevWorldCol3);

            const float maxWPO = std::max(0.0f, meshInst.MaxWPOExtent);
            const ConservativeWorldSphere sphere = ComputeConservativeWorldSphere(
                nativeView->GetBoundingMin(),
                nativeView->GetBoundingMax(),
                meshInst.WorldTransform);
            data.WorldBoundsSphere = glm::vec4(sphere.Center, sphere.Radius + maxWPO);
            data.LocalBoundsMinAndScale = glm::vec4(nativeView->GetBoundingMin(), sphere.MaxAxisScale);
            data.LocalBoundsMaxAndPad = glm::vec4(nativeView->GetBoundingMax(), maxWPO);

            const uint64_t uuidVal = static_cast<uint64_t>(meshInst.StableUUID);
            data.IdentityAndGeneration = glm::uvec4(
                meshInst.EntityID,
                static_cast<uint32_t>(uuidVal & 0xFFFFFFFFull),
                static_cast<uint32_t>((uuidVal >> 32u) & 0xFFFFFFFFull),
                static_cast<uint32_t>(nativeView->GetGeometryGeneration() & 0xFFFFFFFFull));

            const auto& matRec = world.GetMaterialRecord(meshInst);
            SurfaceType surf = SurfaceType::Opaque;
            CullMode cull = CullMode::None;
            uint32_t matGen = 0u;
            if (matRec.RHIMaterialAsset) {
                const auto& rhiMat = matRec.RHIMaterialAsset;
                surf = rhiMat->GetSurfaceType();
                cull = rhiMat->GetDesc().CullMode;
                const uint64_t matGen64 = MaterialResolver::ComputeGeneration(*rhiMat);
                matGen = static_cast<uint32_t>(matGen64 ^ (matGen64 >> 32u));
                retainedMaterials.push_back(rhiMat);
            }

            uint8_t selectedLOD = 0u;
            if (viewCtx) {
                if (const auto sel = viewCtx->FindLastLODSelection(meshInst.EntityID, meshInst.StableUUID); sel.has_value()) {
                    selectedLOD = static_cast<uint8_t>(std::min<uint32_t>(sel->PrimaryLOD, 255u));
                }
            }

            uint32_t flags = kGPUInstanceFlagVisible;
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

            const uint8_t lodCount = static_cast<uint8_t>(std::min<uint32_t>(nativeView->GetLODCount(), 255u));
            uint32_t bucketKey = kGPUPipelineBucketFallbackDirect;
            data.MaterialAndFlags = glm::uvec4(
                0u,
                PackLODSurfaceCull(lodCount, selectedLOD, surf, cull),
                flags,
                bucketKey);

            if (arena) {
                const ArenaGeometryHandle geo = arena->AdmitMeshView(nativeView, uploadCmd);
                if (geo.Valid) {
                    worldArena[meshIdx] = geo;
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
                    if (geo.HasMeshlets) {
                        flags |= kGPUInstanceFlagHasMeshlets;
                    }
                    if (geo.HierarchyByteSize > 0ull) {
                        flags |= kGPUInstanceFlagHasClusterDAG;
                    }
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
                    arenaAdmittedAny = true;
                } else {
                    data.PrimaryGeometryAndMatGen = glm::uvec4(0u, nativeView->GetLODIndexCount(0u), 0u, matGen);
                    data.ClusterAndReserved.w = meshInst.DecalReceiverMask;
                }
            } else {
                data.PrimaryGeometryAndMatGen = glm::uvec4(0u, nativeView->GetLODIndexCount(0u), 0u, matGen);
                data.ClusterAndReserved.w = meshInst.DecalReceiverMask;
            }

            worldToInst[meshIdx] = static_cast<uint32_t>(packed.size());
            retainedMeshes.push_back(nativeView);
            packed.push_back(data);
        }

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
                static_cast<uint32_t>((uuidVal >> 32u) & 0xFFFFFFFFull),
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
                             kGPUInstanceFlagHasClusterDAG;
            if (skin.CastsShadows && !isCustomNonGraph &&
                surf != SurfaceType::Transparent && surf != SurfaceType::Additive) {
                flags |= kGPUInstanceFlagCastsShadows;
            }
            if (alloc.HasMotionHistory) flags |= kGPUInstanceFlagHasMotionHistory;
            if (cull == CullMode::None) flags |= kGPUInstanceFlagTwoSided;

            uint32_t bucketKey = kGPUPipelineBucketFallbackDirect;
            if (!isCustomNonGraph && surf == SurfaceType::Opaque) {
                bucketKey = (cull == CullMode::Back)
                    ? 1u
                    : ((cull == CullMode::Front) ? 2u : 0u);
            }

            data.MaterialAndFlags = glm::uvec4(
                0u,
                PackLODSurfaceCull(1u, 0u, surf, cull),
                flags,
                bucketKey);
            data.ArenaOffsets = glm::uvec4(
                alloc.VertexByteOffset,
                alloc.IndicesByteOffset,
                0u,
                alloc.PrevPosByteOffset);
            data.ClusterAndReserved = glm::uvec4(
                alloc.ClusterCount,
                alloc.CBVHByteOffset,
                alloc.CBVHByteSize,
                skin.DecalReceiverMask);
            data.PrimaryGeometryAndMatGen = glm::uvec4(
                alloc.IndicesByteOffset >> 2u,
                alloc.TotalIndexCount,
                alloc.VertexByteOffset >> 6u,
                matGen);

            worldSkinToInst[skinIdx] = static_cast<uint32_t>(packed.size());
            retainedSkinned.push_back(skin.NativeView);
            packed.push_back(data);
            deformedArenaUsed = true;
        }

        if (!world.InstancedBatches.empty()) {
            const size_t beforeCount = packed.size();
            BuildInstancedBatchGPUData(world, packed, arena, uploadCmd);
            if (packed.size() > beforeCount) {
                for (const auto& batch : world.InstancedBatches) {
                    if (!batch.Visible || !batch.Instances || !batch.NativeView || !batch.NativeView->IsValid()) continue;
                    retainedMeshes.push_back(batch.NativeView);
                    if (batch.Material.RHIMaterialAsset) {
                        retainedMaterials.push_back(batch.Material.RHIMaterialAsset);
                    }
                    if (arena && arena->IsValid()) {
                        const ArenaGeometryHandle h = arena->AdmitMeshView(batch.NativeView, uploadCmd);
                        if (h.Valid) arenaAdmittedAny = true;
                    }
                }
            }
        }

        if (arena && arenaAdmittedAny && arena->IsValid()) {
            retainedArenaLeases.push_back(arena->AcquireBufferLease());
        }
        if (deformedArenaUsed && deformedSkins && deformedSkins->DeformedArenaLease.IsLive()) {
            retainedArenaLeases.push_back(deformedSkins->DeformedArenaLease);
        }

        if (!packed.empty()) {
            const uint64_t byteCount = static_cast<uint64_t>(packed.size()) * sizeof(GPUInstanceData);
            if (!slot.Buffer.UpdateData(packed.data(), byteCount, 0ull)) {
                result.Diagnostic = "INSTANCE_STREAM_UPLOAD_FAILED: UpdateData failed on active slot.";
                m_LastDiagnostic = result.Diagnostic;
                return result;
            }
        }

        slot.Recording = true;
        slot.InFlightToken = {};
        slot.SliceGeneration = m_NextSliceGeneration++;
        slot.InstanceCount = static_cast<uint32_t>(packed.size());
        slot.RetainedMeshViews = std::move(retainedMeshes);
        slot.RetainedSkinnedViews = std::move(retainedSkinned);
        slot.RetainedMaterials = std::move(retainedMaterials);
        slot.RetainedArenaLeases = std::move(retainedArenaLeases);

        result.SlotIndex = static_cast<uint32_t>(chosenSlotIdx);
        result.SliceGeneration = slot.SliceGeneration;
        result.InstanceCount = slot.InstanceCount;
        result.Buffer = &slot.Buffer;
        result.BufferLease = slot.Buffer.AcquireLease();
        result.WorldMeshToInstanceIndex = std::move(worldToInst);
        result.WorldMeshArenaHandles = std::move(worldArena);
        result.WorldSkinToInstanceIndex = std::move(worldSkinToInst);
        result.Valid = true;
        return result;
    }

    bool GPUInstanceStream::PatchReservedTags(const GPUInstanceStreamSlice& slice,
                                              std::span<const uint32_t> reservedTagsByInstance) {
        if (!slice.Valid || slice.SlotIndex >= m_Slots.size()) return false;
        Slot& slot = m_Slots[slice.SlotIndex];
        if (!slot.Recording || slot.SliceGeneration != slice.SliceGeneration) return false;
        if (reservedTagsByInstance.empty() || slot.InstanceCount == 0u) return true;
        if (reservedTagsByInstance.size() > slot.InstanceCount) return false;

        const uint64_t patchBytes = static_cast<uint64_t>(reservedTagsByInstance.size()) * sizeof(GPUInstanceData);
        auto* mapped = static_cast<GPUInstanceData*>(slot.Buffer.Map(0ull, patchBytes));
        if (!mapped) return false;
        for (size_t i = 0; i < reservedTagsByInstance.size(); ++i) {
            if (reservedTagsByInstance[i] != 0u) {
                mapped[i].MaterialAndFlags.x = reservedTagsByInstance[i];
            }
        }
        slot.Buffer.Unmap();
        return true;
    }

    bool GPUInstanceStream::PatchMaterialBuckets(const GPUInstanceStreamSlice& slice,
                                                 std::span<const GPUInstanceBucketPatch> patchesByInstance) {
        if (!slice.Valid || slice.SlotIndex >= m_Slots.size()) return false;
        Slot& slot = m_Slots[slice.SlotIndex];
        if (!slot.Recording || slot.SliceGeneration != slice.SliceGeneration) return false;
        if (patchesByInstance.empty() || slot.InstanceCount == 0u) return true;
        if (patchesByInstance.size() > slot.InstanceCount) return false;

        const uint64_t patchBytes = static_cast<uint64_t>(patchesByInstance.size()) * sizeof(GPUInstanceData);
        auto* mapped = static_cast<GPUInstanceData*>(slot.Buffer.Map(0ull, patchBytes));
        if (!mapped) return false;
        for (size_t i = 0; i < patchesByInstance.size(); ++i) {
            const auto& patch = patchesByInstance[i];
            if (patch.Valid == 0u) continue;
            mapped[i].MaterialAndFlags.w = patch.BucketKey;
            if (patch.TwoSided != 0u) {
                mapped[i].MaterialAndFlags.z |= kGPUInstanceFlagTwoSided;
            } else {
                mapped[i].MaterialAndFlags.z &= ~kGPUInstanceFlagTwoSided;
            }
            if (patch.IsCutout != 0u) {
                mapped[i].MaterialAndFlags.z |= kGPUInstanceFlagCutout;
            } else {
                mapped[i].MaterialAndFlags.z &= ~kGPUInstanceFlagCutout;
            }
            if (patch.IsWPO != 0u) {
                mapped[i].MaterialAndFlags.z |= kGPUInstanceFlagHasWPO;
            } else {
                mapped[i].MaterialAndFlags.z &= ~kGPUInstanceFlagHasWPO;
            }
        }
        slot.Buffer.Unmap();
        return true;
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
                                                       RHI::RHICommandBuffer* uploadCmd) {
        for (const auto& batch : world.InstancedBatches) {
            if (!batch.Visible || !batch.Instances || batch.Instances->empty()) continue;

            SurfaceType surf = SurfaceType::Opaque;
            CullMode cull = CullMode::None;
            uint32_t matGen = 0u;
            if (batch.Material.RHIMaterialAsset) {
                const auto& rhiMat = batch.Material.RHIMaterialAsset;
                surf = rhiMat->GetSurfaceType();
                cull = rhiMat->GetDesc().CullMode;
                const uint64_t matGen64 = MaterialResolver::ComputeGeneration(*rhiMat);
                matGen = static_cast<uint32_t>(matGen64 ^ (matGen64 >> 32u));
            }

            uint32_t baseFlags = kGPUInstanceFlagVisible | kGPUInstanceFlagInstancedFoliage;
            if (batch.ShadowPolicy == RenderFoliageShadowPolicy::Full) {
                baseFlags |= kGPUInstanceFlagCastsShadows;
            } else if (batch.ShadowPolicy == RenderFoliageShadowPolicy::NearOnly) {
                baseFlags |= kGPUInstanceFlagCastsShadows | kGPUInstanceFlagShadowNearOnly;
            }
            if (cull == CullMode::None) baseFlags |= kGPUInstanceFlagTwoSided;
            if (surf == SurfaceType::Cutout) baseFlags |= kGPUInstanceFlagCutout;

            ArenaGeometryHandle geo{};
            uint8_t lodCount = static_cast<uint8_t>(std::max<uint32_t>(1u, batch.LODCount));
            uint32_t bucketKey = kGPUPipelineBucketFallbackDirect;
            uint32_t baseVertex = 0u;
            uint32_t baseIndex = 0u;
            uint32_t indexCount = 0u;
            uint32_t geomGen = static_cast<uint32_t>(batch.ContentRevision & 0xFFFFFFFFu);

            glm::vec3 localMin(-0.5f, 0.0f, -0.5f);
            glm::vec3 localMax(0.5f, 1.0f, 0.5f);
            if (batch.NativeView && batch.NativeView->IsValid()) {
                localMin = batch.NativeView->GetBoundingMin();
                localMax = batch.NativeView->GetBoundingMax();
                lodCount = static_cast<uint8_t>(std::min<uint32_t>(batch.NativeView->GetLODCount(), 255u));
                geomGen = static_cast<uint32_t>(batch.NativeView->GetGeometryGeneration() & 0xFFFFFFFFull);
                indexCount = batch.NativeView->GetLODIndexCount(0u);
                if (arena) {
                    geo = arena->AdmitMeshView(batch.NativeView, uploadCmd);
                    if (geo.Valid) {
                        baseFlags |= kGPUInstanceFlagArenaResident;
                        const auto& slices = batch.NativeView->GetLODSlices();
                        indexCount = !slices.empty() ? slices[0].IndexCount : geo.IndexCount;
                        baseIndex = geo.BaseIndex + (!slices.empty() ? slices[0].IndexOffset : 0u);
                        baseVertex = static_cast<uint32_t>(geo.BaseVertex + (!slices.empty() ? static_cast<int32_t>(slices[0].VertexOffset) : 0));
                        const uint32_t cullIdx = (cull == CullMode::Back)
                            ? 1u
                            : ((cull == CullMode::Front) ? 2u : 0u);
                        bucketKey = (surf == SurfaceType::Cutout) ? (3u + cullIdx) : cullIdx;
                    }
                }
            }

            const glm::vec3 localCenter = 0.5f * (localMin + localMax);
            const float localRadius = glm::length(localMax - localCenter);

            outInstances.reserve(outInstances.size() + batch.Instances->size());
            for (size_t i = 0; i < batch.Instances->size(); ++i) {
                if (!IsInstancedMemberVisible(batch, i)) continue;
                const auto& pod = (*batch.Instances)[i];

                // Build column-major mat4 from 3x4 affine rows
                glm::mat4 worldM(1.0f);
                worldM[0] = glm::vec4(pod.TransformRow0[0], pod.TransformRow1[0], pod.TransformRow2[0], 0.0f);
                worldM[1] = glm::vec4(pod.TransformRow0[1], pod.TransformRow1[1], pod.TransformRow2[1], 0.0f);
                worldM[2] = glm::vec4(pod.TransformRow0[2], pod.TransformRow1[2], pod.TransformRow2[2], 0.0f);
                worldM[3] = glm::vec4(pod.TransformRow0[3], pod.TransformRow1[3], pod.TransformRow2[3], 1.0f);

                const float sx = glm::length(glm::vec3(worldM[0]));
                const float sy = glm::length(glm::vec3(worldM[1]));
                const float sz = glm::length(glm::vec3(worldM[2]));
                const float maxScale = std::max({ sx, sy, sz, 1e-4f });
                const glm::vec3 worldCenter = glm::vec3(worldM * glm::vec4(localCenter, 1.0f));

                const float scaleToZeroStart = std::max(0.0f, batch.ScaleToZeroStart);
                const float cullDistance = std::max(0.0f, batch.CullDistance);
                uint32_t scaleStartBits = 0u;
                uint32_t cullDistBits = 0u;
                std::memcpy(&scaleStartBits, &scaleToZeroStart, sizeof(scaleStartBits));
                std::memcpy(&cullDistBits, &cullDistance, sizeof(cullDistBits));

                GPUInstanceData data{};
                PackMatrixColumns(worldM, data.WorldCol0, data.WorldCol1, data.WorldCol2, data.WorldCol3);
                PackMatrixColumns(worldM, data.PrevWorldCol0, data.PrevWorldCol1, data.PrevWorldCol2, data.PrevWorldCol3);
                data.WorldBoundsSphere = glm::vec4(worldCenter, localRadius * maxScale);
                data.LocalBoundsMinAndScale = glm::vec4(localMin, maxScale);
                data.LocalBoundsMaxAndPad = glm::vec4(localMax, 0.5f);
                data.IdentityAndGeneration = glm::uvec4(
                    static_cast<uint32_t>(i),
                    static_cast<uint32_t>(batch.BatchId & 0xFFFFFFFFull),
                    static_cast<uint32_t>(pod.Seed),
                    geomGen);
                if (geo.Valid) {
                    data.ArenaOffsets = glm::uvec4(
                        static_cast<uint32_t>(geo.VertexByteOffset),
                        static_cast<uint32_t>(geo.IndexByteOffset),
                        geo.HasMeshlets ? static_cast<uint32_t>(geo.MeshletDescByteOffset) : 0u,
                        static_cast<uint32_t>(geo.LODRecordByteOffset));
                    data.ClusterAndReserved = glm::uvec4(
                        geo.HasMeshlets ? geo.MeshletCount : 0u,
                        scaleStartBits,
                        cullDistBits,
                        pod.GroundColorTintRGBA8);
                } else {
                    data.ClusterAndReserved = glm::uvec4(0u, scaleStartBits, cullDistBits, pod.GroundColorTintRGBA8);
                }
                data.MaterialAndFlags = glm::uvec4(
                    static_cast<uint32_t>(batch.OwnerId & 0xFFFFFFFFull),
                    PackLODSurfaceCull(lodCount, 0u, surf, cull),
                    baseFlags,
                    bucketKey);
                data.PrimaryGeometryAndMatGen = glm::uvec4(baseIndex, indexCount, baseVertex, matGen);
                outInstances.push_back(data);
            }
        }
    }

} // namespace Kite
