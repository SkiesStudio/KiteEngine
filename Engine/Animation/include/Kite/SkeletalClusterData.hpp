#pragma once
#include <Kite/Export.hpp>

#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    inline constexpr uint32_t kSkeletalClusterSchemaVersion = 1u;
    inline constexpr char kSkeletalClusterSectionFourCC[4] = { 'S', 'C', 'L', 'U' };
    inline constexpr uint32_t kSkeletalClusterGPUMagic = 0x554C4353u; // 'SCLU'
    inline constexpr uint32_t kSkeletalClusterMaxVertices = 64u;
    inline constexpr uint32_t kSkeletalClusterMaxTriangles = 126u;

    /// Byte-locked 80-byte bind-pose skeletal cluster descriptor (zero vertex duplication).
    struct alignas(16) SkeletalClusterDescriptor {
        glm::vec4 BindSphere{ 0.0f };            // xyz = bind center, w = bind radius
        glm::vec4 BindBoundsMinAndError{ 0.0f }; // xyz = bind AABB min, w = GeometricError
        glm::vec4 BindBoundsMaxAndCone{ 0.0f };  // xyz = bind AABB max, w = ConeCutoff
        glm::uvec4 VertexAndTriRange{ 0u };      // x = VertexOffset, y = VertexCount, z = LocalTriByteOffset, w = TriangleCount
        glm::uvec4 BoneAndMaterialRange{ 0u };   // x = ActiveBoneOffset, y = ActiveBoneCount, z = MaterialSlot, w = Flags

        bool operator==(const SkeletalClusterDescriptor&) const = default;
    };
    static_assert(sizeof(SkeletalClusterDescriptor) == 80u, "SkeletalClusterDescriptor must be 80 bytes");

    /// Byte-locked 80-byte GPU header at offset 0 of packed SCLU ByteAddressBuffer.
    struct alignas(16) SkeletalClusterGPUHeader {
        uint32_t Magic = kSkeletalClusterGPUMagic;
        uint32_t Version = kSkeletalClusterSchemaVersion;
        uint32_t ClusterCount = 0u;
        uint32_t SourceVertexCount = 0u;

        uint32_t ClusterVertexIndexCount = 0u;
        uint32_t LocalTriangleByteCount = 0u;
        uint32_t ActiveBoneIndexCount = 0u;
        uint32_t BVHNodeCount = 0u;

        uint32_t RootBVHNodeIndex = 0u;
        uint32_t MaxBVHDepth = 0u;
        uint32_t BVHClusterIndexCount = 0u;
        uint32_t Flags = 0u;

        uint32_t DescriptorsByteOffset = 0u;
        uint32_t VertexIndicesByteOffset = 0u;
        uint32_t LocalTrianglesByteOffset = 0u;
        uint32_t ActiveBonesByteOffset = 0u;

        uint32_t BVHNodesByteOffset = 0u;
        uint32_t BVHClusterIndicesByteOffset = 0u;
        uint32_t TotalBlobBytes = 0u;
        uint32_t Reserved0 = 0u;

        bool operator==(const SkeletalClusterGPUHeader&) const = default;
    };
    static_assert(sizeof(SkeletalClusterGPUHeader) == 80u, "SkeletalClusterGPUHeader must be 80 bytes");

    struct SkeletalClusterData {
        uint32_t SchemaVersion = kSkeletalClusterSchemaVersion;
        uint32_t SourceVertexCount = 0u;
        uint32_t SourceIndexCount = 0u;
        uint32_t MaxVerticesPerCluster = kSkeletalClusterMaxVertices;
        uint32_t MaxTrianglesPerCluster = kSkeletalClusterMaxTriangles;
        uint32_t RootBVHNodeIndex = 0u;
        uint32_t MaxBVHDepth = 0u;

        std::vector<SkeletalClusterDescriptor> Clusters;
        std::vector<uint32_t> ClusterVertexIndices;
        std::vector<uint8_t> ClusterLocalTriangles;
        std::vector<uint32_t> ClusterBoneIndices;
        std::vector<ClusterBVHNode> BVHNodes;
        std::vector<uint32_t> BVHClusterIndices;

        bool IsValid() const {
            return SchemaVersion == kSkeletalClusterSchemaVersion &&
                   SourceVertexCount > 0u &&
                   SourceIndexCount > 0u &&
                   !Clusters.empty() &&
                   !ClusterVertexIndices.empty() &&
                   !ClusterLocalTriangles.empty() &&
                   !BVHNodes.empty() &&
                   RootBVHNodeIndex < BVHNodes.size() &&
                   BVHClusterIndices.size() == Clusters.size();
        }

        bool operator==(const SkeletalClusterData&) const = default;
    };

    struct SkeletalClusterBuildProfile {
        uint32_t MaxVertices = kSkeletalClusterMaxVertices;
        uint32_t MaxTriangles = kSkeletalClusterMaxTriangles;
        float ConeWeight = 0.25f;
        uint32_t MaxClustersPerLeaf = kStaticClusterDAGBVHFanout;
    };

    struct SkeletalClusterBuildResult {
        bool Success = false;
        SkeletalClusterData Data;
        std::string ErrorMessage;
        std::vector<std::string> Diagnostics;
    };

    class SkeletalClusterBuilder {
    public:
        KITE_API static SkeletalClusterBuildResult Build(const SkeletalMeshData& source,
                                                         const SkeletalClusterBuildProfile& profile = {});

        KITE_API static bool Validate(const SkeletalClusterData& clusters,
                                      const SkeletalMeshData& source,
                                      std::string* outError = nullptr);

        KITE_API static bool PackGPUBlob(const SkeletalClusterData& clusters,
                                         std::vector<uint8_t>& outBlob,
                                         std::string* outError = nullptr);

        KITE_API static bool SerializeSCLUSection(const SkeletalClusterData& clusters,
                                                  std::vector<uint8_t>& outBytes,
                                                  std::string* outError = nullptr);

        KITE_API static bool DeserializeSCLUSection(std::span<const uint8_t> bytes,
                                                    SkeletalClusterData& outClusters,
                                                    std::string* outError = nullptr);

        KITE_API static bool MakeSCLUSectionInput(const SkeletalClusterData& clusters,
                                                  SectionedBinaryWriter::SectionInput& outSection,
                                                  std::string* outError = nullptr);
    };

} // namespace Kite
