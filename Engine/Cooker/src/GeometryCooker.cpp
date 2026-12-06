#include <Kite/GeometryCooker.hpp>
#include <Kite/SkeletalGeometryCooker.hpp>
#include <Kite/DerivedCacheStore.hpp>

#include <algorithm>

namespace Kite {

    uint32_t GeometryCooker::GetMeshOptimizerVersion() {
        return ::Kite::GetMeshOptimizerVersion();
    }

    const char* GeometryCooker::GetMeshOptimizerPinTag() {
        return ::Kite::GetMeshOptimizerPinTag();
    }

    StaticMeshLODProfile GeometryCooker::MakeLODProfileForCookProfile(const ProjectCookProfileConfig& profile) {
        StaticMeshLODProfile lodProfile;
        lodProfile.LevelCount = std::clamp<uint32_t>(profile.MaxMeshLODLevels, 1u, kStaticMeshMaxLODLevels);
        return lodProfile;
    }

    StaticClusterDAGProfile GeometryCooker::MakeFoliageClusterDAGProfile(bool preserveArea, float areaScale) {
        StaticClusterDAGProfile p{};
        p.LockOpenBorders = !preserveArea;
        p.LockMaterialSeams = true;
        p.PreserveArea = preserveArea;
        p.PreserveAreaScale = std::clamp(areaScale, 0.5f, 2.0f);
        return p;
    }

    SHA256Digest GeometryCooker::ComputeStaticMeshProductKey(uint64_t canonicalUUID,
                                                             const std::string& normalizedPath,
                                                             const SHA256Digest& sourceContentHash,
                                                             const SHA256Digest& cookProfileHash,
                                                             const StaticMeshLODProfile& lodProfile,
                                                             bool generateLODs,
                                                             const StaticMeshletProfile& meshletProfile,
                                                             bool generateMeshlets,
                                                             const StaticClusterDAGProfile& clusterDAGProfile,
                                                             bool generateClusterDAG,
                                                             const VirtualGeometryPageProfile& vpagProfile,
                                                             bool generateVirtualGeometryPages) {
        SHA256Hasher depsHasher;
        depsHasher.Update("KITE_STATIC_GEOM_DEPS_V4");
        depsHasher.Update(StaticMeshLODBuilder::ComputeProfileHash(lodProfile).Bytes.data(), 32u);
        depsHasher.Update(StaticMeshletBuilder::ComputeProfileHash(meshletProfile).Bytes.data(), 32u);
        depsHasher.Update(StaticClusterDAGBuilder::ComputeProfileHash(clusterDAGProfile).Bytes.data(), 32u);
        depsHasher.UpdateU32(generateClusterDAG ? 1u : 0u);
        depsHasher.UpdateU32(kStaticClusterDAGSchemaVersion);
        depsHasher.UpdateU32(kStaticClusterDAGBVHVersion);
        depsHasher.Update(VirtualGeometryPageBuilder::ComputeProfileHash(vpagProfile).Bytes.data(), 32u);
        depsHasher.UpdateU32(generateVirtualGeometryPages ? 1u : 0u);
        depsHasher.UpdateU32(kVirtualGeometryPageSchemaVersion);

        DerivedProductKeyInput keyInput;
        keyInput.CanonicalAssetUUID = canonicalUUID;
        keyInput.NormalizedPath = normalizedPath;
        keyInput.SourceContentHash = sourceContentHash;
        keyInput.TransitiveDepsHash = depsHasher.Finalize();
        keyInput.CookProfileHash = cookProfileHash;
        if (generateLODs && generateMeshlets && generateClusterDAG && generateVirtualGeometryPages) keyInput.ProducerTag = "MeshKiteBin_LODS_MSHL_CDAG_VPAG";
        else if (generateLODs && generateMeshlets && generateClusterDAG) keyInput.ProducerTag = "MeshKiteBin_LODS_MSHL_CDAG";
        else if (generateLODs && generateMeshlets) keyInput.ProducerTag = "MeshKiteBin_LODS_MSHL";
        else if (generateLODs && generateClusterDAG && generateVirtualGeometryPages) keyInput.ProducerTag = "MeshKiteBin_LODS_CDAG_VPAG";
        else if (generateLODs && generateClusterDAG) keyInput.ProducerTag = "MeshKiteBin_LODS_CDAG";
        else if (generateLODs) keyInput.ProducerTag = "MeshKiteBin_LODS";
        else if (generateMeshlets && generateClusterDAG && generateVirtualGeometryPages) keyInput.ProducerTag = "MeshKiteBin_MSHL_CDAG_VPAG";
        else if (generateMeshlets && generateClusterDAG) keyInput.ProducerTag = "MeshKiteBin_MSHL_CDAG";
        else if (generateMeshlets) keyInput.ProducerTag = "MeshKiteBin_MSHL";
        else if (generateClusterDAG && generateVirtualGeometryPages) keyInput.ProducerTag = "MeshKiteBin_CDAG_VPAG";
        else if (generateClusterDAG) keyInput.ProducerTag = "MeshKiteBin_CDAG";
        else keyInput.ProducerTag = "MeshKiteBin_BASE";
        keyInput.ProducerSchemaVersion =
            (AssetSerializer::KITEBIN_BASE_SCHEMA_VERSION << 16u) |
            AssetSerializer::KITEBIN_M23_OPTIONAL_SCHEMA_VERSION;
        keyInput.ProducerToolVersion = GetMeshOptimizerVersion();
        return DerivedCacheStore::ComputeProductKey(keyInput);
    }

