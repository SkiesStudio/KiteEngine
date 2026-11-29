#include <Axle/GeometryCooker.hpp>
#include <Axle/SkeletalGeometryCooker.hpp>
#include <Axle/DerivedCacheStore.hpp>

#include <algorithm>

namespace Axle {

    uint32_t GeometryCooker::GetMeshOptimizerVersion() {
        return ::Axle::GetMeshOptimizerVersion();
    }

    const char* GeometryCooker::GetMeshOptimizerPinTag() {
        return ::Axle::GetMeshOptimizerPinTag();
    }

    StaticMeshLODProfile GeometryCooker::MakeLODProfileForCookProfile(const ProjectCookProfileConfig& profile) {
        StaticMeshLODProfile lodProfile;
        lodProfile.LevelCount = std::clamp<uint32_t>(profile.MaxMeshLODLevels, 1u, kStaticMeshMaxLODLevels);
        return lodProfile;
    }

    SHA256Digest GeometryCooker::ComputeStaticMeshProductKey(uint64_t canonicalUUID,
                                                             const std::string& normalizedPath,
                                                             const SHA256Digest& sourceContentHash,
                                                             const SHA256Digest& cookProfileHash,
                                                             const StaticMeshLODProfile& lodProfile,
                                                             bool generateLODs) {
        DerivedProductKeyInput keyInput;
        keyInput.CanonicalAssetUUID = canonicalUUID;
        keyInput.NormalizedPath = normalizedPath;
        keyInput.SourceContentHash = sourceContentHash;
        keyInput.TransitiveDepsHash = StaticMeshLODBuilder::ComputeProfileHash(lodProfile);
        keyInput.CookProfileHash = cookProfileHash;
        keyInput.ProducerTag = generateLODs ? "MeshAxleBin_LODS" : "MeshAxleBin_BASE";
        keyInput.ProducerSchemaVersion =
            (AssetSerializer::AXLEBIN_BASE_SCHEMA_VERSION << 16u) |
            AssetSerializer::AXLEBIN_M23_OPTIONAL_SCHEMA_VERSION;
        keyInput.ProducerToolVersion = GetMeshOptimizerVersion();
        return DerivedCacheStore::ComputeProductKey(keyInput);
    }

    GeometryCookResult GeometryCooker::BuildStaticMeshLODs(const AxleMeshSource& source,
                                                           const GeometryCookRequest& request) {
        GeometryCookResult result;
        StaticMeshLODBuildResult build = StaticMeshLODBuilder::Build(
            source, request.LODProfile, request.MaterialRanges, request.LockedVertexMask);
        result.Success = build.Success;
        result.MeshOptimizerVersion = build.Chain.MeshOptimizerVersion;
        result.LODChain = std::move(build.Chain);
        result.ErrorMessage = std::move(build.ErrorMessage);
        result.Diagnostics = std::move(build.Diagnostics);
        return result;
    }

    bool GeometryCooker::CookStaticMeshBinary(const AxleMeshSource& source,
                                              const SHA256Digest& productKey,
                                              const GeometryCookRequest& request,
                                              bool generateLODs,
                                              std::vector<uint8_t>& outBytes,
                                              std::string& outError,
                                              StaticMeshLODChain* outChain) {
        if (!AssetSerializer::SerializeAxleBinaryWithLODs(
                source, outBytes, productKey, request.LODProfile, generateLODs, {}, outChain)) {
            outError = "Failed serializing AXDC v3 static mesh binary for '" + source.Name + "'";
            return false;
        }
        return true;
    }

    uint32_t SkeletalGeometryCooker::GetMeshOptimizerVersion() {
        return ::Axle::SkeletalMeshLODBuilder::GetMeshOptimizerVersion();
    }

    const char* SkeletalGeometryCooker::GetMeshOptimizerPinTag() {
        return ::Axle::SkeletalMeshLODBuilder::GetMeshOptimizerPinTag();
    }

    SkeletalMeshLODProfile SkeletalGeometryCooker::MakeSkeletalLODProfileForCookProfile(const ProjectCookProfileConfig& profile,
                                                                               size_t skeletonBoneCount) {
        SkeletalMeshLODProfile lodProfile;
        lodProfile.LevelCount = std::clamp<uint32_t>(profile.MaxMeshLODLevels, 1u, kSkeletalMeshMaxLODLevels);
        lodProfile.ActiveBoneCountTargets = SkeletalMeshLODBuilder::ComputeDefaultActiveBoneTargets(skeletonBoneCount);
        return lodProfile;
    }

    SHA256Digest SkeletalGeometryCooker::ComputeSkeletalMeshProductKey(uint64_t canonicalUUID,
                                                               const std::string& normalizedPath,
                                                               const SHA256Digest& sourceContentHash,
                                                               const SHA256Digest& skeletonContentHash,
                                                               const SHA256Digest& cookProfileHash,
                                                               const SkeletalMeshLODProfile& lodProfile,
                                                               bool generateLODs) {
        SHA256Hasher depsHasher;
        depsHasher.Update("AXLE_SKELGEOM_DEPS_V1");
        depsHasher.Update(skeletonContentHash.Bytes.data(), 32u);
        depsHasher.Update(SkeletalMeshLODBuilder::ComputeProfileHash(lodProfile).Bytes.data(), 32u);

        DerivedProductKeyInput keyInput;
        keyInput.CanonicalAssetUUID = canonicalUUID;
        keyInput.NormalizedPath = normalizedPath;
        keyInput.SourceContentHash = sourceContentHash;
        keyInput.TransitiveDepsHash = depsHasher.Finalize();
        keyInput.CookProfileHash = cookProfileHash;
        keyInput.ProducerTag = generateLODs ? "SkeletalGeom_LODS" : "SkeletalGeom_BASE";
        keyInput.ProducerSchemaVersion = (3u << 16u) | kSkeletalMeshLODSchemaVersion;
        keyInput.ProducerToolVersion = GetMeshOptimizerVersion();
        return DerivedCacheStore::ComputeProductKey(keyInput);
    }

    SkeletalGeometryCookResult SkeletalGeometryCooker::BuildSkeletalMeshLODs(const SkeletalMeshData& source,
                                                                     const SkeletalGeometryCookRequest& request) {
        SkeletalGeometryCookResult result;
        SkeletalMeshLODBuildResult build = SkeletalMeshLODBuilder::Build(
            source, request.LODProfile, request.LockedVertexMask);
        result.Success = build.Success;
        result.MeshOptimizerVersion = build.Chain.MeshOptimizerVersion;
        result.LODChain = std::move(build.Chain);
        result.ErrorMessage = std::move(build.ErrorMessage);
        result.Diagnostics = std::move(build.Diagnostics);
        return result;
    }

    bool SkeletalGeometryCooker::CookSkeletalMeshBinary(const SkeletalMeshData& source,
                                                const std::string& skeletonSignature,
                                                const SHA256Digest& productKey,
                                                const SkeletalGeometryCookRequest& request,
                                                bool generateLODs,
                                                std::vector<uint8_t>& outBytes,
                                                std::string& outError,
                                                SkeletalMeshLODChain* outChain) {
        if (!AnimationAssetCodec::EncodeGeometryWithLODs(
                source, skeletonSignature, productKey, request.LODProfile,
                generateLODs, outBytes, &outError, outChain)) {
            if (outError.empty()) {
                outError = "Failed serializing AXDC v3 skeletal mesh binary for '" + source.Name + "'";
            }
            return false;
        }
        return true;
    }

} // namespace Axle
