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

    inline constexpr uint32_t kStaticClusterDAGSchemaVersionV1          = 1u;
    inline constexpr uint32_t kStaticClusterDAGSchemaVersion            = 2u;
    inline constexpr uint32_t kStaticClusterDAGInvalidIndex             = 0xFFFFFFFFu;
    inline constexpr uint32_t kStaticClusterDAGMaxLevels                = 16u;
    inline constexpr uint32_t kStaticClusterDAGGPUMagic                 = 0x47414443u; // 'CDAG'
    inline constexpr uint32_t kStaticClusterDAGGPUVersion               = 1u;
    inline constexpr uint32_t kStaticClusterDAGQuantizedMagic           = 0x51474443u; // 'CDGQ'
    inline constexpr uint32_t kStaticClusterDAGQuantizedVersion         = 2u;
    inline constexpr uint32_t kStaticClusterDAGBVHMagic                 = 0x48564243u; // 'CBVH'
    inline constexpr uint32_t kStaticClusterDAGBVHVersion               = 1u;
    inline constexpr uint32_t kStaticClusterDAGBVHFanout                = 4u;
    inline constexpr uint32_t kStaticClusterDAGBVHMaxDepth              = 10u;
    inline constexpr uint32_t kStaticClusterBVHSlotFlagValid            = 1u << 0;
    inline constexpr uint32_t kStaticClusterBVHSlotFlagLeaf             = 1u << 1;
    inline constexpr int32_t  kStaticClusterDAGDefaultQuantizeStepShift = -13;
    inline constexpr int32_t  kStaticClusterDAGQuantizedDeltaBias       = 8192;
    inline constexpr int32_t  kStaticClusterDAGQuantizedDeltaMin        = -8192;
    inline constexpr int32_t  kStaticClusterDAGQuantizedDeltaMax        = 8191;
    inline constexpr uint8_t  kStaticClusterDAGVertexBoundaryExterior   = 1u << 4;
    inline constexpr uint32_t kStaticClusterDAGQVertexFlagExterior      = 1u << 0;
    inline constexpr uint32_t kStaticClusterDAGQVertexFlagHasTangent    = 1u << 1;
    inline constexpr uint32_t kStaticClusterDAGFlagPreserveArea         = 1u << 0;

    /// Byte-locked 12-byte crack-free quantized cluster vertex (mirrored in ClusterDAGData.hpp / ClusterDAGCommon.hlsli).
    struct QuantizedClusterVertex {
        uint32_t Word0 = 0u; // [0..13]: DeltaX+8192 | [14..27]: DeltaY+8192 | [28..31]: Flags
        uint32_t Word1 = 0u; // [0..13]: DeltaZ+8192 | [14..21]: OctNX | [22..29]: OctNY | [30]: TanSign | [31]: HasTan
        uint32_t Word2 = 0u; // [0..9]: TanAngle10 | [10..20]: UV0U11 | [21..31]: UV0V11

        bool operator==(const QuantizedClusterVertex&) const = default;
    };
    static_assert(sizeof(QuantizedClusterVertex) == 12, "QuantizedClusterVertex must be 12 bytes");

    /// Byte-locked 48-byte quantized cluster header (mirrored in ClusterDAGData.hpp / ClusterDAGCommon.hlsli).
    struct alignas(16) GPUQuantizedClusterHeader {
        int32_t OriginX = 0;
        int32_t OriginY = 0;
        int32_t OriginZ = 0;
        int32_t QuantizeStepShift = kStaticClusterDAGDefaultQuantizeStepShift;
        float UVMinX = 0.0f;
        float UVMinY = 0.0f;
        float UVRangeX = 0.0f;
        float UVRangeY = 0.0f;
        uint32_t VertexByteOffset = 0u;
        uint32_t TriangleByteOffset = 0u;
        uint32_t VertexCount = 0u;
        uint32_t TriangleCount = 0u;

        bool operator==(const GPUQuantizedClusterHeader&) const = default;
    };
    static_assert(sizeof(GPUQuantizedClusterHeader) == 48, "GPUQuantizedClusterHeader must be 48 bytes");

    /// Byte-locked 32-byte quantized cluster payload header (mirrored in ClusterDAGData.hpp / ClusterDAGCommon.hlsli).
    struct alignas(16) GPUQuantizedClusterPayloadHeader {
        uint32_t Magic = kStaticClusterDAGQuantizedMagic;
        uint32_t Version = kStaticClusterDAGQuantizedVersion;
        uint32_t NodeCount = 0u;
        int32_t QuantizeStepShift = kStaticClusterDAGDefaultQuantizeStepShift;
        uint32_t HeadersByteOffset = 0u;
        uint32_t VerticesByteOffset = 0u;
        uint32_t TrianglesByteOffset = 0u;
        uint32_t TotalPayloadBytes = 0u;

        bool operator==(const GPUQuantizedClusterPayloadHeader&) const = default;
    };
    static_assert(sizeof(GPUQuantizedClusterPayloadHeader) == 32, "GPUQuantizedClusterPayloadHeader must be 32 bytes");

    /// Byte-locked 64-byte 4-way Cluster BVH child slot (mirrored in ClusterDAGData.hpp / ClusterDAGCommon.hlsli).
    struct alignas(16) ClusterBVHChildSlot {
        glm::vec4 BoundsMinAndMaxParentError{ 0.0f }; // xyz = AABB min, w = max ParentError (1e30f if root present)
        glm::vec4 BoundsMaxAndMinSelfError{ 0.0f };   // xyz = AABB max, w = min SelfError (0.0f if leaf present)
        glm::vec4 LODSphere{ 0.0f };                  // xyz = conservative enclosing sphere center, w = radius
        uint32_t ChildOffset = 0u;                    // Internal: child BVH node index; Leaf: offset into BVHClusterIndices
        uint32_t ChildCount = 0u;                     // Internal: 1; Leaf: cluster count in batch; Empty: 0
        uint32_t Flags = 0u;                          // bit0=Valid, bit1=IsLeaf, bits8..15=MaxLevel, bits16..31=StreamingPageIndex
        uint32_t MaterialMaskOrSlot = 0u;             // Uniform material slot or 0xFFFFFFFF if mixed

        bool operator==(const ClusterBVHChildSlot&) const = default;
    };
    static_assert(sizeof(ClusterBVHChildSlot) == 64, "ClusterBVHChildSlot must be 64 bytes");

    /// Byte-locked 256-byte 4-way Cluster BVH node (mirrored in ClusterDAGData.hpp / ClusterDAGCommon.hlsli).
    struct alignas(16) ClusterBVHNode {
        ClusterBVHChildSlot Children[kStaticClusterDAGBVHFanout]{};

        bool operator==(const ClusterBVHNode&) const = default;
    };
    static_assert(sizeof(ClusterBVHNode) == 256, "ClusterBVHNode must be 256 bytes");

    /// Byte-locked 64-byte GPU Cluster BVH header (mirrored in ClusterDAGData.hpp / ClusterDAGCommon.hlsli).
    struct alignas(16) ClusterBVHHeader {
        uint32_t Magic = kStaticClusterDAGBVHMagic;
        uint32_t Version = kStaticClusterDAGBVHVersion;
        uint32_t BVHNodeCount = 0u;
        uint32_t BVHClusterIndexCount = 0u;

        uint32_t RootBVHNodeIndex = 0u;
        uint32_t MaxBVHDepth = 0u;
        uint32_t TotalDAGNodeCount = 0u;
        uint32_t ParentErrorsByteOffset = 0u;

        uint32_t BVHNodesByteOffset = 0u;
        uint32_t ClusterIndicesByteOffset = 0u;
        uint32_t DAGNodesByteOffset = 0u;
        uint32_t TotalBlobBytes = 0u;

        uint32_t LevelCount = 0u;
        uint32_t IndicesByteOffset = 0u;
        uint32_t GeometryHashLo = 0u;
        uint32_t GeometryHashHi = 0u;

        bool operator==(const ClusterBVHHeader&) const = default;
    };
    static_assert(sizeof(ClusterBVHHeader) == 64, "ClusterBVHHeader must be 64 bytes");

    struct StaticClusterDAGProfile {
        StaticMeshletProfile BaseMeshletProfile{};
        uint32_t TargetClustersPerGroup = 4u;
        float SimplifyTargetRatio = 0.5f;
        float MaxRelativeError = 0.25f;
        uint32_t MaxLevels = 12u;
        bool LockMaterialSeams = true;
        bool LockOpenBorders = true;
        bool PreserveArea = false;
        float PreserveAreaScale = 1.0f;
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
        int32_t QuantizedOrigin[3]{};
        float QuantizedUVMin[2]{};
        float QuantizedUVRange[2]{};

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
        int32_t QuantizeStepShift = kStaticClusterDAGDefaultQuantizeStepShift;
        std::vector<GPUQuantizedClusterHeader> QuantizedClusterHeaders;
        std::vector<QuantizedClusterVertex> QuantizedClusterVertices;
        uint32_t RootBVHNodeIndex = 0u;
        uint32_t MaxBVHDepth = 0u;
        std::vector<ClusterBVHNode> BVHNodes;
        std::vector<uint32_t> BVHClusterIndices;
        uint32_t Flags = 0u;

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
        KITE_API static double ComputeLevelTotalSurfaceArea(const StaticClusterDAGData& data, uint32_t level);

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

        /// Packs a 16B-aligned GPU `CDGQ` quantized cluster vertex + local triangle payload matching `ClusterDAGCommon.hlsli`.
        KITE_API static bool PackQuantizedClusterPayload(const StaticClusterDAGData& data,
                                                         std::vector<uint8_t>& outPayload,
                                                         std::string* outError = nullptr);

        /// Packs a 64B-aligned GPU `CBVH` N-ary Cluster BVH blob scaling beyond 4096 nodes (`1M+` tris/mesh).
        KITE_API static bool PackGPUBVHBlob(const StaticClusterDAGData& data,
                                            std::vector<uint8_t>& outBlob,
                                            std::string* outError = nullptr,
                                            bool includeExpandedIndices = false);

        /// Crack-free power-of-2 integer grid position quantization / dequantization.
        KITE_API static int32_t QuantizePositionAxis(float coord, int32_t stepShift);
        KITE_API static float DequantizePositionAxis(int32_t originAxis, int32_t deltaAxis, int32_t stepShift);
        KITE_API static glm::vec3 DequantizePosition(const GPUQuantizedClusterHeader& header, const QuantizedClusterVertex& vtx);

        /// Octahedral 8.8 normal codec matching `KiteDecodeOctNormal16` in `ClusterDAGCommon.hlsli`.
        KITE_API static uint16_t EncodeOctNormal16(const glm::vec3& normal);
        KITE_API static glm::vec3 DecodeOctNormal16(uint16_t packed);

        /// 10-bit tangent angle + 1-bit handedness codec in the orthonormal basis of `decodedNormal`.
        KITE_API static uint32_t EncodeTangentAngleSign(const glm::vec3& decodedNormal,
                                                        const glm::vec3& tangent,
                                                        float handednessSign,
                                                        uint32_t& outSignBit);
        KITE_API static glm::vec4 DecodeTangentAngleSign(const glm::vec3& decodedNormal,
                                                         uint32_t angle10,
                                                         uint32_t signBit);

        KITE_API static QuantizedClusterVertex EncodeQuantizedClusterVertex(const GPUQuantizedClusterHeader& header,
                                                                            const glm::vec3& pos,
                                                                            const glm::vec3& normal,
                                                                            const glm::vec3& tangent,
                                                                            float tangentSign,
                                                                            bool hasTangent,
                                                                            const glm::vec2& uv0,
                                                                            bool isExteriorBoundary);

        KITE_API static void DecodeQuantizedClusterVertex(const GPUQuantizedClusterHeader& header,
                                                          const QuantizedClusterVertex& vtx,
                                                          glm::vec3& outPos,
                                                          glm::vec3& outNormal,
                                                          glm::vec4& outTangent,
                                                          glm::vec2& outUV0,
                                                          bool* outExteriorBoundary = nullptr,
                                                          bool* outHasTangent = nullptr);
    };

} // namespace Kite
