#pragma once

#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/CryptoHash.hpp>
#include <Axle/Project.hpp>
#include <Axle/SkeletalMeshLOD.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Axle {

    struct SkeletalGeometryCookRequest {
        SkeletalMeshLODProfile LODProfile{};
        std::vector<uint8_t> LockedVertexMask;
    };

    struct SkeletalGeometryCookResult {
        bool Success = false;
        uint32_t ProducerSchemaVersion = kSkeletalMeshLODSchemaVersion;
        uint32_t MeshOptimizerVersion = 0;
        SkeletalMeshLODChain LODChain;
        std::string ErrorMessage;
        std::vector<std::string> Diagnostics;
    };

    // Shared offline/cooker builder for skeletal LOD chains & AXDC v3 SKLG payloads.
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
                                                          bool generateLODs = true);

        static SkeletalGeometryCookResult BuildSkeletalMeshLODs(const SkeletalMeshData& source,
                                                                const SkeletalGeometryCookRequest& request = {});

        static bool CookSkeletalMeshBinary(const SkeletalMeshData& source,
                                           const std::string& skeletonSignature,
                                           const SHA256Digest& productKey,
                                           const SkeletalGeometryCookRequest& request,
                                           bool generateLODs,
                                           std::vector<uint8_t>& outBytes,
                                           std::string& outError,
                                           SkeletalMeshLODChain* outChain = nullptr);
    };

} // namespace Axle
