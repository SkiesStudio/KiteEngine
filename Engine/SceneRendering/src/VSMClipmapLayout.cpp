#include <Kite/VirtualShadowMapManager.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>

namespace Kite {

    namespace {

        int32_t EuclideanMod(int32_t value, int32_t modulus) noexcept {
            const int32_t m = value % modulus;
            return (m < 0) ? (m + modulus) : m;
        }

        glm::vec3 SafeNormalize(const glm::vec3& v, const glm::vec3& fallback) noexcept {
            const float lenSq = glm::dot(v, v);
            if (!std::isfinite(lenSq) || lenSq <= 1e-10f) {
                return fallback;
            }
            return v * (1.0f / std::sqrt(lenSq));
        }

        float ProjectSphereDiameterPixels(const glm::vec3& worldCenter,
                                          float worldRadius,
                                          const PerspectiveCamera& camera,
                                          uint32_t viewportHeight) noexcept {
            const glm::vec3 delta = worldCenter - camera.GetPosition();
            const float dist = std::max(glm::length(delta), 0.1f);
            const float fovRad = glm::radians(std::clamp(camera.GetFOV(), 5.0f, 175.0f));
            const float tanHalfFov = std::max(std::tan(fovRad * 0.5f), 1e-3f);
            const float ndcDiameter = std::min(4.0f, (worldRadius * 2.0f) / (dist * tanHalfFov));
            return ndcDiameter * 0.5f * static_cast<float>(std::max(viewportHeight, 1u));
        }

        void FreeTileMapping(uint32_t entryIndex,
                             std::vector<uint32_t>& ioPageTable,
                             std::vector<VSMPhysicalTileMeta>& ioPhysicalTiles) noexcept {
            if (entryIndex >= ioPageTable.size()) return;
            const uint32_t entry = ioPageTable[entryIndex];
            if (VSMIsPageMapped(entry)) {
                const uint32_t tileIdx = VSMGetPhysicalPageIndex(entry);
                if (tileIdx < ioPhysicalTiles.size() &&
                    ioPhysicalTiles[tileIdx].Allocated &&
                    ioPhysicalTiles[tileIdx].BoundEntryIndex == entryIndex) {
                    ioPhysicalTiles[tileIdx] = {};
                }
            }
            ioPageTable[entryIndex] = 0u;
        }

    } // namespace

    glm::ivec2 WrapToroidalPageCoord(glm::ivec2 coord,
                                     glm::ivec2 toroidalOffset,
                                     uint32_t dim) noexcept {
        const int32_t safeDim = static_cast<int32_t>(std::max(dim, 1u));
        return glm::ivec2(
            EuclideanMod(coord.x + toroidalOffset.x, safeDim),
            EuclideanMod(coord.y + toroidalOffset.y, safeDim));
    }

    uint32_t SelectLocalLightPageTableDim(float screenProjectedPixels, uint32_t maxDim) noexcept {
        const uint32_t cappedMax = std::max(4u, std::min(maxDim, kVSMLocalMaxPageTableDim));
        uint32_t selected = 4u;
        if (screenProjectedPixels >= 512.0f) {
            selected = 32u;
        } else if (screenProjectedPixels >= 256.0f) {
            selected = 16u;
        } else if (screenProjectedPixels >= 128.0f) {
            selected = 8u;
        }
        return std::min(selected, cappedMax);
    }

    VSMLocalMipTier PageTableDimToLocalMipTier(uint32_t dim) noexcept {
        if (dim >= 32u) return VSMLocalMipTier::Tier4K;
        if (dim >= 16u) return VSMLocalMipTier::Tier2K;
        if (dim >= 8u) return VSMLocalMipTier::Tier1K;
        return VSMLocalMipTier::Tier512;
    }

