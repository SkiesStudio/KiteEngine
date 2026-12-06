#pragma once

#include <Kite/StaticClusterDAG.hpp>
#include <Kite/AssetSerializer.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace Kite::Detail::ClusterDAG {

    inline constexpr float kTwoPiF = 6.28318530717958647692f;

    struct QuantizedPosKey {
        int64_t X = 0;
        int64_t Y = 0;
        int64_t Z = 0;

        bool operator==(const QuantizedPosKey&) const = default;
        bool operator<(const QuantizedPosKey& o) const {
            return std::tie(X, Y, Z) < std::tie(o.X, o.Y, o.Z);
        }
    };

    struct QuantizedPosKeyHash {
        size_t operator()(const QuantizedPosKey& k) const noexcept {
            uint64_t h = static_cast<uint64_t>(k.X) * 0x9e3779b97f4a7c15ull;
            h ^= static_cast<uint64_t>(k.Y) * 0xbf58476d1ce4e5b9ull;
            h ^= static_cast<uint64_t>(k.Z) * 0x94d049bb133111ebull;
            return static_cast<size_t>(h ^ (h >> 30u));
        }
    };

    struct EdgeKey {
        uint32_t V0 = 0u;
        uint32_t V1 = 0u;

        bool operator==(const EdgeKey&) const = default;
        bool operator<(const EdgeKey& o) const {
            return std::tie(V0, V1) < std::tie(o.V0, o.V1);
        }
    };

    inline uint64_t MakeEdgeKeyU64(uint32_t a, uint32_t b) noexcept {
        const uint32_t lo = (a <= b) ? a : b;
        const uint32_t hi = (a <= b) ? b : a;
        return (static_cast<uint64_t>(lo) << 32u) | static_cast<uint64_t>(hi);
    }

    inline uint64_t HashEdgeU64(uint64_t k) noexcept {
        k ^= (k >> 30u);
        k *= 0xbf58476d1ce4e5b9ull;
        k ^= (k >> 27u);
        k *= 0x94d049bb133111ebull;
        return k ^ (k >> 31u);
    }

    template<typename TValue>
    class FlatEdgeMap {
    public:
        struct Slot {
            uint64_t Key = UINT64_MAX;
            TValue Value{};
        };

        explicit FlatEdgeMap(size_t expectedItems) {
            size_t cap = 64u;
            const size_t minCap = std::max<size_t>(64u, expectedItems * 2u);
            while (cap < minCap) cap <<= 1u;
            m_Mask = cap - 1u;
            m_Slots.resize(cap);
        }

        TValue& FindOrInsert(uint64_t key, bool& outInserted) {
            size_t idx = static_cast<size_t>(HashEdgeU64(key)) & m_Mask;
            for (;;) {
                Slot& s = m_Slots[idx];
                if (s.Key == key) {
                    outInserted = false;
                    return s.Value;
                }
                if (s.Key == UINT64_MAX) {
                    s.Key = key;
                    outInserted = true;
                    return s.Value;
                }
                idx = (idx + 1u) & m_Mask;
            }
        }

    private:
        std::vector<Slot> m_Slots;
        size_t m_Mask = 0u;
    };

    struct SrcEdgeInfo {
        uint32_t Count = 0u;
        uint32_t FirstSlot = UINT32_MAX;
        uint8_t MultiSlot = 0u;
    };

    struct ClusterDAGSectionHeaderV1 {
        char Magic[4] = { 'C', 'D', 'A', 'G' };
        uint32_t SchemaVersion = kStaticClusterDAGSchemaVersionV1;
        uint32_t MeshOptimizerVersion = 0u;
        uint32_t LevelCount = 0u;
        uint32_t MaxVertices = kStaticMeshletDefaultMaxVertices;
        uint32_t MaxTriangles = kStaticMeshletDefaultMaxTriangles;
        uint32_t SourceVertexCount = 0u;
        uint32_t SourceIndexCount = 0u;
        uint8_t SourceGeometryHash[32]{};
        uint8_t ProfileHash[32]{};
        uint32_t MaterialRangeCount = 0u;
        uint32_t NodeCount = 0u;
        uint32_t GroupCount = 0u;
        uint32_t RootNodeCount = 0u;
        uint32_t GroupChildNodeCount = 0u;
        uint32_t GroupParentNodeCount = 0u;
        uint32_t ClusterVertexCount = 0u;
        uint32_t ClusterTriangleByteCount = 0u;
        uint32_t ClusterVertexBoundaryFlagCount = 0u;
        uint32_t LeafSourceTriangleCount = 0u;
        uint32_t Flags = 0u;
        uint32_t Reserved = 0u;
    };
    static_assert(sizeof(ClusterDAGSectionHeaderV1) == 144, "ClusterDAGSectionHeaderV1 must be 144 bytes");

    struct ClusterDAGSectionHeaderV2 {
        ClusterDAGSectionHeaderV1 Base{};
        int32_t QuantizeStepShift = kStaticClusterDAGDefaultQuantizeStepShift;
        uint32_t QuantizedHeaderCount = 0u;
        uint32_t QuantizedVertexCount = 0u;
        uint32_t BVHNodeCount = 0u;
        uint32_t BVHClusterIndexCount = 0u;
        uint32_t RootBVHNodeIndex = 0u;
        uint32_t MaxBVHDepth = 0u;
        uint32_t ReservedV2 = 0u;
    };
    static_assert(sizeof(ClusterDAGSectionHeaderV2) == 176, "ClusterDAGSectionHeaderV2 must be 176 bytes");

    struct ClusterDAGNodeRecordV1 {
        uint64_t StableNodeID = 0ull;
        uint32_t NodeIndex = 0u;
        uint32_t Level = 0u;
        uint32_t MaterialSlot = 0u;
        uint32_t ParentGroupIndex = kStaticClusterDAGInvalidIndex;
        uint32_t ChildGroupIndex = kStaticClusterDAGInvalidIndex;
        uint32_t VertexOffset = 0u;
        uint32_t VertexCount = 0u;
        uint32_t TriangleOffset = 0u;
        uint32_t TriangleCount = 0u;
        uint32_t LeafSourceTriangleOffset = 0u;
        uint32_t Flags = 0u;
        uint32_t LockedExteriorVertexCount = 0u;
        float BoundsMin[3]{};
        float BoundsMax[3]{};
        float SelfSphereCenter[3]{};
        float SelfSphereRadius = 0.0f;
        float SelfError = 0.0f;
        float ParentSphereCenter[3]{};
        float ParentSphereRadius = 0.0f;
        float ParentError = 1e30f;
        float ConeApex[3]{};
        float ConeAxis[3]{};
        float ConeCutoff = 1.0f;
        uint32_t Reserved = 0u;
    };
    static_assert(sizeof(ClusterDAGNodeRecordV1) == 152, "ClusterDAGNodeRecordV1 must be 152 bytes");

    struct ClusterDAGGroupRecordV1 {
        uint64_t StableGroupID = 0ull;
        uint32_t GroupIndex = 0u;
        uint32_t ChildLevel = 0u;
        uint32_t MaterialSlot = 0u;
        uint32_t ChildOffset = 0u;
        uint32_t ChildCount = 0u;
        uint32_t ParentOffset = 0u;
        uint32_t ParentCount = 0u;
        float BoundsSphereCenter[3]{};
        float BoundsSphereRadius = 0.0f;
        float Error = 0.0f;
        uint32_t ExteriorBoundaryEdgeCount = 0u;
        uint32_t Reserved = 0u;
        uint64_t ExteriorBoundaryHash = 0ull;
    };
    static_assert(sizeof(ClusterDAGGroupRecordV1) == 72, "ClusterDAGGroupRecordV1 must be 72 bytes");

    struct alignas(16) GPUBlobHeaderV1 {
        uint32_t Magic = kStaticClusterDAGGPUMagic;
        uint32_t Version = kStaticClusterDAGGPUVersion;
        uint32_t NodeCount = 0u;
        uint32_t GroupCount = 0u;
        uint32_t RootNodeCount = 0u;
        uint32_t LevelCount = 0u;
        uint32_t TotalIndexCount = 0u;
        uint32_t Flags = 0u;
        uint32_t GroupsByteOffset = 0u;
        uint32_t NodesByteOffset = 0u;
        uint32_t GroupMembersByteOffset = 0u;
        uint32_t RootListByteOffset = 0u;
        uint32_t IndicesByteOffset = 0u;
        uint32_t TotalBlobBytes = 0u;
        uint32_t GeometryHashLo = 0u;
        uint32_t GeometryHashHi = 0u;
    };
    static_assert(sizeof(GPUBlobHeaderV1) == 64);

    struct alignas(16) GPUBlobLevelTableV1 {
        uint32_t LevelGroupOffsets[16]{};
        uint32_t LevelGroupCounts[16]{};
    };
    static_assert(sizeof(GPUBlobLevelTableV1) == 128);

    struct alignas(16) GPUBlobGroupV1 {
        glm::vec4 BoundsSphere{ 0.0f };
        float Error = 0.0f;
        uint32_t ChildLevel = 0u;
        uint32_t MaterialSlot = 0u;
        uint32_t Flags = 0u;
        uint32_t ChildOffset = 0u;
        uint32_t ChildCount = 0u;
        uint32_t ParentOffset = 0u;
        uint32_t ParentCount = 0u;
    };
    static_assert(sizeof(GPUBlobGroupV1) == 48);

    struct alignas(16) GPUBlobNodeV1 {
        glm::vec4 SelfSphere{ 0.0f };
        glm::vec4 ParentSphere{ 0.0f };
        glm::vec4 ConeApexAndCutoff{ 0.0f };
        glm::vec4 ConeAxisAndError{ 0.0f };
        glm::uvec4 IndexRangeAndMeta{ 0u };
        glm::uvec4 LinksAndFlags{ 0u };
    };
    static_assert(sizeof(GPUBlobNodeV1) == 96);

    bool IsFiniteVec3(const glm::vec3& v);
    QuantizedPosKey MakePosKey(const glm::vec3& p);
    EdgeKey MakeEdgeKey(uint32_t a, uint32_t b);
    std::vector<EdgeKey> ComputeOddBoundaryEdges(std::span<const uint32_t> indices);
    uint64_t HashEdgeList(std::span<const EdgeKey> edges);
    bool NormalizeAndValidateRanges(const std::vector<StaticMeshMaterialRange>& inputRanges,
                                    uint32_t totalIndexCount,
                                    std::vector<StaticMeshMaterialRange>& outRanges,
                                    std::string* outError);
    void ExpandSphereToEncloseSphere(glm::vec3& ioCenter, float& ioRadius, const glm::vec3& c, float r);
    uint64_t ComputeStableDigestU64(std::string_view tag,
                                    const SHA256Digest& srcHash,
                                    uint32_t a,
                                    uint32_t b,
                                    std::span<const uint32_t> dataU32);
    void BuildClusterBVH(StaticClusterDAGData& data);
    void BuildOrthonormalBasisCPU(const glm::vec3& n, glm::vec3& outB0, glm::vec3& outB1);
    uint32_t AlignUp16U32(uint32_t v);
    uint32_t AlignUp4U32(uint32_t v);
    uint32_t AlignUp(uint32_t v, uint32_t a);
    bool ExtractQuantizedDelta(const QuantizedClusterVertex& v, int32_t& outDX, int32_t& outDY, int32_t& outDZ);
    void PopulateQuantizedClusterData(const KiteMeshSource& source,
                                      StaticClusterDAGData& data,
                                      std::span<const glm::vec3> clusterVertexPosOverrides = {});
    bool SimplifyFoliageGroupPreserveArea(std::span<const glm::vec3> localPositions,
                                         std::span<const float> localAttrs,
                                         size_t attrCount,
                                         std::span<const float> attrWeights,
                                         std::span<const uint32_t> localChildIndices,
                                         std::span<const uint8_t> interGroupLockedMask,
                                         float targetRatio,
                                         float maxAbsError,
                                         float preserveAreaScale,
                                         std::vector<uint32_t>& outSimplifiedIndices,
                                         std::vector<glm::vec3>& outAdjustedPositions,
                                         float& outAbsError);

} // namespace Kite::Detail::ClusterDAG
