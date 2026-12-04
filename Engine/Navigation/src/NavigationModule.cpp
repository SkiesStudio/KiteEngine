#include <Kite/Navigation/NavigationModule.hpp>
#include <Kite/Navigation/NavTypes.hpp>

#include <DetourNavMesh.h>
#include <Recast.h>

#include <cmath>

namespace Kite::Navigation {

    static_assert(sizeof(dtPolyRef) == 8, "Kite::Navigation requires 64-bit dtPolyRef (DT_POLYREF64=1)");
    static_assert(sizeof(dtTileRef) == 8, "Kite::Navigation requires 64-bit dtTileRef (DT_POLYREF64=1)");

    const char* GetNavigationRecastVersionTag() noexcept {
        return "recastnavigation-v1.6.0-polyref64";
    }

    uint32_t GetNavigationPolyRefBits() noexcept {
        return static_cast<uint32_t>(sizeof(dtPolyRef) * 8u);
    }

    bool NavAgentProfile::Validate(std::string* outError) const {
        auto fail = [outError](const char* msg) {
            if (outError) {
                *outError = msg;
            }
            return false;
        };

        if (!(Radius > 0.0f) || !std::isfinite(Radius)) {
            return fail("NavAgentProfile::Radius must be finite and > 0");
        }
        if (!(Height > 0.0f) || !std::isfinite(Height)) {
            return fail("NavAgentProfile::Height must be finite and > 0");
        }
        if (MaxClimb < 0.0f || !std::isfinite(MaxClimb)) {
            return fail("NavAgentProfile::MaxClimb must be finite and >= 0");
        }
        if (MaxSlopeDeg < 0.0f || MaxSlopeDeg >= 90.0f || !std::isfinite(MaxSlopeDeg)) {
            return fail("NavAgentProfile::MaxSlopeDeg must be in [0, 90)");
        }
        if (!(CellSize > 0.0f) || !std::isfinite(CellSize)) {
            return fail("NavAgentProfile::CellSize must be finite and > 0");
        }
        if (!(CellHeight > 0.0f) || !std::isfinite(CellHeight)) {
            return fail("NavAgentProfile::CellHeight must be finite and > 0");
        }
        // dtTileCacheLayerHeader stores width/height as unsigned char (max 255).
        if (TileSizeVoxels < 16 || TileSizeVoxels > 255) {
            return fail("NavAgentProfile::TileSizeVoxels must be in [16, 255]");
        }
        if (MaxTiles == 0) {
            return fail("NavAgentProfile::MaxTiles must be >= 1");
        }
        if (MaxPolysPerTile == 0) {
            return fail("NavAgentProfile::MaxPolysPerTile must be >= 1");
        }
        if (MaxLayersPerTile == 0 || MaxLayersPerTile > 64) {
            return fail("NavAgentProfile::MaxLayersPerTile must be in [1, 64]");
        }
        if (MaxSimplificationError < 0.0f || !std::isfinite(MaxSimplificationError)) {
            return fail("NavAgentProfile::MaxSimplificationError must be finite and >= 0");
        }
        if (MinRegionArea < 0 || MergeRegionArea < 0) {
            return fail("NavAgentProfile::MinRegionArea and MergeRegionArea must be >= 0");
        }
        if (DetailSampleDist < 0.0f || (DetailSampleDist > 0.0f && DetailSampleDist < 0.9f) || !std::isfinite(DetailSampleDist)) {
            return fail("NavAgentProfile::DetailSampleDist must be 0 or >= 0.9");
        }
        if (DetailSampleMaxError < 0.0f || !std::isfinite(DetailSampleMaxError)) {
            return fail("NavAgentProfile::DetailSampleMaxError must be finite and >= 0");
        }
        return true;
    }

    uint32_t ComputeNavSurfaceTagId(std::string_view tagName) noexcept {
        // Matches Engine/Physics SurfaceTagRegistry::ComputeTagId exactly.
        while (!tagName.empty() && (tagName.front() == ' ' || tagName.front() == '\t' || tagName.front() == '\r' || tagName.front() == '\n')) {
            tagName.remove_prefix(1);
        }
        while (!tagName.empty() && (tagName.back() == ' ' || tagName.back() == '\t' || tagName.back() == '\r' || tagName.back() == '\n')) {
            tagName.remove_suffix(1);
        }

        if (tagName.empty()) {
            return 0u;
        }

        auto asciiLower = [](char c) noexcept -> unsigned char {
            return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c - 'A' + 'a') : static_cast<unsigned char>(c);
        };

        constexpr std::string_view kDefault = "default";
        if (tagName.size() == kDefault.size()) {
            bool isDefault = true;
            for (size_t i = 0; i < kDefault.size(); ++i) {
                if (static_cast<char>(asciiLower(tagName[i])) != kDefault[i]) {
                    isDefault = false;
                    break;
                }
            }
            if (isDefault) {
                return 0u;
            }
        }

        uint32_t hash = 2166136261u;
        for (char c : tagName) {
            hash ^= asciiLower(c);
            hash *= 16777619u;
        }
        return (hash == 0u) ? 1u : hash;
    }

} // namespace Kite::Navigation
