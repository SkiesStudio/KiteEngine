#pragma once

#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/Project.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/SkeletalMeshLOD.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Kite {

    struct SkeletalGeometryCookRequest {
        SkeletalMeshLODProfile LODProfile{};
        std::vector<uint8_t> LockedVertexMask;
        bool GenerateNaniteClusters = false;
        SkeletalClusterBuildProfile ClusterProfile{};
    };

    struct SkeletalGeometryCookResult {
        bool Success = false;
        uint32_t ProducerSchemaVersion = kSkeletalMeshLODSchemaVersion;
        uint32_t MeshOptimizerVersion = 0;
        SkeletalMeshLODChain LODChain;
        std::shared_ptr<SkeletalClusterData> ClusterData;
        std::string ErrorMessage;
        std::vector<std::string> Diagnostics;
    };

    // Shared offline/cooker builder for skeletal LOD chains & KTDC v3 SKLG payloads.
    class SkeletalGeometryCooker {
    public:
        static constexpr uint32_t ProducerSchemaVersion = kSkeletalMeshLODSchemaVersion;

        static uint32_t GetMeshOptimizerVersion();
        static const char* GetMeshOptimizerPinTag();

        static SkeletalMeshLODProfile MakeSkeletalLODProfileForCookProfile(const ProjectCookProfileConfig& profile,
                                                                          size_t skeletonBoneCount = 0);

        static SHA256Digest ComputeSkeletalMeshProductKey(uint64_t canonicalUUID,
                                                          const std::string& normalizedPath,
                                                          const SHA256Digest& sourceContentHash,
                                                          const SHA256Digest& skeletonContentHash,
                                                          const SHA256Digest& cookProfileHash,
                                                          const SkeletalMeshLODProfile& lodProfile,
                                                          bool generateLODs = true,
                                                          bool generateClusters = false);

        static SkeletalGeometryCookResult BuildSkeletalMeshLODs(const SkeletalMeshData& source,
                                                                const SkeletalGeometryCookRequest& request = {});

        static SkeletalClusterBuildResult BuildSkeletalClusters(const SkeletalMeshData& source,
                                                                const SkeletalClusterBuildProfile& profile = {});

        static bool CookSkeletalMeshBinary(const SkeletalMeshData& source,
                                           const std::string& skeletonSignature,
                                           const SHA256Digest& productKey,
                                           const SkeletalGeometryCookRequest& request,
                                           bool generateLODs,
                                           std::vector<uint8_t>& outBytes,
                                           std::string& outError,
                                           SkeletalMeshLODChain* outChain = nullptr,
                                           SkeletalClusterData* outClusters = nullptr);
    };

} // namespace Kite
