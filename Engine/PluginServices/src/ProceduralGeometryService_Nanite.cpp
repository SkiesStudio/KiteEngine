#include "PluginServicesInternal.hpp"
#include <algorithm>
#include <cstring>

namespace Kite::PluginServicesDetail {

namespace {

inline bool IsFiniteDouble3(const double* p) {
    return p && std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
}

inline std::uint64_t PackTileXZKey(std::int32_t tileX, std::int32_t tileZ) noexcept {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(tileX)) << 32u) |
           static_cast<std::uint64_t>(static_cast<std::uint32_t>(tileZ));
}

SDK::ProceduralGeometryStatus ValidateNaniteScene(void* user,
                                                  std::uint64_t owner,
                                                  std::uint64_t sceneId,
                                                  PluginServiceSession::State*& outState,
                                                  PluginScene*& outScene) {
    outState = nullptr;
    outScene = nullptr;
    auto* state = static_cast<PluginServiceSession::State*>(user);
    if (!state) return SDK::ProceduralGeometryStatus::InactiveScope;
    if (state->Thread != std::this_thread::get_id() || JobSystem::GetActiveTaskDepth() != 0)
        return SDK::ProceduralGeometryStatus::WrongThread;
    if (!state->Access(owner)) return SDK::ProceduralGeometryStatus::InactiveScope;
    PluginScene* scene = FindPluginScene(*state, sceneId);
    if (!scene) return SDK::ProceduralGeometryStatus::InvalidScene;
    outState = state;
    outScene = scene;
    return SDK::ProceduralGeometryStatus::Ok;
}

OwnerProceduralBucket* EnsureNaniteBucket(PluginServiceSession::State& state,
                                          PluginScene& scene,
                                          std::uint64_t owner) {
    auto ctx = state.EnsureOwner(owner);
    if (!ctx || !ctx->Code) return nullptr;
    auto& bucket = scene.ProceduralBuckets[owner];
    if (!bucket.CodeLease) bucket.CodeLease = ctx->Code;
    return &bucket;
}

} // namespace

