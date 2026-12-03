#pragma once
#include <Kite/Export.hpp>

#include <Kite/CryptoHash.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/StaticMeshLOD.hpp>
#include <Kite/StaticMeshlet.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    struct KiteMeshSource;

    inline constexpr uint32_t kStaticClusterDAGSchemaVersion            = 1u;
    inline constexpr uint32_t kStaticClusterDAGInvalidIndex             = 0xFFFFFFFFu;
    inline constexpr uint32_t kStaticClusterDAGMaxLevels                = 16u;
    inline constexpr uint32_t kStaticClusterDAGGPUMagic                 = 0x47414443u; // 'CDAG'
    inline constexpr uint32_t kStaticClusterDAGGPUVersion               = 1u;
    inline constexpr uint8_t  kStaticClusterDAGVertexBoundaryExterior   = 1u << 4;

    struct StaticClusterDAGProfile {
        StaticMeshletProfile BaseMeshletProfile{};
        uint32_t TargetClustersPerGroup = 4u;
        float SimplifyTargetRatio = 0.5f;
        float MaxRelativeError = 0.25f;
        uint32_t MaxLevels = 12u;
        bool LockMaterialSeams = true;
        bool LockOpenBorders = true;
    };

    struct StaticClusterDAGNode {
        uint64_t StableNodeID = 0ull;
        uint32_t NodeIndex = 0u;
        uint32_t Level = 0u;
        uint32_t MaterialSlot = 0u;
        uint32_t ParentGroupIndex = kStaticClusterDAGInvalidIndex; // Group where this node is a child (invalid iff root)
        uint32_t ChildGroupIndex = kStaticClusterDAGInvalidIndex;  // Group where this node is a parent (invalid iff level-0 leaf)

        uint32_t VertexOffset = 0u;
        uint32_t VertexCount = 0u;
        uint32_t TriangleOffset = 0u;          // Byte offset in ClusterTriangles (3 * firstTriangle)
        uint32_t TriangleCount = 0u;
        uint32_t LeafSourceTriangleOffset = 0u; // Offset into LeafSourceTriangleIndices (valid iff Level == 0)
        uint32_t Flags = 0u;
        uint32_t LockedExteriorVertexCount = 0u;

        glm::vec3 BoundsMin{ 0.0f };
        glm::vec3 BoundsMax{ 0.0f };
        glm::vec3 SelfSphereCenter{ 0.0f };
        float SelfSphereRadius = 0.0f;
        float SelfError = 0.0f;

        glm::vec3 ParentSphereCenter{ 0.0f };
        float ParentSphereRadius = 0.0f;
        float ParentError = 1e30f;

        glm::vec3 ConeApex{ 0.0f };
        glm::vec3 ConeAxis{ 0.0f };
        float ConeCutoff = 1.0f;

        bool operator==(const StaticClusterDAGNode&) const = default;
    };

    struct StaticClusterDAGGroup {
        uint64_t StableGroupID = 0ull;
        uint32_t GroupIndex = 0u;
        uint32_t ChildLevel = 0u;
        uint32_t MaterialSlot = 0u;

        uint32_t ChildOffset = 0u;  // Offset into GroupChildNodes
        uint32_t ChildCount = 0u;
        uint32_t ParentOffset = 0u; // Offset into GroupParentNodes
        uint32_t ParentCount = 0u;

        glm::vec3 BoundsSphereCenter{ 0.0f };
        float BoundsSphereRadius = 0.0f;
        float Error = 0.0f;

        uint32_t ExteriorBoundaryEdgeCount = 0u;
        uint64_t ExteriorBoundaryHash = 0ull;

        bool operator==(const StaticClusterDAGGroup&) const = default;
    };

    struct StaticClusterDAGData {
        uint32_t SchemaVersion = kStaticClusterDAGSchemaVersion;
        uint32_t MeshOptimizerVersion = 0u;
        uint32_t LevelCount = 0u;
        uint32_t MaxVertices = kStaticMeshletDefaultMaxVertices;
        uint32_t MaxTriangles = kStaticMeshletDefaultMaxTriangles;
        uint32_t SourceVertexCount = 0u;
        uint32_t SourceIndexCount = 0u;
        SHA256Digest SourceGeometryHash{};
        SHA256Digest ProfileHash{};

        std::vector<StaticMeshMaterialRange> MaterialRanges;
        std::vector<StaticClusterDAGNode> Nodes;
        std::vector<StaticClusterDAGGroup> Groups;
        std::vector<uint32_t> RootNodeIndices;
        std::vector<uint32_t> GroupChildNodes;
        std::vector<uint32_t> GroupParentNodes;
        std::vector<uint32_t> ClusterVertices;
        std::vector<uint8_t> ClusterTriangles;
        std::vector<uint8_t> ClusterVertexBoundaryFlags;
        std::vector<uint32_t> LeafSourceTriangleIndices;

        bool Empty() const { return Nodes.empty(); }
        uint32_t TotalLeafTriangleCount() const { return static_cast<uint32_t>(LeafSourceTriangleIndices.size()); }
        void BuildNodeExpandedIndices(uint32_t nodeIndex, std::vector<uint32_t>& outIndices) const;

        bool operator==(const StaticClusterDAGData&) const = default;
    };

    struct StaticClusterDAGBuildResult {
        bool Success = false;
        StaticClusterDAGData Data;
        std::string ErrorMessage;
        std::vector<std::string> Diagnostics;
    };

    class StaticClusterDAGBuilder {
    public:
        KITE_API static SHA256Digest ComputeProfileHash(const StaticClusterDAGProfile& profile);
        KITE_API static SHA256Digest ComputeSourceGeometryHash(const KiteMeshSource& source);

        KITE_API static bool Validate(const StaticClusterDAGData& data,
                             const KiteMeshSource* optionalSource = nullptr,
                             std::string* outError = nullptr);

        KITE_API static StaticClusterDAGBuildResult Build(const KiteMeshSource& source,
                                                 const StaticClusterDAGProfile& profile = {},
                                                 const std::vector<StaticMeshMaterialRange>& materialRanges = {},
                                                 const std::vector<uint8_t>& lockedVertexMask = {});

        KITE_API static bool SerializeClusterDAGSection(const StaticClusterDAGData& data,
                                               std::vector<uint8_t>& outBytes,
                                               std::string* outError = nullptr);

        KITE_API static bool DeserializeClusterDAGSection(std::span<const uint8_t> bytes,
                                                 StaticClusterDAGData& outData,
                                                 std::string* outError = nullptr);

        KITE_API static bool MakeClusterDAGSectionInput(const StaticClusterDAGData& data,
                                               SectionedBinaryWriter::SectionInput& outSection,
                                               std::string* outError = nullptr);

        /// Packs a position-independent 64B-aligned GPU `CDAG` hierarchy blob matching `ClusterDAGCommon.hlsli`.
        KITE_API static bool PackGPUHierarchyBlob(const StaticClusterDAGData& data,
                                         std::vector<uint8_t>& outBlob,
                                         std::string* outError = nullptr);
    };

} // namespace Kite