    VSMClipmapLevelResult ComputeToroidalClipmapLevel(const glm::dvec3& cameraWorldPos,
                                                      const glm::vec3& lightDirection,
                                                      uint32_t levelIndex,
                                                      float clipmap0WorldExtent,
                                                      float depthRange,
                                                      const VSMClipmapPrevState& prev) noexcept {
        VSMClipmapLevelResult result{};
        const double safeExtent0 = static_cast<double>(std::max(clipmap0WorldExtent, 1.0f));
        const double safeDepthRange = static_cast<double>(std::max(depthRange, 32.0f));
        const double scale = static_cast<double>(1u << std::min(levelIndex, kVSMMaxDirectionalClipmaps));
        const double worldExtent = safeExtent0 * scale;
        const double halfExtent = worldExtent * 0.5;
        const double pageWorldSize = worldExtent / static_cast<double>(kVSMDirectionalPageTableDim);
        const double texelWorldSize = worldExtent / static_cast<double>(kVSMDirectionalVirtualDim);

        const glm::vec3 normLightDir = SafeNormalize(lightDirection, glm::vec3(0.45f, 1.0f, 0.65f));
        const glm::dvec3 lightD(normLightDir);
        const glm::dvec3 up = (std::abs(lightD.y) > 0.98) ? glm::dvec3(0.0, 0.0, 1.0) : glm::dvec3(0.0, 1.0, 0.0);
        const glm::dmat4 lightView = glm::lookAtRH(glm::dvec3(0.0), -lightD, up);

        const glm::dvec3 camLightSpace = glm::dvec3(lightView * glm::dvec4(cameraWorldPos, 1.0));
        const glm::ivec2 originPages(
            static_cast<int32_t>(std::floor(camLightSpace.x / pageWorldSize)),
            static_cast<int32_t>(std::floor(camLightSpace.y / pageWorldSize)));
        const int32_t originDepthPage = static_cast<int32_t>(std::floor(camLightSpace.z / pageWorldSize));

        const glm::dvec2 snappedXY = (glm::dvec2(originPages) + 0.5) * pageWorldSize;
        const double snappedZ = (static_cast<double>(originDepthPage) + 0.5) * pageWorldSize;
        const double halfDepth = safeDepthRange * 0.5;
        const double nearPlane = -snappedZ - halfDepth;
        const double farPlane = -snappedZ + halfDepth;

        const glm::dmat4 ortho = glm::orthoRH_ZO(
            snappedXY.x - halfExtent,
            snappedXY.x + halfExtent,
            snappedXY.y - halfExtent,
            snappedXY.y + halfExtent,
            nearPlane,
            farPlane);

        const bool dirChanged = !prev.Valid || (glm::dot(normLightDir, SafeNormalize(prev.LightDirection, normLightDir)) < 0.999999f);
        const glm::ivec2 rawDelta = prev.Valid ? (originPages - prev.OriginPages) : glm::ivec2(0);
        const bool jumpTooLarge = std::abs(rawDelta.x) >= static_cast<int32_t>(kVSMDirectionalPageTableDim) ||
                                  std::abs(rawDelta.y) >= static_cast<int32_t>(kVSMDirectionalPageTableDim);

        result.OriginPages = originPages;
        result.OriginDepthPage = originDepthPage;
        result.FullInvalidation = dirChanged || jumpTooLarge;
        result.DeltaPages = result.FullInvalidation ? glm::ivec2(0) : rawDelta;
        result.NewToroidalOffset = result.FullInvalidation
            ? glm::ivec2(0)
            : WrapToroidalPageCoord(rawDelta, prev.ToroidalOffset, kVSMDirectionalPageTableDim);

        const VSMPagePriorityTier prio = (levelIndex == 0u)
            ? VSMPagePriorityTier::DirectionalNear
            : VSMPagePriorityTier::DirectionalMidFar;
        uint32_t viewFlags = kVSMViewFlagActive |
                             ((static_cast<uint32_t>(prio) & 0x7u) << kVSMViewPriorityShift);
        if (result.FullInvalidation) {
            viewFlags |= kVSMViewFlagFullInvalidation;
        }

        result.ViewDesc.LightViewProjection = glm::mat4(ortho * lightView);
        result.ViewDesc.LightView = glm::mat4(lightView);
        result.ViewDesc.LightPositionOrDir = glm::vec4(normLightDir, static_cast<float>(worldExtent));
        result.ViewDesc.ToroidalPageOffset = glm::ivec4(result.NewToroidalOffset, 0, static_cast<int32_t>(levelIndex));
        result.ViewDesc.TableLayoutAndFlags = glm::uvec4(
            levelIndex * kVSMDirectionalPageTableDim * kVSMDirectionalPageTableDim,
            kVSMDirectionalPageTableDim,
            static_cast<uint32_t>(VSMViewType::DirectionalClipmap),
            viewFlags);
        result.ViewDesc.ProjectionParams = glm::vec4(
            static_cast<float>(texelWorldSize),
            static_cast<float>(nearPlane),
            static_cast<float>(farPlane),
            1.0f);
        return result;
    }

