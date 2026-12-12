#include "GPUInstanceStreamInternal.hpp"

#include <algorithm>
#include <cstring>

namespace Kite::Detail {

    uint64_t ComputeFoliageBatchVisibilityHash(const RenderInstancedBatch& batch) {
        uint64_t h = 14695981039346656037ull;
        auto mix64 = [&](uint64_t v) {
            h ^= v;
            h *= 1099511628211ull;
        };
        mix64(batch.Visible ? 1ull : 0ull);
        mix64(batch.Instances ? static_cast<uint64_t>(batch.Instances->size()) : 0ull);
        mix64(static_cast<uint64_t>(batch.VisibilityBitmask.size()));
        for (const uint64_t word : batch.VisibilityBitmask) {
            mix64(word);
        }
        return h;
    }

    namespace {
        float ComputeSeedRandom01(uint32_t seed) noexcept {
            uint32_t x = seed + 0x9E3779B9u;
            x = (x ^ (x >> 16u)) * 0x85EBCA6Bu;
            x = (x ^ (x >> 13u)) * 0xC2B2AE35u;
            x ^= (x >> 16u);
            return static_cast<float>(x >> 8u) * (1.0f / 16777216.0f);
        }
    }

    void BuildSingleInstancedBatchGPUData(const RenderInstancedBatch& batch,
                                          std::vector<GPUInstanceData>& outInstances,
                                          std::vector<GPUFoliageInstanceMeta>* outFoliageMeta,
                                          ArenaGeometryHandle& outArenaHandle,
                                          UnifiedGeometryArena* arena,
                                          RHI::RHICommandBuffer* uploadCmd) {
        outArenaHandle = {};
        if (!batch.Visible || !batch.Instances || batch.Instances->empty()) return;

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
                outArenaHandle = arena->AdmitMeshView(batch.NativeView, uploadCmd);
                if (outArenaHandle.Valid) {
                    baseFlags |= kGPUInstanceFlagArenaResident;
                    if (outArenaHandle.HasMeshlets) {
                        baseFlags |= kGPUInstanceFlagHasMeshlets;
                    }
                    if (outArenaHandle.HierarchyByteSize > 0ull) {
                        baseFlags |= kGPUInstanceFlagHasClusterDAG;
                    }
                    const auto& slices = batch.NativeView->GetLODSlices();
                    indexCount = !slices.empty() ? slices[0].IndexCount : outArenaHandle.IndexCount;
                    baseIndex = outArenaHandle.BaseIndex + (!slices.empty() ? slices[0].IndexOffset : 0u);
                    baseVertex = static_cast<uint32_t>(outArenaHandle.BaseVertex + (!slices.empty() ? static_cast<int32_t>(slices[0].VertexOffset) : 0));
                    const uint32_t cullIdx = (cull == CullMode::Back)
                        ? 1u
                        : ((cull == CullMode::Front) ? 2u : 0u);
                    bucketKey = (surf == SurfaceType::Cutout) ? (3u + cullIdx) : cullIdx;
                }
            }
        }

        const glm::vec3 localCenter = 0.5f * (localMin + localMax);
        const float localRadius = glm::length(localMax - localCenter);

        const float scaleToZeroStart = std::max(0.0f, batch.ScaleToZeroStart);
        const float cullDistance = std::max(0.0f, batch.CullDistance);
        const float ditherWidth = std::max(0.0f, batch.DitherTransitionWidth);
        const float naniteMaxDistance = Detail::ComputeFoliageNaniteMaxDistance(batch);
        const uint32_t metaFlags = kGPUFoliageMetaFlagActive |
            (batch.ShadowPolicy == RenderFoliageShadowPolicy::NearOnly ? kGPUFoliageMetaFlagShadowNearOnly : 0u);

        outInstances.reserve(outInstances.size() + batch.Instances->size());
        if (outFoliageMeta) {
            outFoliageMeta->reserve(outFoliageMeta->size() + batch.Instances->size());
        }
        for (size_t i = 0; i < batch.Instances->size(); ++i) {
            if (!GPUInstanceStream::IsInstancedMemberVisible(batch, i)) continue;
            const auto& pod = (*batch.Instances)[i];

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

            GPUInstanceData data{};
            PackMatrixColumns(worldM, data.WorldCol0, data.WorldCol1, data.WorldCol2, data.WorldCol3);
            PackMatrixColumns(worldM, data.PrevWorldCol0, data.PrevWorldCol1, data.PrevWorldCol2, data.PrevWorldCol3);
            data.WorldBoundsSphere = glm::vec4(worldCenter, localRadius * maxScale);
            const float wpoPad = (surf == SurfaceType::Cutout || batch.Material.UseMaterialGraph) ? 0.25f : 0.0f;
            data.LocalBoundsMinAndScale = glm::vec4(localMin, maxScale);
            data.LocalBoundsMaxAndPad = glm::vec4(localMax, wpoPad);
            data.IdentityAndGeneration = glm::uvec4(
                static_cast<uint32_t>(i),
                static_cast<uint32_t>(batch.BatchId & 0xFFFFFFFFull),
                static_cast<uint32_t>(pod.Seed),
                geomGen);
            if (outArenaHandle.Valid) {
                data.ArenaOffsets = glm::uvec4(
                    static_cast<uint32_t>(outArenaHandle.VertexByteOffset),
                    static_cast<uint32_t>(outArenaHandle.IndexByteOffset),
                    outArenaHandle.HasMeshlets ? static_cast<uint32_t>(outArenaHandle.MeshletDescByteOffset) : 0u,
                    static_cast<uint32_t>(outArenaHandle.LODRecordByteOffset));
                const bool hasDag = outArenaHandle.HierarchyByteSize > 0ull;
                data.ClusterAndReserved = glm::uvec4(
                    outArenaHandle.HasMeshlets ? outArenaHandle.MeshletCount : 0u,
                    hasDag ? static_cast<uint32_t>(outArenaHandle.HierarchyByteOffset) : 0u,
                    hasDag ? static_cast<uint32_t>(outArenaHandle.HierarchyByteSize) : 0u,
                    kDefaultGPUInstanceDecalReceiverMask);
            } else {
                data.ClusterAndReserved = glm::uvec4(0u, 0u, 0u, kDefaultGPUInstanceDecalReceiverMask);
            }
            data.MaterialAndFlags = glm::uvec4(
                static_cast<uint32_t>(batch.OwnerId & 0xFFFFFFFFull),
                PackLODSurfaceCull(lodCount, 0u, surf, cull),
                baseFlags,
                bucketKey);
            data.PrimaryGeometryAndMatGen = glm::uvec4(baseIndex, indexCount, baseVertex, matGen);
            outInstances.push_back(data);

            if (outFoliageMeta) {
                GPUFoliageInstanceMeta meta{};
                meta.ScaleToZeroStart = scaleToZeroStart;
                meta.CullDistance = cullDistance;
                meta.DitherTransitionWidth = ditherWidth;
                meta.PerInstanceRandom = ComputeSeedRandom01(pod.Seed);
                meta.GroundColorTintRGBA8 = pod.GroundColorTintRGBA8;
                meta.Seed = pod.Seed;
                meta.FoliageFlags = metaFlags;
                meta.NaniteMaxDistance = naniteMaxDistance;
                outFoliageMeta->push_back(meta);
            }
        }
    }

    bool UploadCullMeta(RHI::RHIBuffer& buffer, const InstanceCullMirror& mirror,
                        uint64_t syncedEpoch, uint64_t& bytes) {
        bytes = 0;
        return mirror.Upload(syncedEpoch, [&](size_t index, const GPUInstanceCullMeta* src, size_t count) {
            const uint64_t size = count * sizeof(*src);
            if (!buffer.UpdateData(src, size, index * sizeof(*src))) return false;
            bytes += size;
            return true;
        });
    }

    bool UploadDirtyRuns(RHI::RHIBuffer& buffer,
                         RHI::RHIBuffer* foliageMetaBuffer,
                         const std::vector<GPUInstanceData>& shadow,
                         const std::vector<GPUFoliageInstanceMeta>& shadowMeta,
                         const std::vector<uint64_t>& slotChangedEpoch,
                         uint64_t slotLastSyncedEpoch,
                         std::vector<uint32_t>& baseReservedTags,
                         std::vector<uint32_t>& cachedReservedTags,
                         std::vector<uint32_t>& cachedBucketKeys,
                         std::vector<uint32_t>& cachedBucketFlags,
                         uint64_t& outUploadedInstances,
                         uint64_t& outUploadedBytes,
                         uint32_t maxGap) {
        outUploadedInstances = 0ull;
        outUploadedBytes = 0ull;
        const size_t total = shadow.size();
        if (total == 0u) return true;

        baseReservedTags.resize(total);
        cachedReservedTags.resize(total);
        cachedBucketKeys.resize(total);
        cachedBucketFlags.resize(total);

        size_t i = 0u;
        while (i < total) {
            if (slotChangedEpoch[i] <= slotLastSyncedEpoch) {
                ++i;
                continue;
            }
            const size_t runStart = i;
            size_t runEnd = i + 1u;
            size_t j = runEnd;
            while (j < total && (j - runEnd) <= maxGap) {
                if (slotChangedEpoch[j] > slotLastSyncedEpoch) {
                    runEnd = j + 1u;
                }
                ++j;
            }

            const uint64_t runCount = static_cast<uint64_t>(runEnd - runStart);
            const uint64_t byteOffset = static_cast<uint64_t>(runStart) * sizeof(GPUInstanceData);
            const uint64_t byteSize = runCount * sizeof(GPUInstanceData);
            if (!buffer.UpdateData(&shadow[runStart], byteSize, byteOffset)) {
                return false;
            }
            if (foliageMetaBuffer && foliageMetaBuffer->IsValid() && runEnd <= shadowMeta.size()) {
                const uint64_t metaOffset = static_cast<uint64_t>(runStart) * sizeof(GPUFoliageInstanceMeta);
                const uint64_t metaSize = runCount * sizeof(GPUFoliageInstanceMeta);
                if (!foliageMetaBuffer->UpdateData(&shadowMeta[runStart], metaSize, metaOffset)) {
                    return false;
                }
            }
            for (size_t k = runStart; k < runEnd; ++k) {
                baseReservedTags[k] = shadow[k].MaterialAndFlags.x;
                cachedReservedTags[k] = shadow[k].MaterialAndFlags.x;
                cachedBucketKeys[k] = shadow[k].MaterialAndFlags.w;
                cachedBucketFlags[k] = shadow[k].MaterialAndFlags.z;
            }
            outUploadedInstances += runCount;
            outUploadedBytes += byteSize;
            i = runEnd;
        }
        return true;
    }

    bool PatchReservedTagsDelta(RHI::RHIBuffer& buffer,
                                uint32_t instanceCount,
                                const std::vector<uint32_t>& baseReservedTags,
                                std::vector<uint32_t>& cachedReservedTags,
                                std::span<const uint32_t> reservedTagsByInstance,
                                uint64_t& outMapCalls,
                                uint64_t& outUploadedBytes,
                                uint32_t maxGap) {
        const size_t count = reservedTagsByInstance.size();
        if (count == 0u || instanceCount == 0u) return true;
        if (count > instanceCount || cachedReservedTags.size() < instanceCount || baseReservedTags.size() < instanceCount) return false;

        auto computeDesired = [&](size_t idx) -> uint32_t {
            const uint32_t tag = reservedTagsByInstance[idx];
            return (tag != 0u) ? tag : baseReservedTags[idx];
        };
        auto isDirty = [&](size_t idx) -> bool {
            return computeDesired(idx) != cachedReservedTags[idx];
        };

        size_t i = 0u;
        while (i < count) {
            if (!isDirty(i)) {
                ++i;
                continue;
            }
            const size_t runStart = i;
            size_t runEnd = i + 1u;
            size_t j = runEnd;
            while (j < count && (j - runEnd) <= maxGap) {
                if (isDirty(j)) {
                    runEnd = j + 1u;
                }
                ++j;
            }

            const uint64_t byteOffset = static_cast<uint64_t>(runStart) * sizeof(GPUInstanceData);
            const uint64_t byteSize = static_cast<uint64_t>(runEnd - runStart) * sizeof(GPUInstanceData);
            auto* mapped = static_cast<GPUInstanceData*>(buffer.Map(byteOffset, byteSize));
            if (!mapped) return false;
            for (size_t k = runStart; k < runEnd; ++k) {
                const uint32_t desired = computeDesired(k);
                if (desired != cachedReservedTags[k]) {
                    mapped[k - runStart].MaterialAndFlags.x = desired;
                    cachedReservedTags[k] = desired;
                }
            }
            buffer.Unmap();
            ++outMapCalls;
            outUploadedBytes += byteSize;
            i = runEnd;
        }
        return true;
    }

    bool PatchMaterialBucketsDelta(RHI::RHIBuffer& buffer,
                                   uint32_t instanceCount,
                                   std::vector<uint32_t>& cachedBucketKeys,
                                   std::vector<uint32_t>& cachedBucketFlags,
                                   std::span<const GPUInstanceBucketPatch> patchesByInstance,
                                   uint64_t& outMapCalls,
                                   uint64_t& outUploadedBytes,
                                   uint32_t maxGap) {
        const size_t count = patchesByInstance.size();
        if (count == 0u || instanceCount == 0u) return true;
        if (count > instanceCount || cachedBucketKeys.size() < instanceCount || cachedBucketFlags.size() < instanceCount) {
            return false;
        }

        auto computePatchedFlags = [](uint32_t currentFlags, const GPUInstanceBucketPatch& patch) -> uint32_t {
            uint32_t nextFlags = currentFlags;
            if (patch.TwoSided != 0u) nextFlags |= kGPUInstanceFlagTwoSided;
            else nextFlags &= ~kGPUInstanceFlagTwoSided;
            if (patch.IsCutout != 0u) nextFlags |= kGPUInstanceFlagCutout;
            else nextFlags &= ~kGPUInstanceFlagCutout;
            if (patch.IsWPO != 0u) nextFlags |= kGPUInstanceFlagHasWPO;
            else nextFlags &= ~kGPUInstanceFlagHasWPO;
            return nextFlags;
        };

        auto isDirty = [&](size_t idx) -> bool {
            const auto& patch = patchesByInstance[idx];
            if (patch.Valid == 0u) return false;
            const uint32_t nextFlags = computePatchedFlags(cachedBucketFlags[idx], patch);
            return patch.BucketKey != cachedBucketKeys[idx] || nextFlags != cachedBucketFlags[idx];
        };

        size_t i = 0u;
        while (i < count) {
            if (!isDirty(i)) {
                ++i;
                continue;
            }
            const size_t runStart = i;
            size_t runEnd = i + 1u;
            size_t j = runEnd;
            while (j < count && (j - runEnd) <= maxGap) {
                if (isDirty(j)) {
                    runEnd = j + 1u;
                }
                ++j;
            }

            const uint64_t byteOffset = static_cast<uint64_t>(runStart) * sizeof(GPUInstanceData);
            const uint64_t byteSize = static_cast<uint64_t>(runEnd - runStart) * sizeof(GPUInstanceData);
            auto* mapped = static_cast<GPUInstanceData*>(buffer.Map(byteOffset, byteSize));
            if (!mapped) return false;
            for (size_t k = runStart; k < runEnd; ++k) {
                const auto& patch = patchesByInstance[k];
                if (patch.Valid == 0u) continue;
                const uint32_t nextFlags = computePatchedFlags(cachedBucketFlags[k], patch);
                if (patch.BucketKey != cachedBucketKeys[k] || nextFlags != cachedBucketFlags[k]) {
                    mapped[k - runStart].MaterialAndFlags.w = patch.BucketKey;
                    mapped[k - runStart].MaterialAndFlags.z = nextFlags;
                    cachedBucketKeys[k] = patch.BucketKey;
                    cachedBucketFlags[k] = nextFlags;
                }
            }
            buffer.Unmap();
            ++outMapCalls;
            outUploadedBytes += byteSize;
            i = runEnd;
        }
        return true;
    }

    bool PatchStreamingFlagsDelta(RHI::RHIBuffer& buffer,
                                  uint32_t instanceCount,
                                  std::vector<uint32_t>& cachedBucketFlags,
                                  std::span<const uint8_t> hasVPAGByInstance,
                                  uint64_t& outMapCalls,
                                  uint64_t& outUploadedBytes,
                                  uint32_t maxGap) {
        const size_t count = hasVPAGByInstance.size();
        if (count == 0u || instanceCount == 0u) return true;
        if (count > instanceCount || cachedBucketFlags.size() < instanceCount) {
            return false;
        }

        auto computeNext = [](uint32_t curFlags, uint8_t hasVPAG) -> uint32_t {
            return (hasVPAG != 0u)
                ? (curFlags | kGPUInstanceFlagHasVPAGStreaming)
                : (curFlags & ~kGPUInstanceFlagHasVPAGStreaming);
        };

        size_t i = 0u;
        while (i < count) {
            if (computeNext(cachedBucketFlags[i], hasVPAGByInstance[i]) == cachedBucketFlags[i]) {
                ++i;
                continue;
            }
            const size_t runStart = i;
            size_t runEnd = i + 1u;
            size_t j = runEnd;
            while (j < count && (j - runEnd) <= maxGap) {
                if (computeNext(cachedBucketFlags[j], hasVPAGByInstance[j]) != cachedBucketFlags[j]) {
                    runEnd = j + 1u;
                }
                ++j;
            }

            const uint64_t byteOffset = static_cast<uint64_t>(runStart) * sizeof(GPUInstanceData);
            const uint64_t byteSize = static_cast<uint64_t>(runEnd - runStart) * sizeof(GPUInstanceData);
            auto* mapped = static_cast<GPUInstanceData*>(buffer.Map(byteOffset, byteSize));
            if (!mapped) return false;
            for (size_t k = runStart; k < runEnd; ++k) {
                const uint32_t nextFlags = computeNext(cachedBucketFlags[k], hasVPAGByInstance[k]);
                if (nextFlags != cachedBucketFlags[k]) {
                    mapped[k - runStart].MaterialAndFlags.z = nextFlags;
                    cachedBucketFlags[k] = nextFlags;
                }
            }
            buffer.Unmap();
            ++outMapCalls;
            outUploadedBytes += byteSize;
            i = runEnd;
        }
        return true;
    }

} // namespace Kite::Detail
