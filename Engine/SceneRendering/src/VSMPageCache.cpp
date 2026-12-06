#include <Kite/VSMPageCache.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_set>

namespace Kite {

    namespace {

        uint64_t HashMix64(uint64_t h, uint64_t v) noexcept {
            h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
            return h;
        }

        void TransformLocalAABBToWorld(const glm::vec3& localMin,
                                       const glm::vec3& localMax,
                                       const glm::mat4& transform,
                                       glm::vec3& outWorldMin,
                                       glm::vec3& outWorldMax) noexcept {
            glm::vec3 mn(std::numeric_limits<float>::max());
            glm::vec3 mx(-std::numeric_limits<float>::max());
            for (int c = 0; c < 8; ++c) {
                const glm::vec3 p(
                    (c & 1) ? localMax.x : localMin.x,
                    (c & 2) ? localMax.y : localMin.y,
                    (c & 4) ? localMax.z : localMin.z);
                const glm::vec4 wp = transform * glm::vec4(p, 1.0f);
                const glm::vec3 wp3(wp);
                mn = glm::min(mn, wp3);
                mx = glm::max(mx, wp3);
            }
            outWorldMin = mn;
            outWorldMax = mx;
        }

        bool AABBDiffers(const glm::vec3& aMin,
                         const glm::vec3& aMax,
                         const glm::vec3& bMin,
                         const glm::vec3& bMax) noexcept {
            constexpr float kEps = 1e-4f;
            return glm::any(glm::greaterThan(glm::abs(aMin - bMin), glm::vec3(kEps))) ||
                   glm::any(glm::greaterThan(glm::abs(aMax - bMax), glm::vec3(kEps)));
        }

        bool MatrixDiffers(const glm::mat4& a, const glm::mat4& b) noexcept {
            constexpr float kEps = 1e-5f;
            for (int col = 0; col < 4; ++col) {
                if (glm::any(glm::greaterThan(glm::abs(a[col] - b[col]), glm::vec4(kEps)))) {
                    return true;
                }
            }
            return false;
        }

        bool ProjectWorldAABBToViewPages(const glm::vec3& worldMin,
                                         const glm::vec3& worldMax,
                                         const VSMViewDesc& view,
                                         int32_t& outMinPX,
                                         int32_t& outMinPY,
                                         int32_t& outMaxPX,
                                         int32_t& outMaxPY) noexcept {
            const uint32_t dim = view.TableLayoutAndFlags.y;
            if (dim == 0u || (view.TableLayoutAndFlags.w & kVSMViewFlagActive) == 0u) {
                return false;
            }
            const bool isDirectional = (view.TableLayoutAndFlags.z == static_cast<uint32_t>(VSMViewType::DirectionalClipmap));
            if (!isDirectional) {
                const glm::vec3 center = 0.5f * (worldMin + worldMax);
                const float halfDiag = 0.5f * glm::length(worldMax - worldMin);
                const float maxRange = view.LightPositionOrDir.w;
                if (glm::length(center - glm::vec3(view.LightPositionOrDir)) > (maxRange + halfDiag)) {
                    return false;
                }
            }

            float minU = 1e9f, minV = 1e9f, maxU = -1e9f, maxV = -1e9f;
            bool anyInFront = false;
            bool anyBehindCamera = false;
            int validZCount = 0;

            for (int c = 0; c < 8; ++c) {
                const glm::vec3 p(
                    (c & 1) ? worldMax.x : worldMin.x,
                    (c & 2) ? worldMax.y : worldMin.y,
                    (c & 4) ? worldMax.z : worldMin.z);
                const glm::vec4 clip = view.LightViewProjection * glm::vec4(p, 1.0f);
                if (clip.w <= 1e-5f) {
                    anyBehindCamera = true;
                    continue;
                }
                anyInFront = true;
                const glm::vec3 ndc = glm::vec3(clip) / clip.w;
                if (ndc.z >= -0.25f && ndc.z <= 1.25f) {
                    ++validZCount;
                }
                const float u = ndc.x * 0.5f + 0.5f;
                const float v = 0.5f - ndc.y * 0.5f;
                minU = std::min(minU, u);
                minV = std::min(minV, v);
                maxU = std::max(maxU, u);
                maxV = std::max(maxV, v);
            }

            if (!anyInFront) {
                return false;
            }
            if (anyBehindCamera) {
                // Perspective frustum crosses near plane: conservatively cover the active local page table.
                outMinPX = 0;
                outMinPY = 0;
                outMaxPX = static_cast<int32_t>(dim) - 1;
                outMaxPY = static_cast<int32_t>(dim) - 1;
                return true;
            }
            if (validZCount == 0 || maxU < 0.0f || minU > 1.0f || maxV < 0.0f || minV > 1.0f) {
                return false;
            }

            const float fDim = static_cast<float>(dim);
            const int32_t iDim = static_cast<int32_t>(dim);
            outMinPX = std::clamp(static_cast<int32_t>(std::floor(minU * fDim)), 0, iDim - 1);
            outMinPY = std::clamp(static_cast<int32_t>(std::floor(minV * fDim)), 0, iDim - 1);
            outMaxPX = std::clamp(static_cast<int32_t>(std::floor(maxU * fDim)), 0, iDim - 1);
            outMaxPY = std::clamp(static_cast<int32_t>(std::floor(maxV * fDim)), 0, iDim - 1);
            return outMinPX <= outMaxPX && outMinPY <= outMaxPY;
        }

