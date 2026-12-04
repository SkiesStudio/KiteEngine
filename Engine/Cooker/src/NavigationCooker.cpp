#include <Kite/NavigationCooker.hpp>

#include <Kite/DerivedCacheStore.hpp>
#include <Kite/Navigation/NavMeshBaker.hpp>
#include <Kite/Navigation/NavMeshSerializer.hpp>
#include <Kite/Navigation/NavMeshTileCache.hpp>

namespace Kite {

    SHA256Digest NavigationCooker::ComputeNavMeshProductKey(uint64_t sceneUUID,
                                                            uint64_t volumeUUID,
                                                            const std::string& normalizedScenePath,
                                                            uint64_t sceneGeometryHash,
                                                            uint64_t configAndLinksHash,
                                                            const SHA256Digest& cookProfileHash) {
        SHA256Hasher depsHasher;
        depsHasher.Update("KITE_NAVMESH_NAVM_V1");
        depsHasher.UpdateU64(sceneUUID);
        depsHasher.UpdateU64(volumeUUID);
        depsHasher.UpdateU64(sceneGeometryHash);
        depsHasher.UpdateU64(configAndLinksHash);
        depsHasher.UpdateU32(1u); // NavMeshMetaV1 format version
        depsHasher.UpdateU32(8u); // MaxLayersPerTile
        depsHasher.UpdateU32(256u); // MaxObstacles

        DerivedProductKeyInput keyInput;
        keyInput.CanonicalAssetUUID = volumeUUID;
        keyInput.NormalizedPath = normalizedScenePath;
        keyInput.SourceContentHash = SHA256Hasher::Compute(
            &sceneGeometryHash, sizeof(sceneGeometryHash));
        keyInput.TransitiveDepsHash = depsHasher.Finalize();
        keyInput.CookProfileHash = cookProfileHash;
        keyInput.ProducerTag = "NavMesh_NAVM_V1";
        keyInput.ProducerSchemaVersion = ProducerSchemaVersion;
        keyInput.ProducerToolVersion = ProducerToolVersion;
        return DerivedCacheStore::ComputeProductKey(keyInput);
    }

    NavMeshCookResult NavigationCooker::CookVolumeToKTDC(const ExtractedNavVolume& volume,
                                                       const SHA256Digest* explicitProductKey) {
        NavMeshCookResult res;

        Navigation::NavBakeOptions opts;
        opts.EnableDynamicObstacles = volume.EnableDynamicObstacles;
        opts.DefaultAreaCosts = volume.AreaCosts;
        opts.SurfaceRules = volume.SurfaceRules;

        const Navigation::NavBakeResult bakeRes = Navigation::NavMeshBaker::BakeSync(
            volume.Geometry,
            volume.AgentProfiles,
            opts);
        if (!bakeRes.Succeeded) {
            res.ErrorMessage = bakeRes.ErrorMessage.empty()
                ? "NavMeshBaker::BakeSync failed"
                : bakeRes.ErrorMessage;
            return res;
        }

        std::string serErr;
        if (!Navigation::NavMeshSerializer::SerializeToKTDC(
                bakeRes.AssetData, res.CookedBytes, &serErr, explicitProductKey)) {
            res.ErrorMessage = serErr.empty()
                ? "NavMeshSerializer::SerializeToKTDC failed"
                : serErr;
            return res;
        }

        res.Succeeded = true;
        res.SceneGeometryHash = bakeRes.AssetData.Meta.SceneGeometryHash;
        res.ExternalProviderHash = bakeRes.AssetData.Meta.ExternalProviderHash;
        res.ConfigAndLinksHash = bakeRes.AssetData.Meta.ConfigAndLinksHash;
        res.AgentLayerCount = bakeRes.AssetData.Meta.AgentLayerCount;
        for (const auto& layer : bakeRes.AssetData.Layers) {
            res.TotalTiles += static_cast<uint32_t>(layer.Tiles.size());
        }
        return res;
    }

    bool NavigationCooker::ValidatePrebakedNavMesh(std::span<const uint8_t> ktdcBytes,
                                                   const ExtractedNavVolume& volume,
                                                   bool requireExternalProviders,
                                                   std::string* outError) {
        Navigation::NavMeshAssetData asset;
        if (!Navigation::NavMeshSerializer::DeserializeFromKTDC(ktdcBytes, asset, outError)) {
            return false;
        }
        if (asset.Meta.SceneGeometryHash != volume.Geometry.SceneGeometryHash) {
            if (outError) {
                *outError = "Pre-baked .kitenav SceneGeometryHash mismatch";
            }
            return false;
        }
        if (asset.Meta.ConfigAndLinksHash != volume.Geometry.ConfigAndLinksHash) {
            if (outError) {
                *outError = "Pre-baked .kitenav ConfigAndLinksHash mismatch";
            }
            return false;
        }
        if (requireExternalProviders &&
            (asset.Meta.Flags & Navigation::kNavMetaFlag_HasExternalProviders) == 0u) {
            if (outError) {
                *outError = "Pre-baked .kitenav is missing external provider (Terrain/Plugin) geometry flag";
            }
            return false;
        }
        return true;
    }

} // namespace Kite