    GeometryCookResult GeometryCooker::BuildStaticMeshLODs(const KiteMeshSource& source,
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

    StaticMeshletBuildResult GeometryCooker::BuildStaticMeshlets(const KiteMeshSource& source,
                                                                 const GeometryCookRequest& request) {
        return StaticMeshletBuilder::Build(
            source, request.MeshletProfile, request.MaterialRanges, request.LockedVertexMask);
    }

    StaticClusterDAGBuildResult GeometryCooker::BuildStaticClusterDAG(const KiteMeshSource& source,
                                                                      const GeometryCookRequest& request) {
        return StaticClusterDAGBuilder::Build(
            source, request.ClusterDAGProfile, request.MaterialRanges, request.LockedVertexMask);
    }

    VirtualGeometryPageBuildResult GeometryCooker::BuildVirtualGeometryPages(const StaticClusterDAGData& dag,
                                                                             const VirtualGeometryPageProfile& profile) {
        return VirtualGeometryPageBuilder::Build(dag, profile);
    }

    StaticRTFallbackProxyBuildResult GeometryCooker::BuildRTFallbackProxy(const KiteMeshSource& source,
                                                                          const GeometryCookRequest& request) {
        return StaticRTFallbackProxyBuilder::Build(source, request.RTProxyProfile);
    }

    bool GeometryCooker::CookStaticMeshBinary(const KiteMeshSource& source,
                                              const SHA256Digest& productKey,
                                              const GeometryCookRequest& request,
                                              bool generateLODs,
                                              std::vector<uint8_t>& outBytes,
                                              std::string& outError,
                                              StaticMeshLODChain* outChain,
                                              bool generateMeshlets,
                                              StaticMeshletData* outMeshlets,
                                              bool generateClusterDAG,
                                              StaticClusterDAGData* outClusterDAG,
                                              bool generateVirtualGeometryPages,
                                              VirtualGeometryPageData* outVirtualGeometryPages,
                                              StaticRTFallbackProxyData* outRTFallbackProxy) {
        std::vector<SectionedBinaryWriter::SectionInput> extraSections;
        if (request.GenerateRTFallbackProxy) {
            auto proxyBuild = StaticRTFallbackProxyBuilder::Build(source, request.RTProxyProfile);
            if (!proxyBuild.Success) {
                outError = "Failed building RT fallback proxy for '" + source.Name + "': " + proxyBuild.ErrorMessage;
                return false;
            }
            SectionedBinaryWriter::SectionInput rtprSec{};
            if (!StaticRTFallbackProxyBuilder::MakeKTDCSection(proxyBuild.Data, rtprSec, &outError)) {
                return false;
            }
            extraSections.push_back(std::move(rtprSec));
            if (outRTFallbackProxy) {
                *outRTFallbackProxy = std::move(proxyBuild.Data);
            }
        }
        if (!AssetSerializer::SerializeKiteBinaryWithDerived(
                source, outBytes, productKey, request.LODProfile, generateLODs,
                request.MeshletProfile, generateMeshlets, extraSections, outChain, outMeshlets,
                request.ClusterDAGProfile, generateClusterDAG, outClusterDAG,
                request.VPAGProfile, generateVirtualGeometryPages, outVirtualGeometryPages)) {
            outError = "Failed serializing KTDC v3 static mesh binary for '" + source.Name + "'";
            return false;
        }
        return true;
    }

    uint32_t SkeletalGeometryCooker::GetMeshOptimizerVersion() {
        return ::Kite::SkeletalMeshLODBuilder::GetMeshOptimizerVersion();
    }

    const char* SkeletalGeometryCooker::GetMeshOptimizerPinTag() {
        return ::Kite::SkeletalMeshLODBuilder::GetMeshOptimizerPinTag();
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
                                                               bool generateLODs,
                                                               bool generateClusters) {
        SHA256Hasher depsHasher;
        depsHasher.Update("KITE_SKELGEOM_DEPS_V2");
        depsHasher.Update(skeletonContentHash.Bytes.data(), 32u);
        depsHasher.Update(SkeletalMeshLODBuilder::ComputeProfileHash(lodProfile).Bytes.data(), 32u);
        if (generateClusters) {
            const uint32_t scluVer = kSkeletalClusterSchemaVersion;
            depsHasher.Update("SCLU_V1");
            depsHasher.Update(&scluVer, sizeof(scluVer));
        }

        DerivedProductKeyInput keyInput;
        keyInput.CanonicalAssetUUID = canonicalUUID;
        keyInput.NormalizedPath = normalizedPath;
        keyInput.SourceContentHash = sourceContentHash;
        keyInput.TransitiveDepsHash = depsHasher.Finalize();
        keyInput.CookProfileHash = cookProfileHash;
        if (generateLODs && generateClusters) {
            keyInput.ProducerTag = "SkeletalGeom_LODS_SCLU";
        } else if (generateLODs) {
            keyInput.ProducerTag = "SkeletalGeom_LODS";
        } else if (generateClusters) {
            keyInput.ProducerTag = "SkeletalGeom_BASE_SCLU";
        } else {
            keyInput.ProducerTag = "SkeletalGeom_BASE";
        }
        keyInput.ProducerSchemaVersion = (4u << 16u) | kSkeletalMeshLODSchemaVersion;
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
        if (result.Success && request.GenerateNaniteClusters) {
            auto clusterBuild = SkeletalClusterBuilder::Build(source, request.ClusterProfile);
            if (!clusterBuild.Success) {
                result.Success = false;
                result.ErrorMessage = clusterBuild.ErrorMessage;
            } else {
                result.ClusterData = std::make_shared<SkeletalClusterData>(std::move(clusterBuild.Data));
            }
        }
        return result;
    }

    SkeletalClusterBuildResult SkeletalGeometryCooker::BuildSkeletalClusters(const SkeletalMeshData& source,
                                                                             const SkeletalClusterBuildProfile& profile) {
        return SkeletalClusterBuilder::Build(source, profile);
    }

    bool SkeletalGeometryCooker::CookSkeletalMeshBinary(const SkeletalMeshData& source,
                                                const std::string& skeletonSignature,
                                                const SHA256Digest& productKey,
                                                const SkeletalGeometryCookRequest& request,
                                                bool generateLODs,
                                                std::vector<uint8_t>& outBytes,
                                                std::string& outError,
                                                SkeletalMeshLODChain* outChain,
                                                SkeletalClusterData* outClusters) {
        SkeletalMeshData prepared = source;
        if (request.GenerateNaniteClusters && !prepared.ClusterData) {
            auto clusterBuild = SkeletalClusterBuilder::Build(prepared, request.ClusterProfile);
            if (!clusterBuild.Success) {
                outError = clusterBuild.ErrorMessage;
                return false;
            }
            prepared.ClusterData = std::make_shared<SkeletalClusterData>(std::move(clusterBuild.Data));
        }
        if (!AnimationAssetCodec::EncodeGeometryWithLODs(
                prepared, skeletonSignature, productKey, request.LODProfile,
                generateLODs, outBytes, &outError, outChain,
                request.GenerateNaniteClusters, outClusters)) {
            if (outError.empty()) {
                outError = "Failed serializing KTDC v3 skeletal mesh binary for '" + source.Name + "'";
            }
            return false;
        }
        return true;
    }

} // namespace Kite