        uint32_t ResolveEntryIndex(const VSMViewDesc& view, int32_t linearX, int32_t linearY) noexcept {
            const uint32_t dim = view.TableLayoutAndFlags.y;
            const uint32_t base = view.TableLayoutAndFlags.x;
            const bool isDir = (view.TableLayoutAndFlags.z == static_cast<uint32_t>(VSMViewType::DirectionalClipmap));
            if (isDir) {
                const glm::ivec2 wrapped = WrapToroidalPageCoord(
                    glm::ivec2(linearX, linearY),
                    glm::ivec2(view.ToroidalPageOffset.x, view.ToroidalPageOffset.y),
                    dim);
                return base + static_cast<uint32_t>(wrapped.y) * dim + static_cast<uint32_t>(wrapped.x);
            }
            return base + static_cast<uint32_t>(linearY) * dim + static_cast<uint32_t>(linearX);
        }

    } // namespace

    void VSMPageCache::Reset() {
        m_PrevShadowCasterBounds.clear();
        m_DeformedBoundsByKey.clear();
        m_PendingVPAGUpgrades.clear();
        m_PrevLightSignatures.clear();
        m_LastViewOriginD = glm::dvec3(0.0);
        m_HasLastViewOrigin = false;
    }

    void VSMPageCache::SetDeformedCasterBounds(uint64_t casterKey,
                                               const glm::vec3& worldMin,
                                               const glm::vec3& worldMax) {
        m_DeformedBoundsByKey[casterKey] = { worldMin, worldMax };
    }

    void VSMPageCache::ClearDeformedCasterBounds() {
        m_DeformedBoundsByKey.clear();
    }

    void VSMPageCache::QueueVPAGUpgradeInvalidation(const glm::vec3& worldMin, const glm::vec3& worldMax) {
        m_PendingVPAGUpgrades.push_back({ worldMin, worldMax });
    }

    uint64_t VSMPageCache::MakeMeshCasterKey(const RenderMeshInstance& mesh, size_t fallbackIndex) noexcept {
        const uint64_t stableVal = static_cast<uint64_t>(mesh.StableUUID);
        const uint64_t base = (stableVal != 0ull)
            ? stableVal
            : (0x8000000000000000ull | static_cast<uint64_t>(mesh.EntityID != 0u ? mesh.EntityID : static_cast<uint32_t>(fallbackIndex + 1u)));
        return base ^ 0x1111000011110000ull;
    }

    uint64_t VSMPageCache::MakeSkinCasterKey(const RenderSkinInstance& skin, size_t fallbackIndex) noexcept {
        const uint64_t stableVal = static_cast<uint64_t>(skin.StableUUID);
        const uint64_t base = (stableVal != 0ull)
            ? stableVal
            : (0x8000000000000000ull | static_cast<uint64_t>(skin.EntityID != 0u ? skin.EntityID : static_cast<uint32_t>(fallbackIndex + 1u)));
        return base ^ 0x2222000022220000ull;
    }

