#pragma once
#include <glm/gtc/packing.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/ViewContext.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/Material.hpp>
#include <Kite/ResolvedSurface.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <bit>
#include <cmath>
#include <algorithm>
#include <limits>
#include <unordered_set>

namespace Kite {

    inline void FilterCaptureDecals(
            const std::vector<RenderDecalVolume>& sourceDecals,
            bool includeEditorOverlays,
            std::vector<RenderDecalVolume>& outDecals) {
            if (sourceDecals.empty()) {
                return;
            }
            outDecals.reserve(sourceDecals.size());
            for (const auto& decal : sourceDecals) {
                if (decal.EditorOnly && !includeEditorOverlays) {
                    continue;
                }
                outDecals.push_back(decal);
            }
        }

    inline void FilterCaptureSkins(
            const std::vector<RenderSkinInstance>& sourceSkins,
            const std::unordered_set<uint64_t>& excludedIds,
            UUID excludedStableUUID,
            bool includeOpaqueAndCutout,
            bool includeTransparent,
            std::vector<RenderSkinInstance>& outSkins) {
            const uint8_t allowedMask =
                (includeOpaqueAndCutout ? RenderSkinInstance::kSurfaceMaskOpaqueCutout : 0u) |
                (includeTransparent ? RenderSkinInstance::kSurfaceMaskTransparent : 0u);
            if (allowedMask == 0u || sourceSkins.empty()) {
                return;
            }
            outSkins.reserve(sourceSkins.size());
            for (const auto& skin : sourceSkins) {
                if (!skin.Visible) {
                    continue;
                }
                if (excludedStableUUID != UUID(0) && skin.StableUUID == excludedStableUUID) {
                    continue;
                }
                if (skin.EntityID != 0u && excludedIds.count(static_cast<uint64_t>(skin.EntityID)) > 0u) {
                    continue;
                }
                uint8_t presentMask = 0u;
                if (skin.SubmeshMaterials.empty()) {
                    presentMask = RenderSkinInstance::kSurfaceMaskOpaqueCutout;
                } else {
                    for (const auto& subMat : skin.SubmeshMaterials) {
                        const ResolvedSurface surface = MaterialResolver::Resolve(subMat);
                        const bool isTransp =
                            (surface.Surface == SurfaceType::Transparent || surface.Surface == SurfaceType::Additive);
                        presentMask |= isTransp
                            ? RenderSkinInstance::kSurfaceMaskTransparent
                            : RenderSkinInstance::kSurfaceMaskOpaqueCutout;
                    }
                }
                const uint8_t effectiveMask = static_cast<uint8_t>(skin.CaptureSurfaceMask & allowedMask & presentMask);
                if (effectiveMask == 0u) {
                    continue;
                }
                RenderSkinInstance filteredSkin = skin;
                filteredSkin.CaptureSurfaceMask = effectiveMask;
                outSkins.push_back(std::move(filteredSkin));
            }
        }
} // namespace Kite