    uint32_t InvalidateToroidalExposedStrips(uint32_t baseOffset,
                                             uint32_t dim,
                                             glm::ivec2 prevToroidalOffset,
                                             glm::ivec2 deltaPages,
                                             std::vector<uint32_t>& ioPageTable,
                                             std::vector<VSMPhysicalTileMeta>& ioPhysicalTiles) noexcept {
        if (dim == 0u || (deltaPages.x == 0 && deltaPages.y == 0)) {
            return 0u;
        }
        const int32_t sDim = static_cast<int32_t>(dim);
        uint32_t invalidated = 0u;

        auto invalidateCoord = [&](int32_t x, int32_t y) {
            const glm::ivec2 physCoord = WrapToroidalPageCoord(glm::ivec2(x, y), prevToroidalOffset, dim);
            const uint32_t entryIdx = baseOffset + static_cast<uint32_t>(physCoord.y) * dim + static_cast<uint32_t>(physCoord.x);
            if (entryIdx < ioPageTable.size() && (ioPageTable[entryIdx] & (kVSMPageFlagMapped | kVSMPageFlagValid)) != 0u) {
                FreeTileMapping(entryIdx, ioPageTable, ioPhysicalTiles);
                ++invalidated;
            }
        };

        if (deltaPages.x > 0) {
            const int32_t count = std::min(deltaPages.x, sDim);
            for (int32_t x = sDim; x < sDim + count; ++x) {
                for (int32_t y = 0; y < sDim; ++y) {
                    invalidateCoord(x, y);
                }
            }
        } else if (deltaPages.x < 0) {
            const int32_t count = std::min(-deltaPages.x, sDim);
            for (int32_t x = -count; x < 0; ++x) {
                for (int32_t y = 0; y < sDim; ++y) {
                    invalidateCoord(x, y);
                }
            }
        }

        if (deltaPages.y > 0) {
            const int32_t count = std::min(deltaPages.y, sDim);
            for (int32_t y = sDim; y < sDim + count; ++y) {
                for (int32_t x = 0; x < sDim; ++x) {
                    invalidateCoord(x, y);
                }
            }
        } else if (deltaPages.y < 0) {
            const int32_t count = std::min(-deltaPages.y, sDim);
            for (int32_t y = -count; y < 0; ++y) {
                for (int32_t x = 0; x < sDim; ++x) {
                    invalidateCoord(x, y);
                }
            }
        }

        return invalidated;
    }