    uint64_t VSMPageCache::MakeBatchCasterKey(const RenderInstancedBatch& batch, size_t fallbackIndex) noexcept {
        const uint64_t id = (batch.BatchId != 0ull) ? batch.BatchId : static_cast<uint64_t>(fallbackIndex + 1u);
        return HashMix64(batch.OwnerId ^ 0x3333000033330000ull, id);
    }

    bool VSMPageCache::ComputeMeshWorldAABB(const RenderWorld& world,
                                            const RenderMeshInstance& mesh,
                                            glm::vec3& outMin,
                                            glm::vec3& outMax,
                                            uint64_t& outGeoFingerprint) noexcept {
        glm::vec3 localMin(-0.5f);
        glm::vec3 localMax(0.5f);
        uint64_t fp = 0x517cc1b727220a95ull;
        const auto* meshRec = world.FindMeshRecord(mesh);
        if (meshRec) {
            if (meshRec->NativeView && meshRec->NativeView->IsValid()) {
                localMin = meshRec->NativeView->GetBoundingMin();
                localMax = meshRec->NativeView->GetBoundingMax();
                fp = HashMix64(fp, meshRec->NativeView->GetGeometryGeneration());
            } else if (meshRec->NativeMesh && meshRec->NativeMesh->IsValid()) {
                localMin = meshRec->NativeMesh->GetBoundingMin();
                localMax = meshRec->NativeMesh->GetBoundingMax();
                fp = HashMix64(fp, reinterpret_cast<uintptr_t>(meshRec->NativeMesh.get()));
            } else {
                fp = HashMix64(fp, meshRec->MeshSourceUUID);
                if (meshRec->BuiltinId.has_value()) {
                    fp = HashMix64(fp, static_cast<uint64_t>(*meshRec->BuiltinId) + 1ull);
                }
            }
            fp = HashMix64(fp, static_cast<uint64_t>(meshRec->MeshSourceUUID));
        }

        TransformLocalAABBToWorld(localMin, localMax, mesh.WorldTransform, outMin, outMax);
        const float wpoPad = std::max(0.0f, mesh.MaxWPOExtent);
        if (wpoPad > 0.0f) {
            outMin -= glm::vec3(wpoPad);
            outMax += glm::vec3(wpoPad);
        }
        outGeoFingerprint = fp;
        return true;
    }

    uint32_t VSMPageCache::InvalidateWorldAABB(const glm::vec3& worldMin,
                                               const glm::vec3& worldMax,
                                               std::span<const VSMViewDesc> views,
                                               std::vector<uint32_t>& ioPageTable) noexcept {
        uint32_t invalidated = 0u;
        for (const auto& view : views) {
            int32_t minPX = 0, minPY = 0, maxPX = -1, maxPY = -1;
            if (!ProjectWorldAABBToViewPages(worldMin, worldMax, view, minPX, minPY, maxPX, maxPY)) {
                continue;
            }
            for (int32_t py = minPY; py <= maxPY; ++py) {
                for (int32_t px = minPX; px <= maxPX; ++px) {
                    const uint32_t entryIdx = ResolveEntryIndex(view, px, py);
                    if (entryIdx >= ioPageTable.size()) {
                        continue;
                    }
                    const uint32_t entry = ioPageTable[entryIdx];
                    if (VSMIsPageMapped(entry) && !VSMIsPageDirty(entry)) {
                        ioPageTable[entryIdx] = (entry | kVSMPageFlagDirty) & ~kVSMPageFlagValid;
                        ++invalidated;
                    }
                }
            }
        }
        return invalidated;
    }

    uint32_t VSMPageCache::InvalidateViewPages(uint32_t viewIndex,
                                               const VSMViewDesc& view,
                                               std::vector<uint32_t>& ioPageTable) noexcept {
        (void)viewIndex;
        const uint32_t base = view.TableLayoutAndFlags.x;
        const uint32_t dim = view.TableLayoutAndFlags.y;
        const uint32_t limit = std::min<uint32_t>(base + dim * dim, static_cast<uint32_t>(ioPageTable.size()));
        uint32_t invalidated = 0u;
        for (uint32_t idx = base; idx < limit; ++idx) {
            const uint32_t entry = ioPageTable[idx];
            if (VSMIsPageMapped(entry) && !VSMIsPageDirty(entry)) {
                ioPageTable[idx] = (entry | kVSMPageFlagDirty) & ~kVSMPageFlagValid;
                ++invalidated;
            }
        }
        return invalidated;
    }