void InitProceduralGeometryService_Nanite(PluginServiceSession::State& state) {
    state.ProceduralApi.RegisterVirtualGeometryTile = [](void* user,
                                                         std::uint64_t owner,
                                                         std::uint64_t sceneId,
                                                         const SDK::ProceduralVirtualGeometryTileDescPOD* desc)
        -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateNaniteScene(user, owner, sceneId, st, scene);
            s != SDK::ProceduralGeometryStatus::Ok) {
            return s;
        }
        if (!desc || desc->StructSize != sizeof(SDK::ProceduralVirtualGeometryTileDescPOD)) {
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        }
        if (desc->Version != SDK::Version) {
            return SDK::ProceduralGeometryStatus::UnsupportedVersion;
        }
        if (desc->TileId == 0ull ||
            !IsFiniteDouble3(desc->WorldOriginD) ||
            !IsFiniteFloat3(desc->LocalBoundsMin) ||
            !IsFiniteFloat3(desc->LocalBoundsMax) ||
            (desc->ScalarOverrideCount > 0u && !desc->ScalarOverrides) ||
            (desc->TextureBindingCount > 0u && !desc->TextureBindings) ||
            desc->ScalarOverrideCount > 64u ||
            desc->TextureBindingCount > 16u ||
            (desc->CookedVPAGByteCount > 0ull && !desc->CookedVPAGBytes) ||
            (desc->CookedCDAGByteCount > 0ull && !desc->CookedCDAGBytes) ||
            (desc->InlineVertexCount > 0u && !desc->InlineVertices) ||
            (desc->InlineIndexCount > 0u && !desc->InlineIndices) ||
            (desc->LockedVertexMaskCount > 0u && !desc->LockedVertexMask)) {
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        }

        const bool hasVfs = (desc->CookedVPAGVfsPath != nullptr && desc->CookedVPAGVfsPath[0] != '\0');
        const bool hasCookedMem = (desc->CookedVPAGBytes != nullptr && desc->CookedVPAGByteCount > 0ull);
        const bool hasInline = (desc->InlineVertices != nullptr && desc->InlineVertexCount > 0u &&
                                desc->InlineIndices != nullptr && desc->InlineIndexCount > 0u);
        if (!hasVfs && !hasCookedMem && !hasInline) {
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        }

        std::vector<ExtensionProceduralScalarOverride> nextScalars;
        nextScalars.reserve(desc->ScalarOverrideCount);
        for (std::uint32_t i = 0u; i < desc->ScalarOverrideCount; ++i) {
            const auto& sc = desc->ScalarOverrides[i];
            if (sc.StructSize != sizeof(SDK::ProceduralScalarOverridePOD)) {
                return SDK::ProceduralGeometryStatus::InvalidArgument;
            }
            if (sc.Version != SDK::Version) {
                return SDK::ProceduralGeometryStatus::UnsupportedVersion;
            }
            if (!sc.Name || sc.Name[0] == '\0' || sc.ComponentCount < 1u || sc.ComponentCount > 4u) {
                return SDK::ProceduralGeometryStatus::InvalidArgument;
            }
            ExtensionProceduralScalarOverride dst;
            dst.Name = sc.Name;
            dst.ComponentCount = sc.ComponentCount;
            std::copy_n(sc.Value, 4, dst.Value.begin());
            nextScalars.push_back(std::move(dst));
        }

        std::vector<ExtensionProceduralTextureBinding> nextBindings;
        nextBindings.reserve(desc->TextureBindingCount);
        for (std::uint32_t i = 0u; i < desc->TextureBindingCount; ++i) {
            const auto& tb = desc->TextureBindings[i];
            if (tb.StructSize != sizeof(SDK::ProceduralTextureBindingPOD)) {
                return SDK::ProceduralGeometryStatus::InvalidArgument;
            }
            if (tb.Version != SDK::Version) {
                return SDK::ProceduralGeometryStatus::UnsupportedVersion;
            }
            if (!tb.SlotName || tb.SlotName[0] == '\0') {
                return SDK::ProceduralGeometryStatus::InvalidArgument;
            }
            ExtensionProceduralTextureBinding dst;
            dst.SlotName = tb.SlotName;
            dst.OwnerId = owner;
            dst.TextureId = tb.TextureId;
            nextBindings.push_back(std::move(dst));
        }

        auto* bucket = EnsureNaniteBucket(*st, *scene, owner);
        if (!bucket) return SDK::ProceduralGeometryStatus::InactiveScope;

        StoredVirtualGeometryTile tile{};
        tile.TileId = desc->TileId;
        tile.TileX = desc->TileX;
        tile.TileZ = desc->TileZ;
        if (desc->ContentRevision != 0ull) {
            tile.ContentRevision = desc->ContentRevision;
        } else if (const auto prev = bucket->VirtualGeometryTiles.find(desc->TileId);
                   prev != bucket->VirtualGeometryTiles.end()) {
            tile.ContentRevision = prev->second.ContentRevision + 1ull;
        }
        tile.Mode = (desc->Mode == SDK::ProceduralVirtualGeometryTileMode::PatchLODPreview)
            ? ExtensionVirtualGeometryTileMode::PatchLODPreview
            : ExtensionVirtualGeometryTileMode::NaniteVirtualTile;
        tile.Flags = desc->Flags;
        std::copy_n(desc->WorldOriginD, 3, tile.WorldOriginD.begin());
        std::copy_n(desc->LocalBoundsMin, 3, tile.LocalBoundsMin.begin());
        std::copy_n(desc->LocalBoundsMax, 3, tile.LocalBoundsMax.begin());
        tile.QuantizeStepShift = desc->QuantizeStepShift;
        tile.GridWidth = desc->GridWidth;
        tile.GridDepth = desc->GridDepth;
        tile.MaterialPath = desc->MaterialPath ? desc->MaterialPath : "";
        tile.CookedVPAGVfsPath = desc->CookedVPAGVfsPath ? desc->CookedVPAGVfsPath : "";

        if (hasCookedMem) {
            tile.CookedVPAGBytes = std::make_shared<std::vector<std::uint8_t>>(
                desc->CookedVPAGBytes, desc->CookedVPAGBytes + desc->CookedVPAGByteCount);
        }
        if (desc->CookedCDAGBytes && desc->CookedCDAGByteCount > 0ull) {
            tile.CookedCDAGBytes = std::make_shared<std::vector<std::uint8_t>>(
                desc->CookedCDAGBytes, desc->CookedCDAGBytes + desc->CookedCDAGByteCount);
        }
        if (hasInline) {
            static_assert(sizeof(ExtensionProceduralVertex) == sizeof(SDK::ProceduralVertexPOD));
            auto verts = std::make_shared<std::vector<ExtensionProceduralVertex>>(desc->InlineVertexCount);
            std::memcpy(verts->data(), desc->InlineVertices,
                        static_cast<std::size_t>(desc->InlineVertexCount) * sizeof(ExtensionProceduralVertex));
            tile.InlineVertices = std::move(verts);
            tile.InlineIndices = std::make_shared<std::vector<std::uint32_t>>(
                desc->InlineIndices, desc->InlineIndices + desc->InlineIndexCount);
        }
        if (desc->LockedVertexMask && desc->LockedVertexMaskCount > 0u) {
            tile.LockedVertexMask = std::make_shared<std::vector<std::uint8_t>>(
                desc->LockedVertexMask, desc->LockedVertexMask + desc->LockedVertexMaskCount);
        }
        tile.ScalarOverrides = std::move(nextScalars);
        tile.TextureBindings = std::move(nextBindings);

        bucket->VirtualGeometryTiles[desc->TileId] = std::move(tile);
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.UpdateVirtualSplatPage = [](void* user,
                                                    std::uint64_t owner,
                                                    std::uint64_t sceneId,
                                                    const SDK::ProceduralVirtualSplatPageDescPOD* desc)
        -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateNaniteScene(user, owner, sceneId, st, scene);
            s != SDK::ProceduralGeometryStatus::Ok) {
            return s;
        }
        if (!desc || desc->StructSize != sizeof(SDK::ProceduralVirtualSplatPageDescPOD)) {
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        }
        if (desc->Version != SDK::Version) {
            return SDK::ProceduralGeometryStatus::UnsupportedVersion;
        }
        if (desc->PageResolution == 0u || desc->PageResolution > 512u) {
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        }
        const std::uint64_t expectedBytes =
            static_cast<std::uint64_t>(desc->PageResolution) * desc->PageResolution * 4ull;
        if (!desc->Splat0RGBA || desc->Splat0ByteCount < expectedBytes ||
            (desc->Splat1ByteCount > 0ull && (!desc->Splat1RGBA || desc->Splat1ByteCount < expectedBytes))) {
            return SDK::ProceduralGeometryStatus::InvalidArgument;
        }

        auto* bucket = EnsureNaniteBucket(*st, *scene, owner);
        if (!bucket) return SDK::ProceduralGeometryStatus::InactiveScope;

        const std::uint64_t key = PackTileXZKey(desc->TileX, desc->TileZ);
        StoredVirtualSplatPage page{};
        page.TileX = desc->TileX;
        page.TileZ = desc->TileZ;
        if (desc->ContentRevision != 0ull) {
            page.ContentRevision = desc->ContentRevision;
        } else if (const auto prev = bucket->VirtualSplatPages.find(key);
                   prev != bucket->VirtualSplatPages.end()) {
            page.ContentRevision = prev->second.ContentRevision + 1ull;
        }
        page.PageResolution = desc->PageResolution;
        page.Flags = desc->Flags;
        page.Splat0RGBA = std::make_shared<std::vector<std::uint8_t>>(
            desc->Splat0RGBA, desc->Splat0RGBA + expectedBytes);
        if (desc->Splat1RGBA && desc->Splat1ByteCount >= expectedBytes) {
            page.Splat1RGBA = std::make_shared<std::vector<std::uint8_t>>(
                desc->Splat1RGBA, desc->Splat1RGBA + expectedBytes);
        } else {
            page.Splat1RGBA = std::make_shared<std::vector<std::uint8_t>>(expectedBytes, 0u);
        }

        bucket->VirtualSplatPages[key] = std::move(page);
        return SDK::ProceduralGeometryStatus::Ok;
    };

    state.ProceduralApi.UnregisterVirtualGeometryTile = [](void* user,
                                                           std::uint64_t owner,
                                                           std::uint64_t sceneId,
                                                           std::uint64_t tileId)
        -> SDK::ProceduralGeometryStatus {
        PluginServiceSession::State* st = nullptr;
        PluginScene* scene = nullptr;
        if (const auto s = ValidateNaniteScene(user, owner, sceneId, st, scene);
            s != SDK::ProceduralGeometryStatus::Ok) {
            return s;
        }
        const auto bIt = scene->ProceduralBuckets.find(owner);
        if (bIt == scene->ProceduralBuckets.end()) return SDK::ProceduralGeometryStatus::NotFound;
        if (bIt->second.VirtualGeometryTiles.erase(tileId) == 0u) {
            return SDK::ProceduralGeometryStatus::NotFound;
        }
        return SDK::ProceduralGeometryStatus::Ok;
    };
}

} // namespace Kite::PluginServicesDetail