    void BuildLocalShadowViews(const RenderWorld& world,
                               const PerspectiveCamera& camera,
                               uint32_t viewportWidth,
                               uint32_t viewportHeight,
                               uint32_t directionalCount,
                               std::vector<VSMViewDesc>& ioViews,
                               VSMReceiverConstants& ioReceiverConstants,
                               std::vector<VSMPagePriorityTier>& ioViewPriorities) {
        (void)viewportWidth;
        for (auto& v : ioReceiverConstants.SpotLightViewIndex) v = glm::uvec4(kVSMInvalidPageIndex);
        for (auto& v : ioReceiverConstants.PointLightBaseViewIndex) v = glm::uvec4(kVSMInvalidPageIndex);

        uint32_t nextTableOffset = directionalCount * kVSMDirectionalPageTableDim * kVSMDirectionalPageTableDim;
        uint32_t localViewsAdded = 0u;

        auto pushLocalView = [&](const glm::vec3& pos,
                                 const glm::vec3& dir,
                                 const glm::vec3& upHint,
                                 float fovDeg,
                                 float nearClip,
                                 float farClip,
                                 float normalBiasScale,
                                 uint32_t pageTableDim,
                                 VSMViewType viewType,
                                 VSMPagePriorityTier prio,
                                 int32_t lightOrFaceIdx) -> uint32_t {
            const uint32_t entryCount = pageTableDim * pageTableDim;
            if (localViewsAdded >= kVSMMaxLocalViews ||
                ioViews.size() >= kVSMMaxTotalViews ||
                nextTableOffset + entryCount > kVSMPageTableMaxEntries) {
                return kVSMInvalidPageIndex;
            }

            const float clampedNear = std::max(nearClip, 0.02f);
            const float clampedFar = std::max(farClip, clampedNear + 0.25f);
            const glm::vec3 fwd = SafeNormalize(dir, glm::vec3(0.0f, -1.0f, 0.0f));
            glm::vec3 up = upHint;
            if (std::abs(glm::dot(fwd, SafeNormalize(up, glm::vec3(0.0f, 1.0f, 0.0f)))) > 0.98f) {
                up = std::abs(fwd.y) > 0.9f ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
            }
            const glm::mat4 lightView = glm::lookAtRH(pos, pos + fwd, up);
            const glm::mat4 lightProj = glm::perspectiveRH_ZO(glm::radians(std::clamp(fovDeg, 5.0f, 170.0f)), 1.0f, clampedNear, clampedFar);

            const uint32_t viewIdx = static_cast<uint32_t>(ioViews.size());
            VSMViewDesc desc{};
            desc.LightViewProjection = lightProj * lightView;
            desc.LightView = lightView;
            desc.LightPositionOrDir = glm::vec4(pos, clampedFar);
            desc.ToroidalPageOffset = glm::ivec4(0, 0, static_cast<int32_t>(PageTableDimToLocalMipTier(pageTableDim)), lightOrFaceIdx);
            desc.TableLayoutAndFlags = glm::uvec4(
                nextTableOffset,
                pageTableDim,
                static_cast<uint32_t>(viewType),
                kVSMViewFlagActive | ((static_cast<uint32_t>(prio) & 0x7u) << kVSMViewPriorityShift));
            const float texelWorld = (2.0f * clampedFar * std::tan(glm::radians(fovDeg) * 0.5f)) /
                                     static_cast<float>(pageTableDim * kVSMPageSizeTexels);
            desc.ProjectionParams = glm::vec4(texelWorld, clampedNear, clampedFar, normalBiasScale);

            ioViews.push_back(desc);
            ioViewPriorities.push_back(prio);
            nextTableOffset += entryCount;
            ++localViewsAdded;
            return viewIdx;
        };

        auto tierForPixels = [](float screenPx) -> VSMPagePriorityTier {
            if (screenPx >= 400.0f) return VSMPagePriorityTier::LocalHeroNear;
            if (screenPx >= 160.0f) return VSMPagePriorityTier::LocalMid;
            return VSMPagePriorityTier::LocalFar;
        };

        for (size_t i = 0; i < world.SpotLights.size() && localViewsAdded < kVSMMaxLocalViews; ++i) {
            const auto& spot = world.SpotLights[i];
            if (!spot.Shadows.CastShadows || spot.Range <= 0.1f) continue;

            const float screenPx = ProjectSphereDiameterPixels(spot.Position, spot.Range * 0.5f, camera, viewportHeight);
            const uint32_t dim = SelectLocalLightPageTableDim(screenPx);
            const float outerFov = std::clamp(spot.OuterAngle * 2.0f + 4.0f, 10.0f, 170.0f);
            const uint32_t viewIdx = pushLocalView(
                spot.Position,
                spot.Direction,
                glm::vec3(0.0f, 1.0f, 0.0f),
                outerFov,
                spot.Shadows.NearPlane,
                spot.Range,
                std::max(spot.Shadows.NormalBias, 0.001f),
                dim,
                VSMViewType::SpotLight,
                tierForPixels(screenPx),
                static_cast<int32_t>(i));
            if (viewIdx != kVSMInvalidPageIndex && i < 16u) {
                ioReceiverConstants.SpotLightViewIndex[i / 4u][i % 4u] = viewIdx;
            }
        }

        static constexpr std::array<glm::vec3, 6> kCubeDirs{
            glm::vec3( 1,  0,  0),
            glm::vec3(-1,  0,  0),
            glm::vec3( 0,  1,  0),
            glm::vec3( 0, -1,  0),
            glm::vec3( 0,  0,  1),
            glm::vec3( 0,  0, -1)
        };
        static constexpr std::array<glm::vec3, 6> kCubeUps{
            glm::vec3(0,  1,  0),
            glm::vec3(0,  1,  0),
            glm::vec3(0,  0,  1),
            glm::vec3(0,  0, -1),
            glm::vec3(0,  1,  0),
            glm::vec3(0,  1,  0)
        };

        for (size_t i = 0; i < world.PointLights.size() && (localViewsAdded + 6u) <= kVSMMaxLocalViews; ++i) {
            const auto& pt = world.PointLights[i];
            if (!pt.Shadows.CastShadows || pt.Radius <= 0.1f) continue;

            const float screenPx = ProjectSphereDiameterPixels(pt.Position, pt.Radius, camera, viewportHeight);
            const uint32_t dim = SelectLocalLightPageTableDim(screenPx, 16u);
            if (nextTableOffset + 6u * dim * dim > kVSMPageTableMaxEntries) {
                break;
            }
            const VSMPagePriorityTier prio = tierForPixels(screenPx);
            uint32_t baseViewIdx = kVSMInvalidPageIndex;
            for (uint32_t face = 0u; face < 6u; ++face) {
                const uint32_t vIdx = pushLocalView(
                    pt.Position,
                    kCubeDirs[face],
                    kCubeUps[face],
                    90.0f,
                    pt.Shadows.NearPlane,
                    pt.Radius,
                    std::max(pt.Shadows.NormalBias, 0.001f),
                    dim,
                    VSMViewType::PointLightFace,
                    prio,
                    static_cast<int32_t>(i * 6u + face));
                if (face == 0u) baseViewIdx = vIdx;
            }
            if (baseViewIdx != kVSMInvalidPageIndex && i < 16u) {
                ioReceiverConstants.PointLightBaseViewIndex[i / 4u][i % 4u] = baseViewIdx;
            }
        }
    }