    uint32_t VSMPageCache::MarkWorldAABBRequests(const glm::vec3& worldMin,
                                                 const glm::vec3& worldMax,
                                                 std::span<const VSMViewDesc> views,
                                                 std::vector<uint32_t>& ioRequestBits,
                                                 int32_t maxSpanPerAxis) noexcept {
        uint32_t marked = 0u;
        for (const auto& view : views) {
            int32_t minPX = 0, minPY = 0, maxPX = -1, maxPY = -1;
            if (!ProjectWorldAABBToViewPages(worldMin, worldMax, view, minPX, minPY, maxPX, maxPY)) {
                continue;
            }
            if (maxSpanPerAxis > 0) {
                const int32_t iDim = static_cast<int32_t>(std::max(view.TableLayoutAndFlags.y, 1u));
                const int32_t spanX = maxPX - minPX + 1;
                const int32_t spanY = maxPY - minPY + 1;
                if (spanX > maxSpanPerAxis) {
                    const int32_t midX = (minPX + maxPX) / 2;
                    minPX = std::max(0, midX - maxSpanPerAxis / 2);
                    maxPX = std::min(iDim - 1, minPX + maxSpanPerAxis - 1);
                }
                if (spanY > maxSpanPerAxis) {
                    const int32_t midY = (minPY + maxPY) / 2;
                    minPY = std::max(0, midY - maxSpanPerAxis / 2);
                    maxPY = std::min(iDim - 1, minPY + maxSpanPerAxis - 1);
                }
            }
            for (int32_t py = minPY; py <= maxPY; ++py) {
                for (int32_t px = minPX; px <= maxPX; ++px) {
                    const uint32_t entryIdx = ResolveEntryIndex(view, px, py);
                    if (entryIdx < ioRequestBits.size() && (ioRequestBits[entryIdx] & kVSMPageFlagRequested) == 0u) {
                        ioRequestBits[entryIdx] |= kVSMPageFlagRequested;
                        ++marked;
                    }
                }
            }
        }
        return marked;
    }