    VSMPageAllocationStats AllocatePhysicalPagesPriorityTiered(
        uint32_t maxPhysicalPages,
        uint64_t currentFrame,
        std::span<const VSMViewDesc> views,
        std::span<const uint32_t> requestBits,
        std::vector<uint32_t>& ioPageTable,
        std::vector<VSMPhysicalTileMeta>& ioPhysicalTiles) {

        VSMPageAllocationStats stats{};
        const uint32_t tileCap = std::min<uint32_t>(maxPhysicalPages, static_cast<uint32_t>(ioPhysicalTiles.size()));

        struct RequestCandidate {
            uint32_t EntryIndex = 0u;
            uint32_t ViewIndex = 0u;
            VSMPagePriorityTier Priority = VSMPagePriorityTier::LocalFar;
            bool Pinned = false;
        };

        std::vector<RequestCandidate> unmapped;
        std::vector<bool> viewFullInvalidated(views.size(), false);
        for (size_t vi = 0; vi < views.size(); ++vi) {
            const uint32_t base = views[vi].TableLayoutAndFlags.x;
            const uint32_t dim = views[vi].TableLayoutAndFlags.y;
            const uint32_t flags = views[vi].TableLayoutAndFlags.w;
            if ((flags & kVSMViewFlagActive) == 0u) continue;
            const bool fullInv = (flags & kVSMViewFlagFullInvalidation) != 0u;
            viewFullInvalidated[vi] = fullInv;
            const VSMPagePriorityTier viewPrio = static_cast<VSMPagePriorityTier>(
                (flags & kVSMViewPriorityMask) >> kVSMViewPriorityShift);
            const bool isPinnedView = (flags & kVSMViewFlagPinnedFallback) != 0u;

            const uint32_t count = dim * dim;
            const uint32_t limit = std::min<uint32_t>(base + count, static_cast<uint32_t>(ioPageTable.size()));
            for (uint32_t idx = base; idx < limit; ++idx) {
                if (fullInv) {
                    FreeTileMapping(idx, ioPageTable, ioPhysicalTiles);
                }
                const bool requested = (idx < requestBits.size()) && ((requestBits[idx] & kVSMPageFlagRequested) != 0u);
                if (!requested) {
                    if (VSMIsPageMapped(ioPageTable[idx])) {
                        ioPageTable[idx] &= ~kVSMPageFlagRequested;
                    }
                    continue;
                }
                ++stats.RequestedPages;
                const uint32_t existing = ioPageTable[idx];
                if (VSMIsPageMapped(existing)) {
                    const uint32_t tileIdx = VSMGetPhysicalPageIndex(existing);
                    if (tileIdx < tileCap && ioPhysicalTiles[tileIdx].Allocated &&
                        ioPhysicalTiles[tileIdx].BoundEntryIndex == idx) {
                        ioPhysicalTiles[tileIdx].LastUsedFrame = currentFrame;
                        ioPhysicalTiles[tileIdx].Priority = viewPrio;
                        ioPhysicalTiles[tileIdx].Pinned = ioPhysicalTiles[tileIdx].Pinned || isPinnedView;
                        const bool wasValid = VSMIsPageValid(existing) && !VSMIsPageDirty(existing);
                        ioPageTable[idx] = VSMMakePageEntry(
                            tileIdx, true, requested, !wasValid, wasValid, ioPhysicalTiles[tileIdx].Pinned, viewPrio);
                        if (wasValid) ++stats.ReusedPages;
                        else ++stats.DirtyPages;
                        continue;
                    }
                }
                unmapped.push_back({ idx, static_cast<uint32_t>(vi), viewPrio, isPinnedView });
            }
        }

        std::sort(unmapped.begin(), unmapped.end(), [](const RequestCandidate& a, const RequestCandidate& b) {
            if (a.Pinned != b.Pinned) return a.Pinned > b.Pinned;
            if (a.Priority != b.Priority) return static_cast<uint32_t>(a.Priority) < static_cast<uint32_t>(b.Priority);
            if (a.ViewIndex != b.ViewIndex) return a.ViewIndex < b.ViewIndex;
            return a.EntryIndex < b.EntryIndex;
        });

        std::vector<uint32_t> freeTiles;
        freeTiles.reserve(tileCap);
        for (uint32_t t = 0u; t < tileCap; ++t) {
            if (!ioPhysicalTiles[t].Allocated) freeTiles.push_back(t);
        }

        for (const auto& req : unmapped) {
            uint32_t chosenTile = kVSMInvalidPageIndex;
            if (!freeTiles.empty()) {
                chosenTile = freeTiles.back();
                freeTiles.pop_back();
            } else {
                // Evict lowest priority (largest numeric tier) + oldest LastUsedFrame
                uint64_t worstScore = 0ull;
                uint32_t victimTile = kVSMInvalidPageIndex;
                for (uint32_t t = 0u; t < tileCap; ++t) {
                    const auto& meta = ioPhysicalTiles[t];
                    if (meta.Pinned || meta.LastUsedFrame >= currentFrame) continue;
                    const uint32_t metaPrio = static_cast<uint32_t>(meta.Priority);
                    const uint32_t reqPrio = static_cast<uint32_t>(req.Priority);
                    if (!req.Pinned && metaPrio < reqPrio) continue;
                    const uint64_t age = (currentFrame >= meta.LastUsedFrame) ? (currentFrame - meta.LastUsedFrame) : 0ull;
                    const uint64_t score = (static_cast<uint64_t>(metaPrio) << 40u) | std::min<uint64_t>(age, (1ull << 40u) - 1ull);
                    if (victimTile == kVSMInvalidPageIndex || score > worstScore) {
                        worstScore = score;
                        victimTile = t;
                    }
                }
                if (victimTile != kVSMInvalidPageIndex) {
                    FreeTileMapping(ioPhysicalTiles[victimTile].BoundEntryIndex, ioPageTable, ioPhysicalTiles);
                    chosenTile = victimTile;
                    ++stats.EvictedPages;
                }
            }

            if (chosenTile == kVSMInvalidPageIndex) {
                ++stats.OverflowPages;
                continue;
            }

            ioPhysicalTiles[chosenTile].BoundEntryIndex = req.EntryIndex;
            ioPhysicalTiles[chosenTile].LastUsedFrame = currentFrame;
            ioPhysicalTiles[chosenTile].Priority = req.Priority;
            ioPhysicalTiles[chosenTile].Pinned = req.Pinned;
            ioPhysicalTiles[chosenTile].Allocated = true;
            ioPageTable[req.EntryIndex] = VSMMakePageEntry(chosenTile, true, true, true, false, req.Pinned, req.Priority);
            ++stats.NewlyAllocatedPages;
            ++stats.DirtyPages;
        }

        uint32_t totalAllocated = 0u;
        for (uint32_t t = 0u; t < tileCap; ++t) {
            if (ioPhysicalTiles[t].Allocated) ++totalAllocated;
        }
        stats.AllocatedPages = totalAllocated;
        return stats;
    }

} // namespace Kite