    VSMInvalidationSummary VSMPageCache::DiffAndInvalidate(const RenderWorld& world,
                                                             std::span<const VSMViewDesc> views,
                                                             std::vector<uint32_t>& ioPageTable) {
        VSMInvalidationSummary summary{};

        const glm::dvec3 currOriginD = world.HasViewOrigin ? world.ViewOriginD : glm::dvec3(0.0);
        const bool originShifted = m_HasLastViewOrigin && (m_LastViewOriginD != currOriginD);
        if (originShifted) {
            const glm::vec3 shiftToNewOrigin = glm::vec3(m_LastViewOriginD - currOriginD);
            for (auto& [key, cached] : m_PrevShadowCasterBounds) {
                (void)key;
                cached.WorldMin += shiftToNewOrigin;
                cached.WorldMax += shiftToNewOrigin;
            }
        }

        // 0. Check local / full light view changes relative to previous frame.
        const size_t prevCount = m_PrevLightSignatures.size();
        for (size_t vi = 0u; vi < views.size(); ++vi) {
            const auto& v = views[vi];
            const bool isLocal = (v.TableLayoutAndFlags.z != static_cast<uint32_t>(VSMViewType::DirectionalClipmap));
            const bool fullInvFlag = (v.TableLayoutAndFlags.w & kVSMViewFlagFullInvalidation) != 0u;
            bool viewMovedOrReindexed = fullInvFlag;
            if (isLocal) {
                if (vi >= prevCount) {
                    viewMovedOrReindexed = true;
                } else {
                    const auto& prev = m_PrevLightSignatures[vi];
                    const glm::mat4 prevLVP = originShifted
                        ? LWCContract::RebaseViewProjectionForOriginShift(
                              prev.LightViewProjection, m_LastViewOriginD, currOriginD)
                        : prev.LightViewProjection;
                    if (prev.Type != static_cast<VSMViewType>(v.TableLayoutAndFlags.z) ||
                        prev.TableDim != v.TableLayoutAndFlags.y ||
                        prev.TableOffset != v.TableLayoutAndFlags.x ||
                        MatrixDiffers(prevLVP, v.LightViewProjection)) {
                        viewMovedOrReindexed = true;
                    }
                }
            }
            if (viewMovedOrReindexed) {
                summary.InvalidatedPages += InvalidateViewPages(static_cast<uint32_t>(vi), v, ioPageTable);
                ++summary.LightViewInvalidations;
            }
        }
        m_PrevLightSignatures.resize(views.size());
        for (size_t vi = 0u; vi < views.size(); ++vi) {
            m_PrevLightSignatures[vi] = {
                views[vi].LightViewProjection,
                views[vi].TableLayoutAndFlags.y,
                views[vi].TableLayoutAndFlags.x,
                static_cast<VSMViewType>(views[vi].TableLayoutAndFlags.z)
            };
        }

        std::unordered_map<uint64_t, VSMTrackedCasterBounds> currentCasters;
        currentCasters.reserve(world.Meshes.size() + world.Skins.size() + world.InstancedBatches.size());

        auto recordAndDiffCaster = [&](uint64_t key,
                                       const VSMTrackedCasterBounds& curr,
                                       const glm::mat4* prevWorldPtr,
                                       const glm::mat4* currWorldPtr,
                                       bool hasMotionHist) {
            currentCasters.emplace(key, curr);
            const auto prevIt = m_PrevShadowCasterBounds.find(key);
            if (prevIt == m_PrevShadowCasterBounds.end()) {
                if (curr.CastsShadows && curr.Visible) {
                    summary.InvalidatedPages += InvalidateWorldAABB(curr.WorldMin, curr.WorldMax, views, ioPageTable);
                    ++summary.SpawnedCasters;
                }
                return;
            }

            const auto& prev = prevIt->second;
            const bool activeCurr = curr.CastsShadows && curr.Visible;
            const bool activePrev = prev.CastsShadows && prev.Visible;

            if (activeCurr != activePrev) {
                summary.InvalidatedPages += InvalidateWorldAABB(prev.WorldMin, prev.WorldMax, views, ioPageTable);
                summary.InvalidatedPages += InvalidateWorldAABB(curr.WorldMin, curr.WorldMax, views, ioPageTable);
                ++summary.ToggledCasters;
                return;
            }
            if (!activeCurr) {
                return;
            }

            const bool boundsChanged = AABBDiffers(prev.WorldMin, prev.WorldMax, curr.WorldMin, curr.WorldMax);
            const bool motionChanged = hasMotionHist && prevWorldPtr && currWorldPtr && MatrixDiffers(*prevWorldPtr, *currWorldPtr);
            const bool geoChanged = (prev.GeometryFingerprint != curr.GeometryFingerprint);
            const bool dynamicForce = curr.IsDynamic || (curr.MaxWPOExtent > 0.0f);

            if (boundsChanged || motionChanged || geoChanged || dynamicForce) {
                summary.InvalidatedPages += InvalidateWorldAABB(prev.WorldMin, prev.WorldMax, views, ioPageTable);
                summary.InvalidatedPages += InvalidateWorldAABB(curr.WorldMin, curr.WorldMax, views, ioPageTable);
                if (geoChanged) {
                    ++summary.SwappedCasters;
                } else {
                    ++summary.MovedOrResizedCasters;
                }
            }
        };

        // 1. Static / WPO / Dynamic MeshInstances (diffed every frame in BOTH Edit Mode & Play Mode)
        for (size_t i = 0u; i < world.Meshes.size(); ++i) {
            const auto& mesh = world.Meshes[i];
            VSMTrackedCasterBounds bounds{};
            ComputeMeshWorldAABB(world, mesh, bounds.WorldMin, bounds.WorldMax, bounds.GeometryFingerprint);
            bounds.MaxWPOExtent = std::max(0.0f, mesh.MaxWPOExtent);
            bounds.CastsShadows = mesh.CastsShadows;
            bounds.Visible = true;
            bounds.IsDynamic = (bounds.MaxWPOExtent > 0.0f);
            recordAndDiffCaster(
                MakeMeshCasterKey(mesh, i),
                bounds,
                &mesh.PrevWorldTransform,
                &mesh.WorldTransform,
                mesh.HasMotionHistory);
        }

        // 2. Skeletal Rigs (both Forward space6 rigs & Compute-Deformed Nanite rigs)
        for (size_t i = 0u; i < world.Skins.size(); ++i) {
            const auto& skin = world.Skins[i];
            const uint64_t key = MakeSkinCasterKey(skin, i);
            VSMTrackedCasterBounds bounds{};
            if (const auto defIt = m_DeformedBoundsByKey.find(key); defIt != m_DeformedBoundsByKey.end()) {
                bounds.WorldMin = defIt->second.Min;
                bounds.WorldMax = defIt->second.Max;
            } else if (skin.HasValidBounds) {
                bounds.WorldMin = skin.WorldBoundsMin;
                bounds.WorldMax = skin.WorldBoundsMax;
            } else if (skin.NativeView && skin.NativeView->IsValid()) {
                TransformLocalAABBToWorld(
                    skin.NativeView->GetBoundingMin(),
                    skin.NativeView->GetBoundingMax(),
                    skin.WorldTransform,
                    bounds.WorldMin,
                    bounds.WorldMax);
            } else {
                TransformLocalAABBToWorld(
                    glm::vec3(-1.0f), glm::vec3(1.0f), skin.WorldTransform, bounds.WorldMin, bounds.WorldMax);
            }
            const float wpoPad = std::max(0.0f, skin.MaxWPOExtent);
            if (wpoPad > 0.0f) {
                bounds.WorldMin -= glm::vec3(wpoPad);
                bounds.WorldMax += glm::vec3(wpoPad);
            }
            bounds.MaxWPOExtent = wpoPad;
            bounds.CastsShadows = skin.CastsShadows;
            bounds.Visible = skin.Visible;
            bounds.GeometryFingerprint = HashMix64(
                static_cast<uint64_t>(skin.SelectedLOD),
                static_cast<uint64_t>(skin.ContinuityEpoch) ^ (static_cast<uint64_t>(skin.InstanceGeneration) << 32u));
            if (skin.NativeView && skin.NativeView->IsValid()) {
                bounds.GeometryFingerprint = HashMix64(bounds.GeometryFingerprint, skin.NativeView->GetVertexHandle().Generation);
            }
            // Animated skeletal rigs invalidate overlapping tiles cleanly whenever pose/transform updates.
            bounds.IsDynamic = !skin.CurrPalette.empty() || skin.HasMotionHistory || (bounds.MaxWPOExtent > 0.0f);
            recordAndDiffCaster(
                key,
                bounds,
                &skin.PrevWorldTransform,
                &skin.WorldTransform,
                skin.HasMotionHistory);
        }

        // 3. Instanced Batches (M35 Foliage etc.)
        for (size_t i = 0u; i < world.InstancedBatches.size(); ++i) {
            const auto& batch = world.InstancedBatches[i];
            if (batch.ShadowPolicy == RenderFoliageShadowPolicy::None) {
                continue;
            }
            VSMTrackedCasterBounds bounds{};
            bounds.WorldMin = batch.BoundsMin;
            bounds.WorldMax = batch.BoundsMax;
            bounds.CastsShadows = true;
            bounds.Visible = batch.Visible;
            bounds.GeometryFingerprint = batch.ContentRevision;
            bounds.IsDynamic = false;
            recordAndDiffCaster(MakeBatchCasterKey(batch, i), bounds, nullptr, nullptr, false);
        }

        // 4. Deleted / Removed casters
        for (const auto& [key, prev] : m_PrevShadowCasterBounds) {
            if (currentCasters.find(key) == currentCasters.end()) {
                if (prev.CastsShadows && prev.Visible) {
                    summary.InvalidatedPages += InvalidateWorldAABB(prev.WorldMin, prev.WorldMax, views, ioPageTable);
                    ++summary.DeletedCasters;
                }
            }
        }

        m_PrevShadowCasterBounds = std::move(currentCasters);

        // 5. Pending VPAG stream upgrades
        for (const auto& aabb : m_PendingVPAGUpgrades) {
            summary.InvalidatedPages += InvalidateWorldAABB(aabb.Min, aabb.Max, views, ioPageTable);
            ++summary.VPAGUpgradesApplied;
        }
        m_PendingVPAGUpgrades.clear();

        // Count total dirty mapped entries across active views
        for (const auto& view : views) {
            const uint32_t base = view.TableLayoutAndFlags.x;
            const uint32_t dim = view.TableLayoutAndFlags.y;
            const uint32_t limit = std::min<uint32_t>(base + dim * dim, static_cast<uint32_t>(ioPageTable.size()));
            for (uint32_t idx = base; idx < limit; ++idx) {
                const uint32_t entry = ioPageTable[idx];
                if (VSMIsPageMapped(entry) && VSMIsPageDirty(entry)) {
                    ++summary.DirtyPagesTotal;
                }
            }
        }
        m_LastViewOriginD = currOriginD;
        m_HasLastViewOrigin = true;
        return summary;
    }

    void VSMPageCache::BuildBootstrapPageRequests(const RenderWorld& world,
                                                  std::span<const VSMViewDesc> views,
                                                  std::span<const uint32_t> existingPageTable,
                                                  std::vector<uint32_t>& ioRequestBits) {
        if (ioRequestBits.size() < kVSMPageTableMaxEntries) {
            ioRequestBits.assign(kVSMPageTableMaxEntries, 0u);
        }
        (void)existingPageTable;

        for (size_t i = 0u; i < world.Meshes.size(); ++i) {
            const auto& mesh = world.Meshes[i];
            if (!mesh.CastsShadows) continue;
            glm::vec3 wMin(0.0f), wMax(0.0f);
            uint64_t unusedFp = 0ull;
            ComputeMeshWorldAABB(world, mesh, wMin, wMax, unusedFp);
            MarkWorldAABBRequests(wMin, wMax, views, ioRequestBits, 12);
        }
        for (const auto& skin : world.Skins) {
            if (!skin.Visible || !skin.CastsShadows) continue;
            glm::vec3 wMin(0.0f), wMax(0.0f);
            if (skin.HasValidBounds) {
                wMin = skin.WorldBoundsMin;
                wMax = skin.WorldBoundsMax;
            } else if (skin.NativeView && skin.NativeView->IsValid()) {
                TransformLocalAABBToWorld(
                    skin.NativeView->GetBoundingMin(), skin.NativeView->GetBoundingMax(), skin.WorldTransform, wMin, wMax);
            } else {
                TransformLocalAABBToWorld(glm::vec3(-1.0f), glm::vec3(1.0f), skin.WorldTransform, wMin, wMax);
            }
            MarkWorldAABBRequests(wMin, wMax, views, ioRequestBits, 12);
        }
    }

    void VSMPageCache::CollectDirtyPhysicalTiles(std::span<const VSMViewDesc> views,
                                                 std::span<const uint32_t> pageTable,
                                                 std::vector<uint32_t>& outTileIndices) {
        outTileIndices.clear();
        std::unordered_set<uint32_t> seen;
        for (const auto& view : views) {
            if ((view.TableLayoutAndFlags.w & kVSMViewFlagActive) == 0u) {
                continue;
            }
            const uint32_t base = view.TableLayoutAndFlags.x;
            const uint32_t dim = view.TableLayoutAndFlags.y;
            const uint32_t limit = std::min<uint32_t>(base + dim * dim, static_cast<uint32_t>(pageTable.size()));
            for (uint32_t idx = base; idx < limit; ++idx) {
                const uint32_t entry = pageTable[idx];
                if (VSMIsPageMapped(entry) && VSMIsPageDirty(entry)) {
                    const uint32_t tileIdx = VSMGetPhysicalPageIndex(entry);
                    if (seen.insert(tileIdx).second) {
                        outTileIndices.push_back(tileIdx);
                    }
                }
            }
        }
    }

    uint32_t VSMPageCache::MarkDirtyPagesRasterized(std::span<const VSMViewDesc> views,
                                                    std::vector<uint32_t>& ioPageTable) noexcept {
        uint32_t transitioned = 0u;
        for (const auto& view : views) {
            const uint32_t base = view.TableLayoutAndFlags.x;
            const uint32_t dim = view.TableLayoutAndFlags.y;
            const uint32_t limit = std::min<uint32_t>(base + dim * dim, static_cast<uint32_t>(ioPageTable.size()));
            for (uint32_t idx = base; idx < limit; ++idx) {
                const uint32_t entry = ioPageTable[idx];
                if (VSMIsPageMapped(entry) && VSMIsPageDirty(entry)) {
                    ioPageTable[idx] = (entry & ~kVSMPageFlagDirty) | kVSMPageFlagValid;
                    ++transitioned;
                }
            }
        }
        return transitioned;
    }

} // namespace Kite

