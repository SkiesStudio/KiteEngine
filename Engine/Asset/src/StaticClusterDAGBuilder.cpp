#include <Kite/StaticClusterDAG.hpp>
#include <Kite/AssetSerializer.hpp>

#include <meshoptimizer.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace Kite {

    namespace {

        bool IsFiniteVec3(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        struct QuantizedPosKey {
            int64_t X = 0;
            int64_t Y = 0;
            int64_t Z = 0;

            bool operator<(const QuantizedPosKey& o) const {
                return std::tie(X, Y, Z) < std::tie(o.X, o.Y, o.Z);
            }
        };

        QuantizedPosKey MakePosKey(const glm::vec3& p) {
            auto quant = [](float v) -> int64_t {
                const double clean = (std::fabs(static_cast<double>(v)) < 1e-12) ? 0.0 : static_cast<double>(v);
                return static_cast<int64_t>(std::llround(clean * 100000.0));
            };
            return { quant(p.x), quant(p.y), quant(p.z) };
        }

        struct EdgeKey {
            uint32_t V0 = 0u;
            uint32_t V1 = 0u;

            bool operator==(const EdgeKey&) const = default;
            bool operator<(const EdgeKey& o) const {
                return std::tie(V0, V1) < std::tie(o.V0, o.V1);
            }
        };

        struct EdgeKeyHash {
            size_t operator()(const EdgeKey& k) const noexcept {
                const uint64_t combined = (static_cast<uint64_t>(k.V0) << 32u) | static_cast<uint64_t>(k.V1);
                return static_cast<size_t>((combined ^ (combined >> 31u)) * 0x9e3779b97f4a7c15ull);
            }
        };

        EdgeKey MakeEdgeKey(uint32_t a, uint32_t b) {
            return (a <= b) ? EdgeKey{ a, b } : EdgeKey{ b, a };
        }

        std::vector<EdgeKey> ComputeOddBoundaryEdges(std::span<const uint32_t> indices) {
            std::unordered_map<EdgeKey, uint32_t, EdgeKeyHash> counts;
            counts.reserve(indices.size() / 2u);
            for (size_t i = 0u; i + 2u < indices.size(); i += 3u) {
                const uint32_t a = indices[i + 0u];
                const uint32_t b = indices[i + 1u];
                const uint32_t c = indices[i + 2u];
                counts[MakeEdgeKey(a, b)] += 1u;
                counts[MakeEdgeKey(b, c)] += 1u;
                counts[MakeEdgeKey(c, a)] += 1u;
            }
            std::vector<EdgeKey> boundary;
            boundary.reserve(counts.size() / 4u);
            for (const auto& [ek, cnt] : counts) {
                if ((cnt & 1u) != 0u) {
                    boundary.push_back(ek);
                }
            }
            std::sort(boundary.begin(), boundary.end());
            return boundary;
        }

        uint64_t HashEdgeList(std::span<const EdgeKey> edges) {
            uint64_t h = 0xCBF29CE484222325ull;
            for (const EdgeKey& ek : edges) {
                h ^= static_cast<uint64_t>(ek.V0) | (static_cast<uint64_t>(ek.V1) << 32u);
                h *= 0x100000001B3ull;
            }
            return h;
        }

        bool NormalizeAndValidateRanges(const std::vector<StaticMeshMaterialRange>& inputRanges,
                                        uint32_t totalIndexCount,
                                        std::vector<StaticMeshMaterialRange>& outRanges,
                                        std::string* outError) {
            auto fail = [&](std::string msg) {
                if (outError) *outError = std::move(msg);
                return false;
            };
            outRanges.clear();
            if (totalIndexCount == 0u || (totalIndexCount % 3u) != 0u) {
                return fail("Total index count must be a positive multiple of 3");
            }
            if (inputRanges.empty()) {
                outRanges.push_back({ 0u, 0u, totalIndexCount });
                return true;
            }
            outRanges = inputRanges;
            std::sort(outRanges.begin(), outRanges.end(),
                      [](const StaticMeshMaterialRange& a, const StaticMeshMaterialRange& b) {
                          return std::tie(a.IndexOffset, a.MaterialSlot) < std::tie(b.IndexOffset, b.MaterialSlot);
                      });
            uint32_t cursor = 0u;
            for (const auto& r : outRanges) {
                if (r.IndexCount == 0u || (r.IndexOffset % 3u) != 0u || (r.IndexCount % 3u) != 0u) {
                    return fail("Material range offset and count must be positive multiples of 3");
                }
                if (r.IndexOffset != cursor || r.IndexCount > totalIndexCount - r.IndexOffset) {
                    return fail("Material ranges must contiguously partition source indices without gaps or overlap");
                }
                cursor += r.IndexCount;
            }
            if (cursor != totalIndexCount) {
                return fail("Material ranges do not cover the complete index buffer");
            }
            return true;
        }

        void ExpandSphereToEncloseSphere(glm::vec3& ioCenter, float& ioRadius, const glm::vec3& c, float r) {
            if (!IsFiniteVec3(c) || !std::isfinite(r) || r < 0.0f) return;
            const glm::vec3 diff = c - ioCenter;
            const float dist = glm::length(diff);
            if (dist + r <= ioRadius) {
                return;
            }
            if (dist <= 1e-6f) {
                ioRadius = std::max(ioRadius, r) + 1e-5f;
                return;
            }
            const float newRadius = std::max(ioRadius, 0.5f * (ioRadius + dist + r)) + 1e-5f;
            const float shift = std::max(0.0f, newRadius - ioRadius);
            if (shift > 0.0f && dist + r > newRadius) {
                ioCenter += (diff / dist) * (dist + r - newRadius);
            }
            ioRadius = std::max(newRadius, glm::length(c - ioCenter) + r + 1e-5f);
        }

        uint64_t ComputeStableDigestU64(std::string_view tag,
                                        const SHA256Digest& srcHash,
                                        uint32_t a,
                                        uint32_t b,
                                        std::span<const uint32_t> dataU32) {
            SHA256Hasher h;
            h.Update(tag);
            h.Update(srcHash.Bytes.data(), 32u);
            h.UpdateU32(a);
            h.UpdateU32(b);
            if (!dataU32.empty()) {
                h.Update(dataU32.data(), dataU32.size() * sizeof(uint32_t));
            }
            const SHA256Digest d = h.Finalize();
            uint64_t val = 0ull;
            std::memcpy(&val, d.Bytes.data(), sizeof(val));
            return val == 0ull ? 1ull : val;
        }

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
            uint32_t ReservedV2 = 0u;
        };
        static_assert(sizeof(ClusterDAGSectionHeaderV2) == 160, "ClusterDAGSectionHeaderV2 must be 160 bytes");

        constexpr float kTwoPiF = 6.28318530717958647692f;

        void BuildOrthonormalBasisCPU(const glm::vec3& n, glm::vec3& outB0, glm::vec3& outB1) {
            const float s = (n.z >= 0.0f) ? 1.0f : -1.0f;
            const float a = -1.0f / (s + n.z);
            const float b = n.x * n.y * a;
            outB0 = glm::vec3(1.0f + s * n.x * n.x * a, s * b, -s * n.x);
            outB1 = glm::vec3(b, s + n.y * n.y * a, -n.y);
        }

        uint32_t AlignUp16U32(uint32_t v) {
            return (v + 15u) & ~15u;
        }

        uint32_t AlignUp4U32(uint32_t v) {
            return (v + 3u) & ~3u;
        }

        bool ExtractQuantizedDelta(const QuantizedClusterVertex& v, int32_t& outDX, int32_t& outDY, int32_t& outDZ) {
            outDX = static_cast<int32_t>(v.Word0 & 0x3FFFu) - kStaticClusterDAGQuantizedDeltaBias;
            outDY = static_cast<int32_t>((v.Word0 >> 14u) & 0x3FFFu) - kStaticClusterDAGQuantizedDeltaBias;
            outDZ = static_cast<int32_t>(v.Word1 & 0x3FFFu) - kStaticClusterDAGQuantizedDeltaBias;
            return outDX >= kStaticClusterDAGQuantizedDeltaMin && outDX <= kStaticClusterDAGQuantizedDeltaMax &&
                   outDY >= kStaticClusterDAGQuantizedDeltaMin && outDY <= kStaticClusterDAGQuantizedDeltaMax &&
                   outDZ >= kStaticClusterDAGQuantizedDeltaMin && outDZ <= kStaticClusterDAGQuantizedDeltaMax;
        }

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

        // GPU blob structs mirrored verbatim in Engine/Renderer/include/Kite/ClusterDAGData.hpp and ClusterDAGCommon.hlsli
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

        uint32_t AlignUp(uint32_t v, uint32_t a) {
            return (v + (a - 1u)) & ~(a - 1u);
        }

    } // namespace

    void StaticClusterDAGData::BuildNodeExpandedIndices(uint32_t nodeIndex, std::vector<uint32_t>& outIndices) const {
        outIndices.clear();
        if (nodeIndex >= Nodes.size()) return;
        const auto& n = Nodes[nodeIndex];
        outIndices.reserve(static_cast<size_t>(n.TriangleCount) * 3u);
        for (uint32_t t = 0u; t < n.TriangleCount; ++t) {
            const uint32_t tBase = n.TriangleOffset + t * 3u;
            outIndices.push_back(ClusterVertices[n.VertexOffset + ClusterTriangles[tBase + 0u]]);
            outIndices.push_back(ClusterVertices[n.VertexOffset + ClusterTriangles[tBase + 1u]]);
            outIndices.push_back(ClusterVertices[n.VertexOffset + ClusterTriangles[tBase + 2u]]);
        }
    }

    SHA256Digest StaticClusterDAGBuilder::ComputeProfileHash(const StaticClusterDAGProfile& profile) {
        SHA256Hasher h;
        h.Update("KITE_STATIC_CLUSTER_DAG_PROFILE_V1");
        const SHA256Digest baseHash = StaticMeshletBuilder::ComputeProfileHash(profile.BaseMeshletProfile);
        h.Update(baseHash.Bytes.data(), 32u);
        h.UpdateU32(profile.TargetClustersPerGroup);
        uint32_t bits = 0u;
        std::memcpy(&bits, &profile.SimplifyTargetRatio, sizeof(bits));
        h.UpdateU32(bits);
        std::memcpy(&bits, &profile.MaxRelativeError, sizeof(bits));
        h.UpdateU32(bits);
        h.UpdateU32(profile.MaxLevels);
        h.UpdateU32(profile.LockMaterialSeams ? 1u : 0u);
        h.UpdateU32(profile.LockOpenBorders ? 1u : 0u);
        return h.Finalize();
    }

    SHA256Digest StaticClusterDAGBuilder::ComputeSourceGeometryHash(const KiteMeshSource& source) {
        return StaticMeshletBuilder::ComputeSourceGeometryHash(source);
    }

    bool StaticClusterDAGBuilder::Validate(const StaticClusterDAGData& data,
                                           const KiteMeshSource* optionalSource,
                                           std::string* outError) {
        auto fail = [&](std::string msg) {
            if (outError) *outError = std::move(msg);
            return false;
        };

        if (data.SchemaVersion != kStaticClusterDAGSchemaVersionV1 &&
            data.SchemaVersion != kStaticClusterDAGSchemaVersion) {
            return fail("ClusterDAG SchemaVersion mismatch");
        }
        const bool isV2Quantized = (data.SchemaVersion == kStaticClusterDAGSchemaVersion);
        if (isV2Quantized) {
            if (data.QuantizeStepShift < -24 || data.QuantizeStepShift > 16) {
                return fail("ClusterDAG QuantizeStepShift out of range");
            }
            if (data.QuantizedClusterHeaders.size() != data.Nodes.size() ||
                data.QuantizedClusterVertices.size() != data.ClusterVertices.size()) {
                return fail("ClusterDAG v2 quantized header/vertex array sizes mismatch");
            }
        } else {
            if (!data.QuantizedClusterHeaders.empty() || !data.QuantizedClusterVertices.empty()) {
                return fail("ClusterDAG v1 schema cannot carry quantized v2 arrays");
            }
        }
        if (data.MeshOptimizerVersion != GetMeshOptimizerVersion()) {
            return fail("ClusterDAG MeshOptimizerVersion mismatch");
        }
        if (data.MaxVertices < 3u || data.MaxVertices > kStaticMeshletHardMaxVertices ||
            data.MaxTriangles == 0u || data.MaxTriangles > kStaticMeshletHardMaxTriangles) {
            return fail("ClusterDAG cluster limits out of range");
        }
        if (data.SourceVertexCount == 0u || data.SourceIndexCount == 0u || (data.SourceIndexCount % 3u) != 0u) {
            return fail("ClusterDAG source vertex/index counts invalid");
        }
        if (data.LevelCount == 0u || data.LevelCount > kStaticClusterDAGMaxLevels) {
            return fail("ClusterDAG LevelCount out of range");
        }
        if (data.Nodes.empty() || data.RootNodeIndices.empty()) {
            return fail("ClusterDAG Nodes and RootNodeIndices must be non-empty");
        }
        if (data.ClusterVertexBoundaryFlags.size() != data.ClusterVertices.size()) {
            return fail("ClusterVertexBoundaryFlags size mismatch");
        }

        const uint32_t totalSourceTris = data.SourceIndexCount / 3u;
        if (data.LeafSourceTriangleIndices.size() != totalSourceTris) {
            return fail("LeafSourceTriangleIndices count does not match source triangles");
        }

        std::vector<StaticMeshMaterialRange> normRanges;
        if (!NormalizeAndValidateRanges(data.MaterialRanges, data.SourceIndexCount, normRanges, outError)) {
            return false;
        }

        if (optionalSource) {
            if (optionalSource->Vertices.size() != data.SourceVertexCount ||
                optionalSource->Indices.size() != data.SourceIndexCount) {
                return fail("ClusterDAG source counts do not match KiteMeshSource");
            }
            if (ComputeSourceGeometryHash(*optionalSource) != data.SourceGeometryHash) {
                return fail("ClusterDAG SourceGeometryHash does not match KiteMeshSource");
            }
        }

        std::unordered_set<uint64_t> seenNodeIDs;
        seenNodeIDs.reserve(data.Nodes.size());
        std::vector<uint8_t> seenLeafSourceTris(totalSourceTris, 0u);
        uint32_t expectedVOff = 0u;
        uint32_t expectedTOff = 0u;
        uint32_t expectedLeafTriOff = 0u;
        uint32_t leafNodeCount = 0u;
        uint32_t maxNodeLevel = 0u;

        for (uint32_t ni = 0u; ni < static_cast<uint32_t>(data.Nodes.size()); ++ni) {
            const auto& n = data.Nodes[ni];
            if (n.NodeIndex != ni) {
                return fail("ClusterDAG node NodeIndex must equal array ordinal");
            }
            if (n.StableNodeID == 0ull || !seenNodeIDs.insert(n.StableNodeID).second) {
                return fail("ClusterDAG duplicate or zero StableNodeID");
            }
            if (n.Level >= data.LevelCount) {
                return fail("ClusterDAG node Level exceeds LevelCount");
            }
            maxNodeLevel = std::max(maxNodeLevel, n.Level);
            if (n.VertexCount < 3u || n.VertexCount > data.MaxVertices ||
                n.TriangleCount == 0u || n.TriangleCount > data.MaxTriangles) {
                return fail("ClusterDAG node vertex or triangle count violates limits");
            }
            if (n.VertexOffset != expectedVOff ||
                static_cast<uint64_t>(n.VertexOffset) + n.VertexCount > data.ClusterVertices.size()) {
                return fail("ClusterDAG node VertexOffset/VertexCount non-contiguous or out of bounds");
            }
            if (n.TriangleOffset != expectedTOff ||
                static_cast<uint64_t>(n.TriangleOffset) + static_cast<uint64_t>(n.TriangleCount) * 3ull > data.ClusterTriangles.size()) {
                return fail("ClusterDAG node TriangleOffset/TriangleCount non-contiguous or out of bounds");
            }
            expectedVOff += n.VertexCount;
            expectedTOff += n.TriangleCount * 3u;

            if (!IsFiniteVec3(n.BoundsMin) || !IsFiniteVec3(n.BoundsMax) ||
                n.BoundsMin.x > n.BoundsMax.x || n.BoundsMin.y > n.BoundsMax.y || n.BoundsMin.z > n.BoundsMax.z) {
                return fail("ClusterDAG node AABB bounds invalid");
            }
            if (!IsFiniteVec3(n.SelfSphereCenter) || !std::isfinite(n.SelfSphereRadius) || n.SelfSphereRadius < 0.0f ||
                !IsFiniteVec3(n.ParentSphereCenter) || !std::isfinite(n.ParentSphereRadius) || n.ParentSphereRadius < 0.0f ||
                !std::isfinite(n.SelfError) || n.SelfError < 0.0f || !std::isfinite(n.ParentError)) {
                return fail("ClusterDAG node spheres or errors invalid/non-finite");
            }

            if (n.ParentGroupIndex != kStaticClusterDAGInvalidIndex && n.ParentGroupIndex >= data.Groups.size()) {
                return fail("ClusterDAG node ParentGroupIndex out of range");
            }
            if (n.ChildGroupIndex != kStaticClusterDAGInvalidIndex && n.ChildGroupIndex >= data.Groups.size()) {
                return fail("ClusterDAG node ChildGroupIndex out of range");
            }
            if (n.Level == 0u) {
                if (n.ChildGroupIndex != kStaticClusterDAGInvalidIndex) {
                    return fail("ClusterDAG level-0 leaf cannot reference a ChildGroupIndex");
                }
                if (n.LeafSourceTriangleOffset != expectedLeafTriOff ||
                    static_cast<uint64_t>(n.LeafSourceTriangleOffset) + n.TriangleCount > data.LeafSourceTriangleIndices.size()) {
                    return fail("ClusterDAG leaf source triangle range invalid");
                }
                expectedLeafTriOff += n.TriangleCount;
                ++leafNodeCount;
            } else if (n.ChildGroupIndex == kStaticClusterDAGInvalidIndex) {
                return fail("ClusterDAG non-leaf node missing ChildGroupIndex");
            }

            std::unordered_set<uint32_t> localVerts;
            localVerts.reserve(n.VertexCount);
            for (uint32_t lv = 0u; lv < n.VertexCount; ++lv) {
                const uint32_t gv = data.ClusterVertices[n.VertexOffset + lv];
                if (gv >= data.SourceVertexCount) {
                    return fail("ClusterDAG vertex index out of source bounds");
                }
                if (!localVerts.insert(gv).second) {
                    return fail("ClusterDAG node contains duplicate vertex indirection");
                }
            }

            for (uint32_t lt = 0u; lt < n.TriangleCount; ++lt) {
                const uint32_t tBase = n.TriangleOffset + lt * 3u;
                if (data.ClusterTriangles[tBase + 0u] >= n.VertexCount ||
                    data.ClusterTriangles[tBase + 1u] >= n.VertexCount ||
                    data.ClusterTriangles[tBase + 2u] >= n.VertexCount) {
                    return fail("ClusterDAG local triangle index out of node vertex range");
                }
                if (n.Level == 0u) {
                    const uint32_t srcTri = data.LeafSourceTriangleIndices[n.LeafSourceTriangleOffset + lt];
                    if (srcTri >= totalSourceTris) {
                        return fail("ClusterDAG LeafSourceTriangleIndex out of range");
                    }
                    if (seenLeafSourceTris[srcTri] != 0u) {
                        return fail("ClusterDAG source triangle referenced twice by leaves");
                    }
                    seenLeafSourceTris[srcTri] = 1u;

                    const uint32_t idxPos = srcTri * 3u;
                    bool matOk = false;
                    for (const auto& r : normRanges) {
                        if (idxPos >= r.IndexOffset && idxPos + 3u <= r.IndexOffset + r.IndexCount) {
                            matOk = (r.MaterialSlot == n.MaterialSlot);
                            break;
                        }
                    }
                    if (!matOk) {
                        return fail("ClusterDAG leaf MaterialSlot disagrees with material range");
                    }
                }
            }
        }

        if (expectedVOff != data.ClusterVertices.size() ||
            expectedTOff != data.ClusterTriangles.size() ||
            expectedLeafTriOff != data.LeafSourceTriangleIndices.size()) {
            return fail("ClusterDAG vertex/triangle/leaf arrays do not match node descriptors");
        }
        for (uint8_t s : seenLeafSourceTris) {
            if (s == 0u) {
                return fail("ClusterDAG leaves fail to cover all source triangles");
            }
        }

        std::unordered_set<uint64_t> seenGroupIDs;
        seenGroupIDs.reserve(data.Groups.size());
        uint32_t prevChildLevel = 0u;
        uint32_t expectedChildOff = 0u;
        uint32_t expectedParentOff = 0u;

        std::vector<uint32_t> nodeAsChildCount(data.Nodes.size(), 0u);
        std::vector<uint32_t> nodeAsParentCount(data.Nodes.size(), 0u);
        std::vector<uint32_t> tmpExpanded;

        for (uint32_t gi = 0u; gi < static_cast<uint32_t>(data.Groups.size()); ++gi) {
            const auto& g = data.Groups[gi];
            if (g.GroupIndex != gi) {
                return fail("ClusterDAG group GroupIndex must equal array ordinal");
            }
            if (g.StableGroupID == 0ull || !seenGroupIDs.insert(g.StableGroupID).second) {
                return fail("ClusterDAG duplicate or zero StableGroupID");
            }
            if (g.ChildLevel + 1u >= data.LevelCount) {
                return fail("ClusterDAG group ChildLevel out of range");
            }
            if (gi > 0u && g.ChildLevel < prevChildLevel) {
                return fail("ClusterDAG groups must be ordered non-decreasing by ChildLevel");
            }
            prevChildLevel = g.ChildLevel;

            if (g.ChildCount == 0u || g.ParentCount == 0u) {
                return fail("ClusterDAG incomplete group replacement (empty child or parent list)");
            }
            if (g.ChildOffset != expectedChildOff ||
                static_cast<uint64_t>(g.ChildOffset) + g.ChildCount > data.GroupChildNodes.size() ||
                g.ParentOffset != expectedParentOff ||
                static_cast<uint64_t>(g.ParentOffset) + g.ParentCount > data.GroupParentNodes.size()) {
                return fail("ClusterDAG group child/parent node slice invalid");
            }
            expectedChildOff += g.ChildCount;
            expectedParentOff += g.ParentCount;

            if (!IsFiniteVec3(g.BoundsSphereCenter) || !std::isfinite(g.BoundsSphereRadius) || g.BoundsSphereRadius < 0.0f ||
                !std::isfinite(g.Error) || g.Error <= 0.0f) {
                return fail("ClusterDAG group sphere or error invalid");
            }

            std::vector<uint32_t> groupChildIndices;
            std::vector<uint32_t> groupParentIndices;

            for (uint32_t c = 0u; c < g.ChildCount; ++c) {
                const uint32_t cNodeIdx = data.GroupChildNodes[g.ChildOffset + c];
                if (cNodeIdx >= data.Nodes.size()) {
                    return fail("ClusterDAG group child node index out of range");
                }
                const auto& cn = data.Nodes[cNodeIdx];
                if (cn.MaterialSlot != g.MaterialSlot || cn.Level != g.ChildLevel) {
                    return fail("ClusterDAG group child level or material slot mismatch");
                }
                if (cn.ParentGroupIndex != g.GroupIndex) {
                    return fail("ClusterDAG incomplete group: child ParentGroupIndex mismatch");
                }
                nodeAsChildCount[cNodeIdx] += 1u;
                if (nodeAsChildCount[cNodeIdx] > 1u) {
                    return fail("ClusterDAG node claimed as child by multiple groups (DAG cycle/overlap)");
                }
                if (!(g.Error > cn.SelfError)) {
                    return fail("ClusterDAG non-monotonic group error vs child SelfError");
                }
                if (glm::length(cn.SelfSphereCenter - g.BoundsSphereCenter) + cn.SelfSphereRadius > g.BoundsSphereRadius + 2e-3f) {
                    return fail("ClusterDAG group BoundsSphere fails to conservatively enclose child SelfSphere");
                }
                if (glm::length(cn.ParentSphereCenter - g.BoundsSphereCenter) > 1e-4f ||
                    std::fabs(cn.ParentSphereRadius - g.BoundsSphereRadius) > 1e-4f ||
                    std::fabs(cn.ParentError - g.Error) > 1e-4f) {
                    return fail("ClusterDAG child ParentSphere/ParentError disagrees with group");
                }
                data.BuildNodeExpandedIndices(cNodeIdx, tmpExpanded);
                groupChildIndices.insert(groupChildIndices.end(), tmpExpanded.begin(), tmpExpanded.end());
            }

            for (uint32_t p = 0u; p < g.ParentCount; ++p) {
                const uint32_t pNodeIdx = data.GroupParentNodes[g.ParentOffset + p];
                if (pNodeIdx >= data.Nodes.size()) {
                    return fail("ClusterDAG group parent node index out of range");
                }
                const auto& pn = data.Nodes[pNodeIdx];
                if (pn.MaterialSlot != g.MaterialSlot || pn.Level != g.ChildLevel + 1u) {
                    return fail("ClusterDAG group parent level or material slot mismatch");
                }
                if (pn.ChildGroupIndex != g.GroupIndex) {
                    return fail("ClusterDAG incomplete group: parent ChildGroupIndex mismatch");
                }
                nodeAsParentCount[pNodeIdx] += 1u;
                if (nodeAsParentCount[pNodeIdx] > 1u) {
                    return fail("ClusterDAG node claimed as parent by multiple groups");
                }
                if (glm::length(pn.SelfSphereCenter - g.BoundsSphereCenter) > 1e-4f ||
                    std::fabs(pn.SelfSphereRadius - g.BoundsSphereRadius) > 1e-4f ||
                    std::fabs(pn.SelfError - g.Error) > 1e-4f) {
                    return fail("ClusterDAG parent SelfSphere/SelfError disagrees with group");
                }
                data.BuildNodeExpandedIndices(pNodeIdx, tmpExpanded);
                groupParentIndices.insert(groupParentIndices.end(), tmpExpanded.begin(), tmpExpanded.end());
            }

            // Seam invariant: group's exterior boundary edges must match identically across replacement
            const std::vector<EdgeKey> childBoundary = ComputeOddBoundaryEdges(groupChildIndices);
            const std::vector<EdgeKey> parentBoundary = ComputeOddBoundaryEdges(groupParentIndices);
            if (childBoundary != parentBoundary) {
                return fail("ClusterDAG broken seam: group parent/child exterior boundary loops do not match");
            }
            if (g.ExteriorBoundaryEdgeCount != static_cast<uint32_t>(childBoundary.size()) ||
                g.ExteriorBoundaryHash != HashEdgeList(childBoundary)) {
                return fail("ClusterDAG group exterior boundary metadata mismatch");
            }
        }

        if (expectedChildOff != data.GroupChildNodes.size() || expectedParentOff != data.GroupParentNodes.size()) {
            return fail("ClusterDAG GroupChildNodes/GroupParentNodes trailing data");
        }

        // Verify roots + cycle-free complete cut down to all Level-0 leaves
        std::vector<uint8_t> nodeVisitState(data.Nodes.size(), 0u); // 0=unvisited, 1=visiting, 2=done
        std::vector<uint8_t> groupExpanded(data.Groups.size(), 0u);
        uint32_t visitedLeaves = 0u;

        std::function<bool(uint32_t)> dfsVisit = [&](uint32_t ni) -> bool {
            if (ni >= data.Nodes.size()) return fail("ClusterDAG root node out of range");
            if (nodeVisitState[ni] == 1u) return fail("ClusterDAG cycle detected in node graph");
            if (nodeVisitState[ni] == 2u) return fail("ClusterDAG overlapping cut: node reachable twice from roots");
            nodeVisitState[ni] = 1u;
            const auto& n = data.Nodes[ni];
            if (n.Level == 0u) {
                ++visitedLeaves;
            } else {
                const uint32_t cg = n.ChildGroupIndex;
                if (cg >= data.Groups.size()) return fail("ClusterDAG ChildGroupIndex out of range");
                if (groupExpanded[cg] == 0u) {
                    groupExpanded[cg] = 1u;
                    const auto& g = data.Groups[cg];
                    for (uint32_t c = 0u; c < g.ChildCount; ++c) {
                        if (!dfsVisit(data.GroupChildNodes[g.ChildOffset + c])) return false;
                    }
                }
            }
            nodeVisitState[ni] = 2u;
            return true;
        };

        for (uint32_t ri : data.RootNodeIndices) {
            if (ri >= data.Nodes.size()) {
                return fail("ClusterDAG RootNodeIndex out of range");
            }
            if (data.Nodes[ri].ParentGroupIndex != kStaticClusterDAGInvalidIndex) {
                return fail("ClusterDAG root node cannot have ParentGroupIndex");
            }
            if (!dfsVisit(ri)) {
                return false;
            }
        }
        for (uint32_t ni = 0u; ni < static_cast<uint32_t>(data.Nodes.size()); ++ni) {
            if (nodeVisitState[ni] == 0u) {
                return fail("ClusterDAG unreachable node / broken coverage from roots");
            }
        }
        if (visitedLeaves != leafNodeCount) {
            return fail("ClusterDAG root expansion failed to reach every leaf node");
        }
        if (isV2Quantized) {
            std::vector<int32_t> expectedGrid(static_cast<size_t>(data.SourceVertexCount) * 3ull, 0);
            std::vector<uint8_t> seenGrid(data.SourceVertexCount, 0u);
            const double posTol = static_cast<double>(std::ldexp(1.0f, data.QuantizeStepShift)) * 0.5 + 1e-4;
            for (uint32_t ni = 0u; ni < static_cast<uint32_t>(data.Nodes.size()); ++ni) {
                const auto& n = data.Nodes[ni];
                const auto& ch = data.QuantizedClusterHeaders[ni];
                if (ch.QuantizeStepShift != data.QuantizeStepShift ||
                    ch.VertexCount != n.VertexCount ||
                    ch.TriangleCount != n.TriangleCount ||
                    ch.OriginX != n.QuantizedOrigin[0] ||
                    ch.OriginY != n.QuantizedOrigin[1] ||
                    ch.OriginZ != n.QuantizedOrigin[2]) {
                    return fail("ClusterDAG v2 node quantized header metadata mismatch");
                }
                for (uint32_t lv = 0u; lv < n.VertexCount; ++lv) {
                    const uint32_t gv = data.ClusterVertices[n.VertexOffset + lv];
                    const auto& qv = data.QuantizedClusterVertices[n.VertexOffset + lv];
                    int32_t dx = 0, dy = 0, dz = 0;
                    if (!ExtractQuantizedDelta(qv, dx, dy, dz)) {
                        return fail("ClusterDAG v2 quantized position delta out of 14-bit range");
                    }
                    const int64_t gx64 = static_cast<int64_t>(ch.OriginX) + static_cast<int64_t>(dx);
                    const int64_t gy64 = static_cast<int64_t>(ch.OriginY) + static_cast<int64_t>(dy);
                    const int64_t gz64 = static_cast<int64_t>(ch.OriginZ) + static_cast<int64_t>(dz);
                    const int32_t gx = static_cast<int32_t>(gx64);
                    const int32_t gy = static_cast<int32_t>(gy64);
                    const int32_t gz = static_cast<int32_t>(gz64);
                    if (seenGrid[gv] == 0u) {
                        seenGrid[gv] = 1u;
                        expectedGrid[gv * 3u + 0u] = gx;
                        expectedGrid[gv * 3u + 1u] = gy;
                        expectedGrid[gv * 3u + 2u] = gz;
                    } else if (expectedGrid[gv * 3u + 0u] != gx ||
                               expectedGrid[gv * 3u + 1u] != gy ||
                               expectedGrid[gv * 3u + 2u] != gz) {
                        return fail("ClusterDAG v2 seam-locked quantized position mismatch across clusters");
                    }
                    if (optionalSource) {
                        const glm::vec3 decPos = DequantizePosition(ch, qv);
                        const glm::vec3& srcPos = optionalSource->Vertices[gv];
                        if (std::fabs(decPos.x - srcPos.x) > posTol ||
                            std::fabs(decPos.y - srcPos.y) > posTol ||
                            std::fabs(decPos.z - srcPos.z) > posTol) {
                            return fail("ClusterDAG v2 dequantized position exceeds quantization tolerance");
                        }
                    }
                }
            }
        }
        (void)maxNodeLevel;
        return true;
    }

    StaticClusterDAGBuildResult StaticClusterDAGBuilder::Build(
        const KiteMeshSource& source,
        const StaticClusterDAGProfile& profile,
        const std::vector<StaticMeshMaterialRange>& materialRanges,
        const std::vector<uint8_t>& lockedVertexMask) {
        StaticClusterDAGBuildResult result;
        auto fail = [&](std::string msg) -> StaticClusterDAGBuildResult {
            result.Success = false;
            result.ErrorMessage = std::move(msg);
            return result;
        };

        const StaticMeshletBuildResult flatBuild = StaticMeshletBuilder::Build(
            source, profile.BaseMeshletProfile, materialRanges, lockedVertexMask);
        if (!flatBuild.Success) {
            return fail("ClusterDAG flat meshlet base build failed: " + flatBuild.ErrorMessage);
        }

        const uint32_t vertexCount = static_cast<uint32_t>(source.Vertices.size());
        const uint32_t indexCount = static_cast<uint32_t>(source.Indices.size());
        const uint32_t targetGroupSize = std::clamp(profile.TargetClustersPerGroup, 2u, 8u);
        const float targetRatio = std::clamp(profile.SimplifyTargetRatio, 0.25f, 0.85f);
        const float maxRelError = std::clamp(profile.MaxRelativeError, 0.001f, 1.0f);
        const uint32_t maxLevels = std::clamp(profile.MaxLevels, 1u, kStaticClusterDAGMaxLevels);

        glm::vec3 meshMin(std::numeric_limits<float>::max());
        glm::vec3 meshMax(std::numeric_limits<float>::lowest());
        for (const auto& p : source.Vertices) {
            meshMin = glm::min(meshMin, p);
            meshMax = glm::max(meshMax, p);
        }
        const float meshExtent = std::max(1e-4f, glm::length(meshMax - meshMin));
        const float maxAbsError = meshExtent * maxRelError;

        StaticClusterDAGData data;
        data.SchemaVersion = kStaticClusterDAGSchemaVersion;
        data.MeshOptimizerVersion = GetMeshOptimizerVersion();
        data.MaxVertices = profile.BaseMeshletProfile.MaxVertices;
        data.MaxTriangles = profile.BaseMeshletProfile.MaxTriangles;
        data.SourceVertexCount = vertexCount;
        data.SourceIndexCount = indexCount;
        data.SourceGeometryHash = ComputeSourceGeometryHash(source);
        data.ProfileHash = ComputeProfileHash(profile);
        data.MaterialRanges = flatBuild.Data.MaterialRanges;

        // Global exterior vertex/position locks (open borders, material seams, caller locks)
        std::vector<uint8_t> globalLockedVerts(vertexCount, 0u);
        if (!lockedVertexMask.empty()) {
            for (uint32_t v = 0u; v < vertexCount; ++v) {
                if (lockedVertexMask[v] != 0u) globalLockedVerts[v] = 1u;
            }
        }
        {
            std::unordered_map<EdgeKey, std::pair<uint32_t, std::set<uint32_t>>, EdgeKeyHash> srcEdgeInfo;
            srcEdgeInfo.reserve(indexCount / 2u);
            for (const auto& r : data.MaterialRanges) {
                for (uint32_t p = r.IndexOffset; p < r.IndexOffset + r.IndexCount; p += 3u) {
                    const uint32_t a = source.Indices[p + 0u];
                    const uint32_t b = source.Indices[p + 1u];
                    const uint32_t c = source.Indices[p + 2u];
                    const EdgeKey edges[3] = { MakeEdgeKey(a, b), MakeEdgeKey(b, c), MakeEdgeKey(c, a) };
                    for (const auto& ek : edges) {
                        auto& entry = srcEdgeInfo[ek];
                        entry.first += 1u;
                        entry.second.insert(r.MaterialSlot);
                    }
                }
            }
            for (const auto& [ek, info] : srcEdgeInfo) {
                if ((profile.LockOpenBorders && info.first == 1u) ||
                    (profile.LockMaterialSeams && info.second.size() > 1u)) {
                    globalLockedVerts[ek.V0] = 1u;
                    globalLockedVerts[ek.V1] = 1u;
                }
            }
            if (profile.LockMaterialSeams && data.MaterialRanges.size() > 1u) {
                std::map<QuantizedPosKey, std::pair<uint32_t, bool>> posSlots;
                for (const auto& r : data.MaterialRanges) {
                    for (uint32_t p = r.IndexOffset; p < r.IndexOffset + r.IndexCount; ++p) {
                        const uint32_t v = source.Indices[p];
                        const QuantizedPosKey pk = MakePosKey(source.Vertices[v]);
                        auto [it, ins] = posSlots.emplace(pk, std::make_pair(r.MaterialSlot, false));
                        if (!ins && it->second.first != r.MaterialSlot) {
                            it->second.second = true;
                        }
                    }
                }
                for (uint32_t v = 0u; v < vertexCount; ++v) {
                    const auto it = posSlots.find(MakePosKey(source.Vertices[v]));
                    if (it != posSlots.end() && it->second.second) {
                        globalLockedVerts[v] = 1u;
                    }
                }
            }
        }
        std::set<QuantizedPosKey> globalLockedPosKeys;
        for (uint32_t v = 0u; v < vertexCount; ++v) {
            if (globalLockedVerts[v] != 0u) {
                globalLockedPosKeys.insert(MakePosKey(source.Vertices[v]));
            }
        }

        // Convert Level-0 flat meshlets into Level-0 DAG leaf nodes grouped by MaterialSlot.
        std::map<uint32_t, std::vector<uint32_t>> level0BySlot;
        for (size_t i = 0u; i < flatBuild.Data.Meshlets.size(); ++i) {
            const auto& ml = flatBuild.Data.Meshlets[i];
            StaticClusterDAGNode node{};
            node.NodeIndex = static_cast<uint32_t>(data.Nodes.size());
            node.Level = 0u;
            node.MaterialSlot = ml.MaterialSlot;
            node.ParentGroupIndex = kStaticClusterDAGInvalidIndex;
            node.ChildGroupIndex = kStaticClusterDAGInvalidIndex;
            node.VertexOffset = static_cast<uint32_t>(data.ClusterVertices.size());
            node.VertexCount = ml.VertexCount;
            node.TriangleOffset = static_cast<uint32_t>(data.ClusterTriangles.size());
            node.TriangleCount = ml.TriangleCount;
            node.LeafSourceTriangleOffset = static_cast<uint32_t>(data.LeafSourceTriangleIndices.size());
            node.Flags = ml.Flags;
            node.BoundsMin = ml.BoundsMin;
            node.BoundsMax = ml.BoundsMax;
            node.SelfSphereCenter = ml.BoundingSphereCenter;
            node.SelfSphereRadius = ml.BoundingSphereRadius;
            node.SelfError = 0.0f;
            node.ParentSphereCenter = ml.BoundingSphereCenter;
            node.ParentSphereRadius = ml.BoundingSphereRadius;
            node.ParentError = 1e30f;
            node.ConeApex = ml.ConeApex;
            node.ConeAxis = ml.ConeAxis;
            node.ConeCutoff = ml.ConeCutoff;

            for (uint32_t lv = 0u; lv < ml.VertexCount; ++lv) {
                data.ClusterVertices.push_back(flatBuild.Data.MeshletVertices[ml.VertexOffset + lv]);
                data.ClusterVertexBoundaryFlags.push_back(flatBuild.Data.MeshletVertexBoundaryFlags[ml.VertexOffset + lv]);
            }
            for (uint32_t lt = 0u; lt < ml.TriangleCount; ++lt) {
                const uint32_t tb = ml.TriangleOffset + lt * 3u;
                data.ClusterTriangles.push_back(flatBuild.Data.MeshletTriangles[tb + 0u]);
                data.ClusterTriangles.push_back(flatBuild.Data.MeshletTriangles[tb + 1u]);
                data.ClusterTriangles.push_back(flatBuild.Data.MeshletTriangles[tb + 2u]);
                data.LeafSourceTriangleIndices.push_back(flatBuild.Data.SourceTriangleIndices[ml.SourceTriangleOffset + lt]);
            }
            node.StableNodeID = ml.StableClusterID != 0ull
                ? ml.StableClusterID
                : ComputeStableDigestU64("KITE_CDAG_NODE_L0", data.SourceGeometryHash, node.MaterialSlot, node.NodeIndex, {});

            data.Nodes.push_back(node);
            level0BySlot[node.MaterialSlot].push_back(node.NodeIndex);
        }

        // Optional vertex attribute buffer (normals + UVs) for meshopt_simplifyWithAttributes
        const bool hasNormals = (source.Normals.size() == vertexCount);
        const bool hasUVs = (source.UVs.size() == vertexCount);
        const size_t attrCount = (hasNormals ? 3u : 0u) + (hasUVs ? 2u : 0u);
        std::vector<float> attrBuffer;
        std::vector<float> attrWeights;
        if (attrCount > 0u) {
            attrBuffer.resize(static_cast<size_t>(vertexCount) * attrCount, 0.0f);
            for (uint32_t v = 0u; v < vertexCount; ++v) {
                float* dst = attrBuffer.data() + static_cast<size_t>(v) * attrCount;
                size_t off = 0u;
                if (hasNormals) {
                    dst[off++] = source.Normals[v].x;
                    dst[off++] = source.Normals[v].y;
                    dst[off++] = source.Normals[v].z;
                }
                if (hasUVs) {
                    dst[off++] = source.UVs[v].x;
                    dst[off++] = source.UVs[v].y;
                }
            }
            if (hasNormals) {
                attrWeights.push_back(0.5f);
                attrWeights.push_back(0.5f);
                attrWeights.push_back(0.5f);
            }
            if (hasUVs) {
                attrWeights.push_back(0.25f);
                attrWeights.push_back(0.25f);
            }
        }

        struct PendingGroupWork {
            uint32_t MaterialSlot = 0u;
            uint32_t ChildLevel = 0u;
            std::vector<uint32_t> Members;
        };

        // Level-synchronous bottom-up hierarchy across all material slots so Groups remain sorted by ChildLevel
        std::map<uint32_t, std::vector<uint32_t>> activeBySlot = level0BySlot;
        std::vector<uint32_t> tmpIndices;
        uint32_t maxBuiltLevel = 0u;

        for (uint32_t level = 0u; level + 1u < maxLevels; ++level) {
            std::vector<PendingGroupWork> levelGroups;
            std::map<uint32_t, std::vector<uint8_t>> slotLevelSharedLocks;
            std::map<uint32_t, std::set<QuantizedPosKey>> slotLevelSharedPosLocks;

            for (auto& [slot, activeNodes] : activeBySlot) {
                if (activeNodes.size() <= 1u) continue;

                std::vector<uint32_t> concatIndices;
                std::vector<uint32_t> clusterIndexCounts;
                clusterIndexCounts.reserve(activeNodes.size());
                for (uint32_t ni : activeNodes) {
                    data.BuildNodeExpandedIndices(ni, tmpIndices);
                    concatIndices.insert(concatIndices.end(), tmpIndices.begin(), tmpIndices.end());
                    clusterIndexCounts.push_back(static_cast<uint32_t>(tmpIndices.size()));
                }

                std::vector<unsigned int> partIds(activeNodes.size(), 0u);
                const size_t partCount = meshopt_partitionClusters(
                    partIds.data(),
                    concatIndices.data(),
                    concatIndices.size(),
                    clusterIndexCounts.data(),
                    activeNodes.size(),
                    &source.Vertices[0].x,
                    vertexCount,
                    sizeof(glm::vec3),
                    targetGroupSize);

                std::map<unsigned int, std::vector<uint32_t>> grouped;
                for (size_t i = 0u; i < activeNodes.size(); ++i) {
                    grouped[partIds[i]].push_back(activeNodes[i]);
                }
                (void)partCount;

                std::vector<std::vector<uint32_t>> orderedGroups;
                orderedGroups.reserve(grouped.size());
                for (auto& [pid, members] : grouped) {
                    std::sort(members.begin(), members.end());
                    orderedGroups.push_back(std::move(members));
                }
                std::sort(orderedGroups.begin(), orderedGroups.end(),
                          [](const auto& a, const auto& b) { return a.front() < b.front(); });

                // Merge any singleton group into an adjacent group (< 8 nodes) if they share a vertex
                if (orderedGroups.size() > 1u) {
                    std::vector<std::unordered_set<uint32_t>> groupVertSets(orderedGroups.size());
                    for (size_t gi = 0u; gi < orderedGroups.size(); ++gi) {
                        for (uint32_t ni : orderedGroups[gi]) {
                            const auto& n = data.Nodes[ni];
                            for (uint32_t lv = 0u; lv < n.VertexCount; ++lv) {
                                groupVertSets[gi].insert(data.ClusterVertices[n.VertexOffset + lv]);
                            }
                        }
                    }
                    for (size_t gi = 0u; gi < orderedGroups.size(); ++gi) {
                        if (orderedGroups[gi].size() != 1u) continue;
                        size_t bestTarget = orderedGroups.size();
                        for (size_t gj = 0u; gj < orderedGroups.size(); ++gj) {
                            if (gi == gj || orderedGroups[gj].empty() || orderedGroups[gj].size() >= 8u) continue;
                            bool touches = false;
                            for (uint32_t v : groupVertSets[gi]) {
                                if (groupVertSets[gj].count(v) != 0u) {
                                    touches = true;
                                    break;
                                }
                            }
                            if (touches && (bestTarget == orderedGroups.size() ||
                                            orderedGroups[gj].size() < orderedGroups[bestTarget].size())) {
                                bestTarget = gj;
                            }
                        }
                        if (bestTarget < orderedGroups.size()) {
                            orderedGroups[bestTarget].push_back(orderedGroups[gi][0]);
                            std::sort(orderedGroups[bestTarget].begin(), orderedGroups[bestTarget].end());
                            groupVertSets[bestTarget].insert(groupVertSets[gi].begin(), groupVertSets[gi].end());
                            orderedGroups[gi].clear();
                        }
                    }
                    orderedGroups.erase(
                        std::remove_if(orderedGroups.begin(), orderedGroups.end(),
                                       [](const auto& g) { return g.empty(); }),
                        orderedGroups.end());
                    std::sort(orderedGroups.begin(), orderedGroups.end(),
                              [](const auto& a, const auto& b) { return a.front() < b.front(); });
                }

                // Compute cross-group shared vertices & quantized positions for this material slot at this level
                std::vector<uint32_t> vertGroupOwner(vertexCount, UINT32_MAX);
                std::vector<uint8_t> vertShared(vertexCount, 0u);
                std::map<QuantizedPosKey, uint32_t> posGroupOwner;
                std::set<QuantizedPosKey> posShared;

                for (uint32_t gi = 0u; gi < static_cast<uint32_t>(orderedGroups.size()); ++gi) {
                    for (uint32_t ni : orderedGroups[gi]) {
                        const auto& n = data.Nodes[ni];
                        for (uint32_t lv = 0u; lv < n.VertexCount; ++lv) {
                            const uint32_t gv = data.ClusterVertices[n.VertexOffset + lv];
                            if (vertGroupOwner[gv] == UINT32_MAX) {
                                vertGroupOwner[gv] = gi;
                            } else if (vertGroupOwner[gv] != gi) {
                                vertShared[gv] = 1u;
                            }
                            const QuantizedPosKey pk = MakePosKey(source.Vertices[gv]);
                            auto [it, ins] = posGroupOwner.emplace(pk, gi);
                            if (!ins && it->second != gi) {
                                posShared.insert(pk);
                            }
                        }
                    }
                }
                slotLevelSharedLocks[slot] = std::move(vertShared);
                slotLevelSharedPosLocks[slot] = std::move(posShared);

                for (auto& members : orderedGroups) {
                    if (members.size() >= 2u) {
                        levelGroups.push_back({ slot, level, std::move(members) });
                    }
                }
            }

            if (levelGroups.empty()) {
                break;
            }

            std::map<uint32_t, std::vector<uint32_t>> nextBySlot;
            bool builtAnyGroup = false;

            for (const auto& work : levelGroups) {
                std::vector<uint32_t> childIndices;
                float maxChildSelfError = 0.0f;
                for (uint32_t cIdx : work.Members) {
                    const auto& cn = data.Nodes[cIdx];
                    maxChildSelfError = std::max(maxChildSelfError, cn.SelfError);
                    data.BuildNodeExpandedIndices(cIdx, tmpIndices);
                    childIndices.insert(childIndices.end(), tmpIndices.begin(), tmpIndices.end());
                }
                if (childIndices.size() < 6u) {
                    continue;
                }

                const std::vector<EdgeKey> childBoundaryEdges = ComputeOddBoundaryEdges(childIndices);
                std::vector<uint8_t> vertexLock(vertexCount, 0u);
                const auto& slotShared = slotLevelSharedLocks[work.MaterialSlot];
                const auto& slotPosShared = slotLevelSharedPosLocks[work.MaterialSlot];

                std::set<QuantizedPosKey> localBoundaryPosKeys;
                for (const EdgeKey& ek : childBoundaryEdges) {
                    vertexLock[ek.V0] = meshopt_SimplifyVertex_Lock;
                    vertexLock[ek.V1] = meshopt_SimplifyVertex_Lock;
                    localBoundaryPosKeys.insert(MakePosKey(source.Vertices[ek.V0]));
                    localBoundaryPosKeys.insert(MakePosKey(source.Vertices[ek.V1]));
                }
                for (uint32_t cIdx : work.Members) {
                    const auto& cn = data.Nodes[cIdx];
                    for (uint32_t lv = 0u; lv < cn.VertexCount; ++lv) {
                        const uint32_t gv = data.ClusterVertices[cn.VertexOffset + lv];
                        const QuantizedPosKey pk = MakePosKey(source.Vertices[gv]);
                        if (globalLockedVerts[gv] != 0u ||
                            slotShared[gv] != 0u ||
                            globalLockedPosKeys.count(pk) != 0u ||
                            slotPosShared.count(pk) != 0u ||
                            localBoundaryPosKeys.count(pk) != 0u) {
                            vertexLock[gv] = meshopt_SimplifyVertex_Lock;
                        }
                    }
                }

                const uint32_t simplifyOptions =
                    meshopt_SimplifyLockBorder |
                    meshopt_SimplifySparse |
                    meshopt_SimplifyErrorAbsolute;

                auto trySimplify = [&](float ratio, std::vector<uint32_t>& outSimplified, float& outErr) -> bool {
                    const size_t triCount = childIndices.size() / 3u;
                    const size_t targetTris = std::max<size_t>(1u, static_cast<size_t>(std::floor(static_cast<double>(triCount) * ratio)));
                    const size_t targetIdxCount = std::min(childIndices.size() - 3u, targetTris * 3u);
                    outSimplified.resize(childIndices.size());
                    const size_t outCount = meshopt_simplifyWithAttributes(
                        outSimplified.data(),
                        childIndices.data(),
                        childIndices.size(),
                        &source.Vertices[0].x,
                        vertexCount,
                        sizeof(glm::vec3),
                        attrCount > 0u ? attrBuffer.data() : nullptr,
                        attrCount > 0u ? attrCount * sizeof(float) : 0u,
                        attrCount > 0u ? attrWeights.data() : nullptr,
                        attrCount,
                        vertexLock.data(),
                        targetIdxCount,
                        maxAbsError,
                        simplifyOptions,
                        &outErr);
                    if (outCount == 0u || (outCount % 3u) != 0u || outCount >= childIndices.size()) {
                        return false;
                    }
                    outSimplified.resize(outCount);
                    if (ComputeOddBoundaryEdges(outSimplified) != childBoundaryEdges) {
                        return false;
                    }
                    return true;
                };

                std::vector<uint32_t> simplified;
                float rawAbsErr = 0.0f;
                if (!trySimplify(targetRatio, simplified, rawAbsErr)) {
                    const float mildRatio = std::max(targetRatio, 0.75f);
                    if (!trySimplify(mildRatio, simplified, rawAbsErr)) {
                        continue;
                    }
                }

                const size_t maxParents = meshopt_buildMeshletsBound(
                    simplified.size(), profile.BaseMeshletProfile.MaxVertices, profile.BaseMeshletProfile.MaxTriangles);
                if (maxParents == 0u) continue;

                std::vector<meshopt_Meshlet> pMeshlets(maxParents);
                std::vector<unsigned int> pVerts(std::max<size_t>(simplified.size(), maxParents * profile.BaseMeshletProfile.MaxVertices));
                std::vector<unsigned char> pTris(std::max<size_t>(simplified.size(), maxParents * profile.BaseMeshletProfile.MaxTriangles * 3u));
                const size_t builtParents = meshopt_buildMeshlets(
                    pMeshlets.data(),
                    pVerts.data(),
                    pTris.data(),
                    simplified.data(),
                    simplified.size(),
                    &source.Vertices[0].x,
                    vertexCount,
                    sizeof(glm::vec3),
                    profile.BaseMeshletProfile.MaxVertices,
                    profile.BaseMeshletProfile.MaxTriangles,
                    profile.BaseMeshletProfile.ConeWeight);
                if (builtParents == 0u) continue;

                // Compute conservative group sphere enclosing every child and parent vertex + child SelfSphere
                glm::vec3 gMin(std::numeric_limits<float>::max());
                glm::vec3 gMax(std::numeric_limits<float>::lowest());
                for (uint32_t gv : childIndices) {
                    gMin = glm::min(gMin, source.Vertices[gv]);
                    gMax = glm::max(gMax, source.Vertices[gv]);
                }
                for (uint32_t gv : simplified) {
                    gMin = glm::min(gMin, source.Vertices[gv]);
                    gMax = glm::max(gMax, source.Vertices[gv]);
                }
                glm::vec3 groupCenter = 0.5f * (gMin + gMax);
                float groupRadius = 0.0f;
                for (uint32_t gv : childIndices) {
                    groupRadius = std::max(groupRadius, glm::length(source.Vertices[gv] - groupCenter));
                }
                for (uint32_t gv : simplified) {
                    groupRadius = std::max(groupRadius, glm::length(source.Vertices[gv] - groupCenter));
                }
                groupRadius = groupRadius * (1.0f + 1e-5f) + 1e-5f;
                for (uint32_t cIdx : work.Members) {
                    const auto& cn = data.Nodes[cIdx];
                    ExpandSphereToEncloseSphere(groupCenter, groupRadius, cn.SelfSphereCenter, cn.SelfSphereRadius);
                }

                const float cleanRawErr = std::isfinite(rawAbsErr) && rawAbsErr > 0.0f ? rawAbsErr : 1e-5f;
                const float groupError = std::max(maxChildSelfError + 1e-5f, cleanRawErr);

                const uint32_t groupIndex = static_cast<uint32_t>(data.Groups.size());
                StaticClusterDAGGroup group{};
                group.GroupIndex = groupIndex;
                group.ChildLevel = level;
                group.MaterialSlot = work.MaterialSlot;
                group.ChildOffset = static_cast<uint32_t>(data.GroupChildNodes.size());
                group.ChildCount = static_cast<uint32_t>(work.Members.size());
                group.ParentOffset = static_cast<uint32_t>(data.GroupParentNodes.size());
                group.ParentCount = 0u;
                group.BoundsSphereCenter = groupCenter;
                group.BoundsSphereRadius = groupRadius;
                group.Error = groupError;
                group.ExteriorBoundaryEdgeCount = static_cast<uint32_t>(childBoundaryEdges.size());
                group.ExteriorBoundaryHash = HashEdgeList(childBoundaryEdges);
                group.StableGroupID = ComputeStableDigestU64(
                    "KITE_CDAG_GROUP", data.SourceGeometryHash, group.ChildLevel, group.GroupIndex, work.Members);

                for (uint32_t cIdx : work.Members) {
                    auto& cn = data.Nodes[cIdx];
                    cn.ParentGroupIndex = groupIndex;
                    cn.ParentSphereCenter = groupCenter;
                    cn.ParentSphereRadius = groupRadius;
                    cn.ParentError = groupError;
                    data.GroupChildNodes.push_back(cIdx);
                }

                std::unordered_set<uint32_t> exteriorLockVertSet;
                for (const EdgeKey& ek : childBoundaryEdges) {
                    exteriorLockVertSet.insert(ek.V0);
                    exteriorLockVertSet.insert(ek.V1);
                }

                for (size_t pi = 0u; pi < builtParents; ++pi) {
                    const meshopt_Meshlet& gm = pMeshlets[pi];
                    if (gm.triangle_count == 0u || gm.vertex_count < 3u) continue;

                    unsigned int* vPtr = pVerts.data() + gm.vertex_offset;
                    unsigned char* tPtr = pTris.data() + gm.triangle_offset;
                    if (profile.BaseMeshletProfile.OptimizeMeshletLocality) {
                        meshopt_optimizeMeshlet(vPtr, tPtr, gm.triangle_count, gm.vertex_count);
                    }
                    const meshopt_Bounds bounds = meshopt_computeMeshletBounds(
                        vPtr, tPtr, gm.triangle_count, &source.Vertices[0].x, vertexCount, sizeof(glm::vec3));

                    StaticClusterDAGNode pNode{};
                    pNode.NodeIndex = static_cast<uint32_t>(data.Nodes.size());
                    pNode.Level = level + 1u;
                    pNode.MaterialSlot = work.MaterialSlot;
                    pNode.ParentGroupIndex = kStaticClusterDAGInvalidIndex;
                    pNode.ChildGroupIndex = groupIndex;
                    pNode.VertexOffset = static_cast<uint32_t>(data.ClusterVertices.size());
                    pNode.VertexCount = gm.vertex_count;
                    pNode.TriangleOffset = static_cast<uint32_t>(data.ClusterTriangles.size());
                    pNode.TriangleCount = gm.triangle_count;
                    pNode.LeafSourceTriangleOffset = 0u;
                    pNode.SelfSphereCenter = groupCenter;
                    pNode.SelfSphereRadius = groupRadius;
                    pNode.SelfError = groupError;
                    pNode.ParentSphereCenter = groupCenter;
                    pNode.ParentSphereRadius = groupRadius;
                    pNode.ParentError = 1e30f;

                    glm::vec3 bMin(std::numeric_limits<float>::max());
                    glm::vec3 bMax(std::numeric_limits<float>::lowest());
                    uint32_t lockedExtCount = 0u;
                    for (uint32_t lv = 0u; lv < gm.vertex_count; ++lv) {
                        const uint32_t gv = vPtr[lv];
                        bMin = glm::min(bMin, source.Vertices[gv]);
                        bMax = glm::max(bMax, source.Vertices[gv]);
                        data.ClusterVertices.push_back(gv);
                        uint8_t bf = 0u;
                        if (exteriorLockVertSet.count(gv) != 0u || vertexLock[gv] != 0u) {
                            bf |= kStaticClusterDAGVertexBoundaryExterior;
                            ++lockedExtCount;
                        }
                        if (globalLockedVerts[gv] != 0u) {
                            bf |= kStaticMeshletVertexBoundaryOpenBorder;
                        }
                        data.ClusterVertexBoundaryFlags.push_back(bf);
                    }
                    pNode.LockedExteriorVertexCount = lockedExtCount;
                    pNode.BoundsMin = bMin;
                    pNode.BoundsMax = bMax;
                    pNode.ConeApex = glm::vec3(bounds.cone_apex[0], bounds.cone_apex[1], bounds.cone_apex[2]);
                    pNode.ConeAxis = glm::vec3(bounds.cone_axis[0], bounds.cone_axis[1], bounds.cone_axis[2]);
                    pNode.ConeCutoff = bounds.cone_cutoff;
                    if (std::isfinite(pNode.ConeCutoff) && pNode.ConeCutoff < 0.9999f && glm::length(pNode.ConeAxis) > 0.5f) {
                        pNode.Flags |= kStaticMeshletFlagConeCullable;
                    }
                    for (uint32_t t = 0u; t < gm.triangle_count; ++t) {
                        data.ClusterTriangles.push_back(tPtr[t * 3u + 0u]);
                        data.ClusterTriangles.push_back(tPtr[t * 3u + 1u]);
                        data.ClusterTriangles.push_back(tPtr[t * 3u + 2u]);
                    }
                    std::vector<uint32_t> idSeed = { pNode.Level, pNode.MaterialSlot, groupIndex, gm.vertex_count, gm.triangle_count };
                    idSeed.insert(idSeed.end(), data.ClusterVertices.begin() + pNode.VertexOffset, data.ClusterVertices.end());
                    pNode.StableNodeID = ComputeStableDigestU64(
                        "KITE_CDAG_NODE_PAR", data.SourceGeometryHash, pNode.Level, pNode.NodeIndex, idSeed);

                    data.Nodes.push_back(pNode);
                    data.GroupParentNodes.push_back(pNode.NodeIndex);
                    nextBySlot[work.MaterialSlot].push_back(pNode.NodeIndex);
                    ++group.ParentCount;
                    maxBuiltLevel = std::max(maxBuiltLevel, pNode.Level);
                }

                data.Groups.push_back(group);
                builtAnyGroup = true;
            }

            if (!builtAnyGroup) {
                break;
            }
            activeBySlot = std::move(nextBySlot);
        }

        data.LevelCount = maxBuiltLevel + 1u;
        for (uint32_t ni = 0u; ni < static_cast<uint32_t>(data.Nodes.size()); ++ni) {
            if (data.Nodes[ni].ParentGroupIndex == kStaticClusterDAGInvalidIndex) {
                data.RootNodeIndices.push_back(ni);
            }
        }

        // Compute smooth vertex normals (if absent) and smooth area-weighted vertex tangents across source triangles.
        const bool hasQuantNormals = (source.Normals.size() == vertexCount);
        const bool hasQuantUVs = (source.UVs.size() == vertexCount);
        std::vector<glm::vec3> smoothNormals(vertexCount, glm::vec3(0.0f));
        if (hasQuantNormals) {
            for (size_t vi = 0u; vi < vertexCount; ++vi) {
                const glm::vec3& n = source.Normals[vi];
                const float len2 = glm::dot(n, n);
                smoothNormals[vi] = (len2 > 1e-12f) ? (n / std::sqrt(len2)) : glm::vec3(0.0f, 0.0f, 1.0f);
            }
        } else {
            for (size_t ii = 0u; ii + 2u < source.Indices.size(); ii += 3u) {
                const uint32_t i0 = source.Indices[ii + 0u];
                const uint32_t i1 = source.Indices[ii + 1u];
                const uint32_t i2 = source.Indices[ii + 2u];
                const glm::vec3 fn = glm::cross(source.Vertices[i1] - source.Vertices[i0],
                                                source.Vertices[i2] - source.Vertices[i0]);
                smoothNormals[i0] += fn;
                smoothNormals[i1] += fn;
                smoothNormals[i2] += fn;
            }
            for (size_t vi = 0u; vi < vertexCount; ++vi) {
                const float len2 = glm::dot(smoothNormals[vi], smoothNormals[vi]);
                smoothNormals[vi] = (len2 > 1e-12f) ? (smoothNormals[vi] / std::sqrt(len2)) : glm::vec3(0.0f, 0.0f, 1.0f);
            }
        }

        std::vector<glm::vec3> accumT(vertexCount, glm::vec3(0.0f));
        std::vector<glm::vec3> accumB(vertexCount, glm::vec3(0.0f));
        if (hasQuantUVs) {
            for (size_t ii = 0u; ii + 2u < source.Indices.size(); ii += 3u) {
                const uint32_t i0 = source.Indices[ii + 0u];
                const uint32_t i1 = source.Indices[ii + 1u];
                const uint32_t i2 = source.Indices[ii + 2u];
                const glm::vec3 e1 = source.Vertices[i1] - source.Vertices[i0];
                const glm::vec3 e2 = source.Vertices[i2] - source.Vertices[i0];
                const float area = 0.5f * glm::length(glm::cross(e1, e2));
                const float du1 = source.UVs[i1].x - source.UVs[i0].x;
                const float dv1 = source.UVs[i1].y - source.UVs[i0].y;
                const float du2 = source.UVs[i2].x - source.UVs[i0].x;
                const float dv2 = source.UVs[i2].y - source.UVs[i0].y;
                const float det = du1 * dv2 - du2 * dv1;
                if (area > 1e-10f && std::fabs(det) > 1e-12f) {
                    const float invDet = 1.0f / det;
                    const glm::vec3 tTri = (e1 * dv2 - e2 * dv1) * invDet;
                    const glm::vec3 bTri = (e2 * du1 - e1 * du2) * invDet;
                    const float tLen = glm::length(tTri);
                    const float bLen = glm::length(bTri);
                    if (tLen > 1e-10f) {
                        const glm::vec3 tNorm = (tTri / tLen) * area;
                        accumT[i0] += tNorm;
                        accumT[i1] += tNorm;
                        accumT[i2] += tNorm;
                    }
                    if (bLen > 1e-10f) {
                        const glm::vec3 bNorm = (bTri / bLen) * area;
                        accumB[i0] += bNorm;
                        accumB[i1] += bNorm;
                        accumB[i2] += bNorm;
                    }
                }
            }
        }

        std::vector<glm::vec3> smoothTangents(vertexCount, glm::vec3(1.0f, 0.0f, 0.0f));
        std::vector<float> smoothTangentSigns(vertexCount, 1.0f);
        std::vector<uint8_t> vertexHasTangent(vertexCount, 0u);
        for (size_t vi = 0u; vi < vertexCount; ++vi) {
            const glm::vec3& n = smoothNormals[vi];
            const glm::vec3 tOrtho = accumT[vi] - n * glm::dot(n, accumT[vi]);
            const float tLen2 = glm::dot(tOrtho, tOrtho);
            if (tLen2 > 1e-10f) {
                smoothTangents[vi] = tOrtho / std::sqrt(tLen2);
                smoothTangentSigns[vi] = (glm::dot(glm::cross(n, smoothTangents[vi]), accumB[vi]) < 0.0f) ? -1.0f : 1.0f;
                vertexHasTangent[vi] = 1u;
            } else {
                glm::vec3 b0, b1;
                BuildOrthonormalBasisCPU(n, b0, b1);
                smoothTangents[vi] = b0;
                smoothTangentSigns[vi] = 1.0f;
                vertexHasTangent[vi] = 0u;
            }
        }

        // Select a single mesh-uniform power-of-2 QuantizeStepShift so every vertex across all clusters/LODs
        // lands on the same crack-free global grid and every cluster fits 14-bit biased signed deltas [-8192, 8191].
        double maxAbsCoord = 0.0;
        for (const auto& v : source.Vertices) {
            maxAbsCoord = std::max(maxAbsCoord, static_cast<double>(std::fabs(v.x)));
            maxAbsCoord = std::max(maxAbsCoord, static_cast<double>(std::fabs(v.y)));
            maxAbsCoord = std::max(maxAbsCoord, static_cast<double>(std::fabs(v.z)));
        }
        double maxClusterSpan = 0.0;
        for (const auto& n : data.Nodes) {
            const glm::vec3 span = n.BoundsMax - n.BoundsMin;
            maxClusterSpan = std::max(maxClusterSpan, static_cast<double>(span.x));
            maxClusterSpan = std::max(maxClusterSpan, static_cast<double>(span.y));
            maxClusterSpan = std::max(maxClusterSpan, static_cast<double>(span.z));
        }

        int32_t chosenStepShift = kStaticClusterDAGDefaultQuantizeStepShift;
        while (chosenStepShift < 16) {
            const double invStep = std::ldexp(1.0, -chosenStepShift);
            if (maxClusterSpan * invStep <= 16000.0 && maxAbsCoord * invStep <= 1073741824.0) {
                break;
            }
            ++chosenStepShift;
        }
        data.SchemaVersion = kStaticClusterDAGSchemaVersion;
        data.QuantizeStepShift = chosenStepShift;
        data.QuantizedClusterHeaders.resize(data.Nodes.size());
        data.QuantizedClusterVertices.resize(data.ClusterVertices.size());

        std::vector<int32_t> globalGridX(vertexCount, 0);
        std::vector<int32_t> globalGridY(vertexCount, 0);
        std::vector<int32_t> globalGridZ(vertexCount, 0);
        for (size_t vi = 0u; vi < vertexCount; ++vi) {
            globalGridX[vi] = QuantizePositionAxis(source.Vertices[vi].x, chosenStepShift);
            globalGridY[vi] = QuantizePositionAxis(source.Vertices[vi].y, chosenStepShift);
            globalGridZ[vi] = QuantizePositionAxis(source.Vertices[vi].z, chosenStepShift);
        }

        uint32_t runningVBytes = 0u;
        uint32_t runningTBytes = 0u;
        for (uint32_t ni = 0u; ni < static_cast<uint32_t>(data.Nodes.size()); ++ni) {
            auto& n = data.Nodes[ni];
            int64_t qMinX = std::numeric_limits<int64_t>::max();
            int64_t qMinY = std::numeric_limits<int64_t>::max();
            int64_t qMinZ = std::numeric_limits<int64_t>::max();
            int64_t qMaxX = std::numeric_limits<int64_t>::lowest();
            int64_t qMaxY = std::numeric_limits<int64_t>::lowest();
            int64_t qMaxZ = std::numeric_limits<int64_t>::lowest();
            glm::vec2 uvMin(std::numeric_limits<float>::max());
            glm::vec2 uvMax(std::numeric_limits<float>::lowest());

            for (uint32_t lv = 0u; lv < n.VertexCount; ++lv) {
                const uint32_t gv = data.ClusterVertices[n.VertexOffset + lv];
                qMinX = std::min<int64_t>(qMinX, globalGridX[gv]);
                qMinY = std::min<int64_t>(qMinY, globalGridY[gv]);
                qMinZ = std::min<int64_t>(qMinZ, globalGridZ[gv]);
                qMaxX = std::max<int64_t>(qMaxX, globalGridX[gv]);
                qMaxY = std::max<int64_t>(qMaxY, globalGridY[gv]);
                qMaxZ = std::max<int64_t>(qMaxZ, globalGridZ[gv]);
                const glm::vec2 uv = hasQuantUVs ? source.UVs[gv] : glm::vec2(0.0f);
                uvMin = glm::min(uvMin, uv);
                uvMax = glm::max(uvMax, uv);
            }

            GPUQuantizedClusterHeader ch{};
            ch.OriginX = static_cast<int32_t>((qMinX + qMaxX) / 2);
            ch.OriginY = static_cast<int32_t>((qMinY + qMaxY) / 2);
            ch.OriginZ = static_cast<int32_t>((qMinZ + qMaxZ) / 2);
            ch.QuantizeStepShift = chosenStepShift;
            ch.UVMinX = uvMin.x;
            ch.UVMinY = uvMin.y;
            const glm::vec2 uvSpan = glm::max(uvMax - uvMin, glm::vec2(0.0f));
            ch.UVRangeX = (uvSpan.x > 1e-8f) ? uvSpan.x : 0.0f;
            ch.UVRangeY = (uvSpan.y > 1e-8f) ? uvSpan.y : 0.0f;
            ch.VertexByteOffset = runningVBytes;
            ch.TriangleByteOffset = runningTBytes;
            ch.VertexCount = n.VertexCount;
            ch.TriangleCount = n.TriangleCount;

            runningVBytes += n.VertexCount * static_cast<uint32_t>(sizeof(QuantizedClusterVertex));
            runningTBytes += AlignUp4U32(n.TriangleCount * 3u);

            n.QuantizedOrigin[0] = ch.OriginX;
            n.QuantizedOrigin[1] = ch.OriginY;
            n.QuantizedOrigin[2] = ch.OriginZ;
            n.QuantizedUVMin[0] = ch.UVMinX;
            n.QuantizedUVMin[1] = ch.UVMinY;
            n.QuantizedUVRange[0] = ch.UVRangeX;
            n.QuantizedUVRange[1] = ch.UVRangeY;
            data.QuantizedClusterHeaders[ni] = ch;

            for (uint32_t lv = 0u; lv < n.VertexCount; ++lv) {
                const uint32_t gv = data.ClusterVertices[n.VertexOffset + lv];
                const glm::vec2 uv = hasQuantUVs ? source.UVs[gv] : glm::vec2(0.0f);
                const bool isExterior = (data.ClusterVertexBoundaryFlags[n.VertexOffset + lv] & kStaticClusterDAGVertexBoundaryExterior) != 0u;
                data.QuantizedClusterVertices[n.VertexOffset + lv] = EncodeQuantizedClusterVertex(
                    ch,
                    source.Vertices[gv],
                    smoothNormals[gv],
                    smoothTangents[gv],
                    smoothTangentSigns[gv],
                    vertexHasTangent[gv] != 0u,
                    uv,
                    isExterior);
            }
        }

        std::string valErr;
        if (!Validate(data, &source, &valErr)) {
            return fail("Built ClusterDAG failed validation: " + valErr);
        }

        result.Success = true;
        result.Data = std::move(data);
        result.Diagnostics.push_back(
            "Built ClusterDAG: nodes=" + std::to_string(result.Data.Nodes.size()) +
            ", groups=" + std::to_string(result.Data.Groups.size()) +
            ", roots=" + std::to_string(result.Data.RootNodeIndices.size()) +
            ", levels=" + std::to_string(result.Data.LevelCount));
        return result;
    }

    bool StaticClusterDAGBuilder::SerializeClusterDAGSection(const StaticClusterDAGData& data,
                                                               std::vector<uint8_t>& outBytes,
                                                               std::string* outError) {
        outBytes.clear();
        if (!Validate(data, nullptr, outError)) {
            return false;
        }

        auto appendBytes = [&](const void* src, size_t n) {
            if (n == 0u) return;
            const auto* p = static_cast<const uint8_t*>(src);
            outBytes.insert(outBytes.end(), p, p + n);
        };

        if (data.SchemaVersion == kStaticClusterDAGSchemaVersionV1) {
            ClusterDAGSectionHeaderV1 hdr{};
            hdr.SchemaVersion = kStaticClusterDAGSchemaVersionV1;
            hdr.MeshOptimizerVersion = data.MeshOptimizerVersion;
            hdr.LevelCount = data.LevelCount;
            hdr.MaxVertices = data.MaxVertices;
            hdr.MaxTriangles = data.MaxTriangles;
            hdr.SourceVertexCount = data.SourceVertexCount;
            hdr.SourceIndexCount = data.SourceIndexCount;
            std::memcpy(hdr.SourceGeometryHash, data.SourceGeometryHash.Bytes.data(), 32u);
            std::memcpy(hdr.ProfileHash, data.ProfileHash.Bytes.data(), 32u);
            hdr.MaterialRangeCount = static_cast<uint32_t>(data.MaterialRanges.size());
            hdr.NodeCount = static_cast<uint32_t>(data.Nodes.size());
            hdr.GroupCount = static_cast<uint32_t>(data.Groups.size());
            hdr.RootNodeCount = static_cast<uint32_t>(data.RootNodeIndices.size());
            hdr.GroupChildNodeCount = static_cast<uint32_t>(data.GroupChildNodes.size());
            hdr.GroupParentNodeCount = static_cast<uint32_t>(data.GroupParentNodes.size());
            hdr.ClusterVertexCount = static_cast<uint32_t>(data.ClusterVertices.size());
            hdr.ClusterTriangleByteCount = static_cast<uint32_t>(data.ClusterTriangles.size());
            hdr.ClusterVertexBoundaryFlagCount = static_cast<uint32_t>(data.ClusterVertexBoundaryFlags.size());
            hdr.LeafSourceTriangleCount = static_cast<uint32_t>(data.LeafSourceTriangleIndices.size());
            appendBytes(&hdr, sizeof(hdr));
        } else {
            ClusterDAGSectionHeaderV2 hdr{};
            hdr.Base.SchemaVersion = kStaticClusterDAGSchemaVersion;
            hdr.Base.MeshOptimizerVersion = data.MeshOptimizerVersion;
            hdr.Base.LevelCount = data.LevelCount;
            hdr.Base.MaxVertices = data.MaxVertices;
            hdr.Base.MaxTriangles = data.MaxTriangles;
            hdr.Base.SourceVertexCount = data.SourceVertexCount;
            hdr.Base.SourceIndexCount = data.SourceIndexCount;
            std::memcpy(hdr.Base.SourceGeometryHash, data.SourceGeometryHash.Bytes.data(), 32u);
            std::memcpy(hdr.Base.ProfileHash, data.ProfileHash.Bytes.data(), 32u);
            hdr.Base.MaterialRangeCount = static_cast<uint32_t>(data.MaterialRanges.size());
            hdr.Base.NodeCount = static_cast<uint32_t>(data.Nodes.size());
            hdr.Base.GroupCount = static_cast<uint32_t>(data.Groups.size());
            hdr.Base.RootNodeCount = static_cast<uint32_t>(data.RootNodeIndices.size());
            hdr.Base.GroupChildNodeCount = static_cast<uint32_t>(data.GroupChildNodes.size());
            hdr.Base.GroupParentNodeCount = static_cast<uint32_t>(data.GroupParentNodes.size());
            hdr.Base.ClusterVertexCount = static_cast<uint32_t>(data.ClusterVertices.size());
            hdr.Base.ClusterTriangleByteCount = static_cast<uint32_t>(data.ClusterTriangles.size());
            hdr.Base.ClusterVertexBoundaryFlagCount = static_cast<uint32_t>(data.ClusterVertexBoundaryFlags.size());
            hdr.Base.LeafSourceTriangleCount = static_cast<uint32_t>(data.LeafSourceTriangleIndices.size());
            hdr.QuantizeStepShift = data.QuantizeStepShift;
            hdr.QuantizedHeaderCount = static_cast<uint32_t>(data.QuantizedClusterHeaders.size());
            hdr.QuantizedVertexCount = static_cast<uint32_t>(data.QuantizedClusterVertices.size());
            appendBytes(&hdr, sizeof(hdr));
        }

        appendBytes(data.MaterialRanges.data(), data.MaterialRanges.size() * sizeof(StaticMeshMaterialRange));

        for (const auto& n : data.Nodes) {
            ClusterDAGNodeRecordV1 r{};
            r.StableNodeID = n.StableNodeID;
            r.NodeIndex = n.NodeIndex;
            r.Level = n.Level;
            r.MaterialSlot = n.MaterialSlot;
            r.ParentGroupIndex = n.ParentGroupIndex;
            r.ChildGroupIndex = n.ChildGroupIndex;
            r.VertexOffset = n.VertexOffset;
            r.VertexCount = n.VertexCount;
            r.TriangleOffset = n.TriangleOffset;
            r.TriangleCount = n.TriangleCount;
            r.LeafSourceTriangleOffset = n.LeafSourceTriangleOffset;
            r.Flags = n.Flags;
            r.LockedExteriorVertexCount = n.LockedExteriorVertexCount;
            r.BoundsMin[0] = n.BoundsMin.x; r.BoundsMin[1] = n.BoundsMin.y; r.BoundsMin[2] = n.BoundsMin.z;
            r.BoundsMax[0] = n.BoundsMax.x; r.BoundsMax[1] = n.BoundsMax.y; r.BoundsMax[2] = n.BoundsMax.z;
            r.SelfSphereCenter[0] = n.SelfSphereCenter.x; r.SelfSphereCenter[1] = n.SelfSphereCenter.y; r.SelfSphereCenter[2] = n.SelfSphereCenter.z;
            r.SelfSphereRadius = n.SelfSphereRadius;
            r.SelfError = n.SelfError;
            r.ParentSphereCenter[0] = n.ParentSphereCenter.x; r.ParentSphereCenter[1] = n.ParentSphereCenter.y; r.ParentSphereCenter[2] = n.ParentSphereCenter.z;
            r.ParentSphereRadius = n.ParentSphereRadius;
            r.ParentError = n.ParentError;
            r.ConeApex[0] = n.ConeApex.x; r.ConeApex[1] = n.ConeApex.y; r.ConeApex[2] = n.ConeApex.z;
            r.ConeAxis[0] = n.ConeAxis.x; r.ConeAxis[1] = n.ConeAxis.y; r.ConeAxis[2] = n.ConeAxis.z;
            r.ConeCutoff = n.ConeCutoff;
            appendBytes(&r, sizeof(r));
        }

        for (const auto& g : data.Groups) {
            ClusterDAGGroupRecordV1 r{};
            r.StableGroupID = g.StableGroupID;
            r.GroupIndex = g.GroupIndex;
            r.ChildLevel = g.ChildLevel;
            r.MaterialSlot = g.MaterialSlot;
            r.ChildOffset = g.ChildOffset;
            r.ChildCount = g.ChildCount;
            r.ParentOffset = g.ParentOffset;
            r.ParentCount = g.ParentCount;
            r.BoundsSphereCenter[0] = g.BoundsSphereCenter.x;
            r.BoundsSphereCenter[1] = g.BoundsSphereCenter.y;
            r.BoundsSphereCenter[2] = g.BoundsSphereCenter.z;
            r.BoundsSphereRadius = g.BoundsSphereRadius;
            r.Error = g.Error;
            r.ExteriorBoundaryEdgeCount = g.ExteriorBoundaryEdgeCount;
            r.ExteriorBoundaryHash = g.ExteriorBoundaryHash;
            appendBytes(&r, sizeof(r));
        }

        appendBytes(data.RootNodeIndices.data(), data.RootNodeIndices.size() * sizeof(uint32_t));
        appendBytes(data.GroupChildNodes.data(), data.GroupChildNodes.size() * sizeof(uint32_t));
        appendBytes(data.GroupParentNodes.data(), data.GroupParentNodes.size() * sizeof(uint32_t));
        appendBytes(data.ClusterVertices.data(), data.ClusterVertices.size() * sizeof(uint32_t));
        appendBytes(data.ClusterTriangles.data(), data.ClusterTriangles.size() * sizeof(uint8_t));
        appendBytes(data.ClusterVertexBoundaryFlags.data(), data.ClusterVertexBoundaryFlags.size() * sizeof(uint8_t));
        appendBytes(data.LeafSourceTriangleIndices.data(), data.LeafSourceTriangleIndices.size() * sizeof(uint32_t));
        if (data.SchemaVersion == kStaticClusterDAGSchemaVersion) {
            appendBytes(data.QuantizedClusterHeaders.data(),
                        data.QuantizedClusterHeaders.size() * sizeof(GPUQuantizedClusterHeader));
            appendBytes(data.QuantizedClusterVertices.data(),
                        data.QuantizedClusterVertices.size() * sizeof(QuantizedClusterVertex));
        }
        return true;
    }

    bool StaticClusterDAGBuilder::DeserializeClusterDAGSection(std::span<const uint8_t> bytes,
                                                                 StaticClusterDAGData& outData,
                                                                 std::string* outError) {
        outData = {};
        auto fail = [&](std::string msg) {
            outData = {};
            if (outError) *outError = std::move(msg);
            return false;
        };

        const uint8_t* ptr = bytes.data();
        size_t remaining = bytes.size();
        auto readBytes = [&](void* dst, size_t n) -> bool {
            if (n > remaining) return false;
            if (n > 0u) std::memcpy(dst, ptr, n);
            ptr += n;
            remaining -= n;
            return true;
        };

        ClusterDAGSectionHeaderV2 hdrV2{};
        ClusterDAGSectionHeaderV1& hdr = hdrV2.Base;
        if (!readBytes(&hdr, sizeof(hdr))) {
            return fail("CDAG section smaller than header");
        }
        if (std::memcmp(hdr.Magic, "CDAG", 4) != 0) {
            return fail("CDAG section magic mismatch");
        }
        if (hdr.SchemaVersion != kStaticClusterDAGSchemaVersionV1 &&
            hdr.SchemaVersion != kStaticClusterDAGSchemaVersion) {
            return fail("CDAG schema version mismatch");
        }
        const bool isV2 = (hdr.SchemaVersion == kStaticClusterDAGSchemaVersion);
        if (isV2) {
            const size_t extBytes = sizeof(ClusterDAGSectionHeaderV2) - sizeof(ClusterDAGSectionHeaderV1);
            if (!readBytes(reinterpret_cast<uint8_t*>(&hdrV2) + sizeof(ClusterDAGSectionHeaderV1), extBytes)) {
                return fail("CDAG v2 section smaller than extended header");
            }
            if (hdrV2.QuantizedHeaderCount != hdr.NodeCount ||
                hdrV2.QuantizedVertexCount != hdr.ClusterVertexCount) {
                return fail("CDAG v2 quantized counts mismatch");
            }
        }
        if (hdr.MeshOptimizerVersion != GetMeshOptimizerVersion()) {
            return fail("CDAG meshoptimizer version mismatch");
        }
        if (hdr.Flags != 0u) {
            return fail("CDAG unsupported header flags");
        }
        if (hdr.MaterialRangeCount == 0u || hdr.NodeCount == 0u || hdr.RootNodeCount == 0u ||
            hdr.ClusterVertexCount == 0u || hdr.ClusterTriangleByteCount == 0u ||
            hdr.ClusterVertexBoundaryFlagCount != hdr.ClusterVertexCount ||
            hdr.LeafSourceTriangleCount == 0u) {
            return fail("CDAG section array counts invalid");
        }

        auto checkedMul = [](uint32_t c, size_t s, size_t& out) -> bool {
            if (static_cast<uint64_t>(c) > std::numeric_limits<size_t>::max() / s) return false;
            out = static_cast<size_t>(c) * s;
            return true;
        };
        size_t rangeB = 0u, nodeB = 0u, grpB = 0u, rootB = 0u, gChildB = 0u, gParB = 0u, vB = 0u, tB = 0u, bfB = 0u, ltB = 0u;
        size_t qhB = 0u, qvB = 0u;
        if (!checkedMul(hdr.MaterialRangeCount, sizeof(StaticMeshMaterialRange), rangeB) ||
            !checkedMul(hdr.NodeCount, sizeof(ClusterDAGNodeRecordV1), nodeB) ||
            !checkedMul(hdr.GroupCount, sizeof(ClusterDAGGroupRecordV1), grpB) ||
            !checkedMul(hdr.RootNodeCount, sizeof(uint32_t), rootB) ||
            !checkedMul(hdr.GroupChildNodeCount, sizeof(uint32_t), gChildB) ||
            !checkedMul(hdr.GroupParentNodeCount, sizeof(uint32_t), gParB) ||
            !checkedMul(hdr.ClusterVertexCount, sizeof(uint32_t), vB) ||
            !checkedMul(hdr.ClusterTriangleByteCount, sizeof(uint8_t), tB) ||
            !checkedMul(hdr.ClusterVertexBoundaryFlagCount, sizeof(uint8_t), bfB) ||
            !checkedMul(hdr.LeafSourceTriangleCount, sizeof(uint32_t), ltB) ||
            (isV2 && (!checkedMul(hdrV2.QuantizedHeaderCount, sizeof(GPUQuantizedClusterHeader), qhB) ||
                      !checkedMul(hdrV2.QuantizedVertexCount, sizeof(QuantizedClusterVertex), qvB)))) {
            return fail("CDAG payload byte size overflow");
        }

        size_t totalNeeded = 0u;
        for (size_t p : { rangeB, nodeB, grpB, rootB, gChildB, gParB, vB, tB, bfB, ltB, qhB, qvB }) {
            if (p > std::numeric_limits<size_t>::max() - totalNeeded) return fail("CDAG total payload overflow");
            totalNeeded += p;
        }
        if (totalNeeded != remaining) {
            return fail("CDAG payload size mismatch or truncated");
        }

        outData.SchemaVersion = hdr.SchemaVersion;
        outData.MeshOptimizerVersion = hdr.MeshOptimizerVersion;
        outData.LevelCount = hdr.LevelCount;
        outData.MaxVertices = hdr.MaxVertices;
        outData.MaxTriangles = hdr.MaxTriangles;
        outData.SourceVertexCount = hdr.SourceVertexCount;
        outData.SourceIndexCount = hdr.SourceIndexCount;
        std::memcpy(outData.SourceGeometryHash.Bytes.data(), hdr.SourceGeometryHash, 32u);
        std::memcpy(outData.ProfileHash.Bytes.data(), hdr.ProfileHash, 32u);

        outData.MaterialRanges.resize(hdr.MaterialRangeCount);
        if (!readBytes(outData.MaterialRanges.data(), rangeB)) return fail("CDAG failed reading MaterialRanges");

        outData.Nodes.resize(hdr.NodeCount);
        for (uint32_t i = 0u; i < hdr.NodeCount; ++i) {
            ClusterDAGNodeRecordV1 r{};
            if (!readBytes(&r, sizeof(r))) return fail("CDAG failed reading node record");
            auto& n = outData.Nodes[i];
            n.StableNodeID = r.StableNodeID;
            n.NodeIndex = r.NodeIndex;
            n.Level = r.Level;
            n.MaterialSlot = r.MaterialSlot;
            n.ParentGroupIndex = r.ParentGroupIndex;
            n.ChildGroupIndex = r.ChildGroupIndex;
            n.VertexOffset = r.VertexOffset;
            n.VertexCount = r.VertexCount;
            n.TriangleOffset = r.TriangleOffset;
            n.TriangleCount = r.TriangleCount;
            n.LeafSourceTriangleOffset = r.LeafSourceTriangleOffset;
            n.Flags = r.Flags;
            n.LockedExteriorVertexCount = r.LockedExteriorVertexCount;
            n.BoundsMin = { r.BoundsMin[0], r.BoundsMin[1], r.BoundsMin[2] };
            n.BoundsMax = { r.BoundsMax[0], r.BoundsMax[1], r.BoundsMax[2] };
            n.SelfSphereCenter = { r.SelfSphereCenter[0], r.SelfSphereCenter[1], r.SelfSphereCenter[2] };
            n.SelfSphereRadius = r.SelfSphereRadius;
            n.SelfError = r.SelfError;
            n.ParentSphereCenter = { r.ParentSphereCenter[0], r.ParentSphereCenter[1], r.ParentSphereCenter[2] };
            n.ParentSphereRadius = r.ParentSphereRadius;
            n.ParentError = r.ParentError;
            n.ConeApex = { r.ConeApex[0], r.ConeApex[1], r.ConeApex[2] };
            n.ConeAxis = { r.ConeAxis[0], r.ConeAxis[1], r.ConeAxis[2] };
            n.ConeCutoff = r.ConeCutoff;
        }

        outData.Groups.resize(hdr.GroupCount);
        for (uint32_t i = 0u; i < hdr.GroupCount; ++i) {
            ClusterDAGGroupRecordV1 r{};
            if (!readBytes(&r, sizeof(r))) return fail("CDAG failed reading group record");
            auto& g = outData.Groups[i];
            g.StableGroupID = r.StableGroupID;
            g.GroupIndex = r.GroupIndex;
            g.ChildLevel = r.ChildLevel;
            g.MaterialSlot = r.MaterialSlot;
            g.ChildOffset = r.ChildOffset;
            g.ChildCount = r.ChildCount;
            g.ParentOffset = r.ParentOffset;
            g.ParentCount = r.ParentCount;
            g.BoundsSphereCenter = { r.BoundsSphereCenter[0], r.BoundsSphereCenter[1], r.BoundsSphereCenter[2] };
            g.BoundsSphereRadius = r.BoundsSphereRadius;
            g.Error = r.Error;
            g.ExteriorBoundaryEdgeCount = r.ExteriorBoundaryEdgeCount;
            g.ExteriorBoundaryHash = r.ExteriorBoundaryHash;
        }

        outData.RootNodeIndices.resize(hdr.RootNodeCount);
        outData.GroupChildNodes.resize(hdr.GroupChildNodeCount);
        outData.GroupParentNodes.resize(hdr.GroupParentNodeCount);
        outData.ClusterVertices.resize(hdr.ClusterVertexCount);
        outData.ClusterTriangles.resize(hdr.ClusterTriangleByteCount);
        outData.ClusterVertexBoundaryFlags.resize(hdr.ClusterVertexBoundaryFlagCount);
        outData.LeafSourceTriangleIndices.resize(hdr.LeafSourceTriangleCount);

        if (!readBytes(outData.RootNodeIndices.data(), rootB) ||
            !readBytes(outData.GroupChildNodes.data(), gChildB) ||
            !readBytes(outData.GroupParentNodes.data(), gParB) ||
            !readBytes(outData.ClusterVertices.data(), vB) ||
            !readBytes(outData.ClusterTriangles.data(), tB) ||
            !readBytes(outData.ClusterVertexBoundaryFlags.data(), bfB) ||
            !readBytes(outData.LeafSourceTriangleIndices.data(), ltB)) {
            return fail("CDAG failed reading payload arrays");
        }

        if (isV2) {
            outData.QuantizeStepShift = hdrV2.QuantizeStepShift;
            outData.QuantizedClusterHeaders.resize(hdrV2.QuantizedHeaderCount);
            outData.QuantizedClusterVertices.resize(hdrV2.QuantizedVertexCount);
            if (!readBytes(outData.QuantizedClusterHeaders.data(), qhB) ||
                !readBytes(outData.QuantizedClusterVertices.data(), qvB)) {
                return fail("CDAG v2 failed reading quantized arrays");
            }
            for (uint32_t i = 0u; i < hdr.NodeCount; ++i) {
                const auto& ch = outData.QuantizedClusterHeaders[i];
                auto& n = outData.Nodes[i];
                n.QuantizedOrigin[0] = ch.OriginX;
                n.QuantizedOrigin[1] = ch.OriginY;
                n.QuantizedOrigin[2] = ch.OriginZ;
                n.QuantizedUVMin[0] = ch.UVMinX;
                n.QuantizedUVMin[1] = ch.UVMinY;
                n.QuantizedUVRange[0] = ch.UVRangeX;
                n.QuantizedUVRange[1] = ch.UVRangeY;
            }
        }

        return Validate(outData, nullptr, outError);
    }

    bool StaticClusterDAGBuilder::MakeClusterDAGSectionInput(const StaticClusterDAGData& data,
                                                               SectionedBinaryWriter::SectionInput& outSection,
                                                               std::string* outError) {
        outSection = {};
        std::memcpy(outSection.FourCC, "CDAG", 4);
        outSection.SchemaVersion = data.SchemaVersion;
        outSection.Flags = KTDC_SECTION_OPTIONAL_FALLBACK;
        return SerializeClusterDAGSection(data, outSection.Data, outError);
    }

    int32_t StaticClusterDAGBuilder::QuantizePositionAxis(float coord, int32_t stepShift) {
        const double invStep = std::ldexp(1.0, -stepShift);
        const double scaled = static_cast<double>(coord) * invStep;
        const long long q = std::llround(scaled);
        return static_cast<int32_t>(std::clamp<long long>(
            q,
            static_cast<long long>(std::numeric_limits<int32_t>::min() / 2),
            static_cast<long long>(std::numeric_limits<int32_t>::max() / 2)));
    }

    float StaticClusterDAGBuilder::DequantizePositionAxis(int32_t originAxis, int32_t deltaAxis, int32_t stepShift) {
        const int64_t grid = static_cast<int64_t>(originAxis) + static_cast<int64_t>(deltaAxis);
        return static_cast<float>(grid) * std::ldexp(1.0f, stepShift);
    }

    glm::vec3 StaticClusterDAGBuilder::DequantizePosition(const GPUQuantizedClusterHeader& header,
                                                            const QuantizedClusterVertex& vtx) {
        int32_t dx = 0, dy = 0, dz = 0;
        ExtractQuantizedDelta(vtx, dx, dy, dz);
        return glm::vec3(
            DequantizePositionAxis(header.OriginX, dx, header.QuantizeStepShift),
            DequantizePositionAxis(header.OriginY, dy, header.QuantizeStepShift),
            DequantizePositionAxis(header.OriginZ, dz, header.QuantizeStepShift));
    }

    uint16_t StaticClusterDAGBuilder::EncodeOctNormal16(const glm::vec3& normal) {
        glm::vec3 n = normal;
        const float len2 = glm::dot(n, n);
        n = (len2 > 1e-12f) ? (n / std::sqrt(len2)) : glm::vec3(0.0f, 0.0f, 1.0f);
        const float invL1 = 1.0f / (std::fabs(n.x) + std::fabs(n.y) + std::fabs(n.z));
        float ox = n.x * invL1;
        float oy = n.y * invL1;
        if (n.z < 0.0f) {
            const float wx = (1.0f - std::fabs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
            const float wy = (1.0f - std::fabs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
            ox = wx;
            oy = wy;
        }
        const uint32_t qx = static_cast<uint32_t>(std::clamp(std::lround((ox * 0.5f + 0.5f) * 255.0f), 0l, 255l));
        const uint32_t qy = static_cast<uint32_t>(std::clamp(std::lround((oy * 0.5f + 0.5f) * 255.0f), 0l, 255l));
        return static_cast<uint16_t>(qx | (qy << 8u));
    }

    glm::vec3 StaticClusterDAGBuilder::DecodeOctNormal16(uint16_t packed) {
        const uint32_t ox = packed & 0xFFu;
        const uint32_t oy = (packed >> 8u) & 0xFFu;
        const float fx = static_cast<float>(ox) * (2.0f / 255.0f) - 1.0f;
        const float fy = static_cast<float>(oy) * (2.0f / 255.0f) - 1.0f;
        glm::vec3 n(fx, fy, 1.0f - std::fabs(fx) - std::fabs(fy));
        const float t = std::clamp(-n.z, 0.0f, 1.0f);
        n.x += (n.x >= 0.0f) ? -t : t;
        n.y += (n.y >= 0.0f) ? -t : t;
        const float len2 = glm::dot(n, n);
        return (len2 > 1e-12f) ? (n / std::sqrt(len2)) : glm::vec3(0.0f, 0.0f, 1.0f);
    }

    uint32_t StaticClusterDAGBuilder::EncodeTangentAngleSign(const glm::vec3& decodedNormal,
                                                             const glm::vec3& tangent,
                                                             float handednessSign,
                                                             uint32_t& outSignBit) {
        glm::vec3 b0, b1;
        BuildOrthonormalBasisCPU(decodedNormal, b0, b1);
        glm::vec3 tPerp = tangent - decodedNormal * glm::dot(decodedNormal, tangent);
        const float tLen2 = glm::dot(tPerp, tPerp);
        tPerp = (tLen2 > 1e-12f) ? (tPerp / std::sqrt(tLen2)) : b0;

        float theta = std::atan2(glm::dot(tPerp, b1), glm::dot(tPerp, b0));
        if (theta < 0.0f) {
            theta += kTwoPiF;
        }
        const uint32_t qAngle = static_cast<uint32_t>(std::lround((theta / kTwoPiF) * 1024.0f)) & 0x3FFu;
        outSignBit = (handednessSign < 0.0f) ? 1u : 0u;
        return qAngle;
    }

    glm::vec4 StaticClusterDAGBuilder::DecodeTangentAngleSign(const glm::vec3& decodedNormal,
                                                              uint32_t angle10,
                                                              uint32_t signBit) {
        glm::vec3 b0, b1;
        BuildOrthonormalBasisCPU(decodedNormal, b0, b1);
        const float angle = static_cast<float>(angle10 & 0x3FFu) * (kTwoPiF / 1024.0f);
        const glm::vec3 tangentDir = std::cos(angle) * b0 + std::sin(angle) * b1;
        return glm::vec4(tangentDir, (signBit != 0u) ? -1.0f : 1.0f);
    }

    QuantizedClusterVertex StaticClusterDAGBuilder::EncodeQuantizedClusterVertex(
        const GPUQuantizedClusterHeader& header,
        const glm::vec3& pos,
        const glm::vec3& normal,
        const glm::vec3& tangent,
        float tangentSign,
        bool hasTangent,
        const glm::vec2& uv0,
        bool isExteriorBoundary) {
        const int32_t qx = QuantizePositionAxis(pos.x, header.QuantizeStepShift);
        const int32_t qy = QuantizePositionAxis(pos.y, header.QuantizeStepShift);
        const int32_t qz = QuantizePositionAxis(pos.z, header.QuantizeStepShift);
        const int32_t dx = std::clamp(qx - header.OriginX, kStaticClusterDAGQuantizedDeltaMin, kStaticClusterDAGQuantizedDeltaMax);
        const int32_t dy = std::clamp(qy - header.OriginY, kStaticClusterDAGQuantizedDeltaMin, kStaticClusterDAGQuantizedDeltaMax);
        const int32_t dz = std::clamp(qz - header.OriginZ, kStaticClusterDAGQuantizedDeltaMin, kStaticClusterDAGQuantizedDeltaMax);

        const uint32_t ux = static_cast<uint32_t>(dx + kStaticClusterDAGQuantizedDeltaBias) & 0x3FFFu;
        const uint32_t uy = static_cast<uint32_t>(dy + kStaticClusterDAGQuantizedDeltaBias) & 0x3FFFu;
        const uint32_t uz = static_cast<uint32_t>(dz + kStaticClusterDAGQuantizedDeltaBias) & 0x3FFFu;

        uint32_t flags = 0u;
        if (isExteriorBoundary) {
            flags |= kStaticClusterDAGQVertexFlagExterior;
        }
        if (hasTangent) {
            flags |= kStaticClusterDAGQVertexFlagHasTangent;
        }

        const uint16_t oct16 = EncodeOctNormal16(normal);
        const glm::vec3 decN = DecodeOctNormal16(oct16);
        uint32_t signBit = 0u;
        const uint32_t angle10 = EncodeTangentAngleSign(decN, tangent, tangentSign, signBit);

        const float uNorm = (header.UVRangeX > 1e-8f) ? std::clamp((uv0.x - header.UVMinX) / header.UVRangeX, 0.0f, 1.0f) : 0.0f;
        const float vNorm = (header.UVRangeY > 1e-8f) ? std::clamp((uv0.y - header.UVMinY) / header.UVRangeY, 0.0f, 1.0f) : 0.0f;
        const uint32_t uQ = static_cast<uint32_t>(std::lround(uNorm * 2047.0f)) & 0x7FFu;
        const uint32_t vQ = static_cast<uint32_t>(std::lround(vNorm * 2047.0f)) & 0x7FFu;

        QuantizedClusterVertex outV{};
        outV.Word0 = ux | (uy << 14u) | ((flags & 0xFu) << 28u);
        outV.Word1 = uz | (static_cast<uint32_t>(oct16) << 14u) | (signBit << 30u) | ((hasTangent ? 1u : 0u) << 31u);
        outV.Word2 = (angle10 & 0x3FFu) | (uQ << 10u) | (vQ << 21u);
        return outV;
    }

    void StaticClusterDAGBuilder::DecodeQuantizedClusterVertex(const GPUQuantizedClusterHeader& header,
                                                               const QuantizedClusterVertex& vtx,
                                                               glm::vec3& outPos,
                                                               glm::vec3& outNormal,
                                                               glm::vec4& outTangent,
                                                               glm::vec2& outUV0,
                                                               bool* outExteriorBoundary,
                                                               bool* outHasTangent) {
        outPos = DequantizePosition(header, vtx);
        const uint16_t oct16 = static_cast<uint16_t>((vtx.Word1 >> 14u) & 0xFFFFu);
        outNormal = DecodeOctNormal16(oct16);
        const uint32_t angle10 = vtx.Word2 & 0x3FFu;
        const uint32_t signBit = (vtx.Word1 >> 30u) & 1u;
        outTangent = DecodeTangentAngleSign(outNormal, angle10, signBit);

        const uint32_t uQ = (vtx.Word2 >> 10u) & 0x7FFu;
        const uint32_t vQ = (vtx.Word2 >> 21u) & 0x7FFu;
        outUV0 = glm::vec2(
            header.UVMinX + static_cast<float>(uQ) * (header.UVRangeX / 2047.0f),
            header.UVMinY + static_cast<float>(vQ) * (header.UVRangeY / 2047.0f));

        const uint32_t flags = (vtx.Word0 >> 28u) & 0xFu;
        if (outExteriorBoundary) {
            *outExteriorBoundary = (flags & kStaticClusterDAGQVertexFlagExterior) != 0u;
        }
        if (outHasTangent) {
            *outHasTangent = (flags & kStaticClusterDAGQVertexFlagHasTangent) != 0u;
        }
    }

    bool StaticClusterDAGBuilder::PackQuantizedClusterPayload(const StaticClusterDAGData& data,
                                                              std::vector<uint8_t>& outPayload,
                                                              std::string* outError) {
        outPayload.clear();
        if (!Validate(data, nullptr, outError)) {
            return false;
        }
        if (data.SchemaVersion != kStaticClusterDAGSchemaVersion ||
            data.QuantizedClusterHeaders.size() != data.Nodes.size() ||
            data.QuantizedClusterVertices.size() != data.ClusterVertices.size()) {
            if (outError) {
                *outError = "PackQuantizedClusterPayload requires CDAG v2 quantized data";
            }
            return false;
        }

        const uint32_t nodeCount = static_cast<uint32_t>(data.Nodes.size());
        const uint32_t headersOff = static_cast<uint32_t>(sizeof(GPUQuantizedClusterPayloadHeader));
        const uint32_t headersBytes = nodeCount * static_cast<uint32_t>(sizeof(GPUQuantizedClusterHeader));
        const uint32_t vertsOff = AlignUp16U32(headersOff + headersBytes);
        const uint32_t vertsBytes = static_cast<uint32_t>(data.QuantizedClusterVertices.size() * sizeof(QuantizedClusterVertex));
        const uint32_t trisOff = AlignUp16U32(vertsOff + vertsBytes);

        std::vector<GPUQuantizedClusterHeader> gpuHeaders = data.QuantizedClusterHeaders;
        uint32_t runningTriBytes = 0u;
        for (uint32_t ni = 0u; ni < nodeCount; ++ni) {
            const auto& n = data.Nodes[ni];
            gpuHeaders[ni].VertexByteOffset = vertsOff + n.VertexOffset * static_cast<uint32_t>(sizeof(QuantizedClusterVertex));
            gpuHeaders[ni].TriangleByteOffset = trisOff + runningTriBytes;
            runningTriBytes += AlignUp4U32(n.TriangleCount * 3u);
        }

        const uint32_t totalBytes = AlignUp16U32(trisOff + runningTriBytes);
        outPayload.assign(totalBytes, 0u);

        GPUQuantizedClusterPayloadHeader hdr{};
        hdr.Magic = kStaticClusterDAGQuantizedMagic;
        hdr.Version = kStaticClusterDAGQuantizedVersion;
        hdr.NodeCount = nodeCount;
        hdr.QuantizeStepShift = data.QuantizeStepShift;
        hdr.HeadersByteOffset = headersOff;
        hdr.VerticesByteOffset = vertsOff;
        hdr.TrianglesByteOffset = trisOff;
        hdr.TotalPayloadBytes = totalBytes;

        std::memcpy(outPayload.data(), &hdr, sizeof(hdr));
        std::memcpy(outPayload.data() + headersOff, gpuHeaders.data(), headersBytes);
        if (vertsBytes > 0u) {
            std::memcpy(outPayload.data() + vertsOff, data.QuantizedClusterVertices.data(), vertsBytes);
        }
        for (uint32_t ni = 0u; ni < nodeCount; ++ni) {
            const auto& n = data.Nodes[ni];
            const size_t srcTriBytes = static_cast<size_t>(n.TriangleCount) * 3ull;
            if (srcTriBytes > 0u) {
                std::memcpy(outPayload.data() + gpuHeaders[ni].TriangleByteOffset,
                            data.ClusterTriangles.data() + n.TriangleOffset,
                            srcTriBytes);
            }
        }
        return true;
    }

    bool StaticClusterDAGBuilder::PackGPUHierarchyBlob(const StaticClusterDAGData& data,
                                                         std::vector<uint8_t>& outBlob,
                                                         std::string* outError) {
        outBlob.clear();
        if (!Validate(data, nullptr, outError)) {
            return false;
        }

        std::vector<uint32_t> expandedIndices;
        std::vector<uint32_t> nodeIndexOffsets(data.Nodes.size(), 0u);
        std::vector<uint32_t> tmp;
        for (size_t i = 0u; i < data.Nodes.size(); ++i) {
            nodeIndexOffsets[i] = static_cast<uint32_t>(expandedIndices.size());
            data.BuildNodeExpandedIndices(static_cast<uint32_t>(i), tmp);
            expandedIndices.insert(expandedIndices.end(), tmp.begin(), tmp.end());
        }

        const uint32_t memberChildCount = static_cast<uint32_t>(data.GroupChildNodes.size());
        const uint32_t memberTotalCount = memberChildCount + static_cast<uint32_t>(data.GroupParentNodes.size());

        const uint32_t headerPlusTableBytes = static_cast<uint32_t>(sizeof(GPUBlobHeaderV1) + sizeof(GPUBlobLevelTableV1));
        const uint32_t groupsByteOffset = AlignUp(headerPlusTableBytes, 64u);
        const uint32_t nodesByteOffset = AlignUp(groupsByteOffset + static_cast<uint32_t>(data.Groups.size() * sizeof(GPUBlobGroupV1)), 64u);
        const uint32_t membersByteOffset = AlignUp(nodesByteOffset + static_cast<uint32_t>(data.Nodes.size() * sizeof(GPUBlobNodeV1)), 16u);
        const uint32_t rootListByteOffset = AlignUp(membersByteOffset + memberTotalCount * static_cast<uint32_t>(sizeof(uint32_t)), 16u);
        const uint32_t indicesByteOffset = AlignUp(rootListByteOffset + static_cast<uint32_t>(data.RootNodeIndices.size() * sizeof(uint32_t)), 16u);
        const uint32_t totalBlobBytes = AlignUp(indicesByteOffset + static_cast<uint32_t>(expandedIndices.size() * sizeof(uint32_t)), 64u);

        outBlob.assign(totalBlobBytes, 0u);

        GPUBlobHeaderV1 hdr{};
        hdr.Magic = kStaticClusterDAGGPUMagic;
        hdr.Version = kStaticClusterDAGGPUVersion;
        hdr.NodeCount = static_cast<uint32_t>(data.Nodes.size());
        hdr.GroupCount = static_cast<uint32_t>(data.Groups.size());
        hdr.RootNodeCount = static_cast<uint32_t>(data.RootNodeIndices.size());
        hdr.LevelCount = data.LevelCount;
        hdr.TotalIndexCount = static_cast<uint32_t>(expandedIndices.size());
        hdr.Flags = 0u;
        hdr.GroupsByteOffset = groupsByteOffset;
        hdr.NodesByteOffset = nodesByteOffset;
        hdr.GroupMembersByteOffset = membersByteOffset;
        hdr.RootListByteOffset = rootListByteOffset;
        hdr.IndicesByteOffset = indicesByteOffset;
        hdr.TotalBlobBytes = totalBlobBytes;
        std::memcpy(&hdr.GeometryHashLo, data.SourceGeometryHash.Bytes.data(), 4u);
        std::memcpy(&hdr.GeometryHashHi, data.SourceGeometryHash.Bytes.data() + 4u, 4u);
        std::memcpy(outBlob.data(), &hdr, sizeof(hdr));

        GPUBlobLevelTableV1 lvlTable{};
        for (uint32_t l = 0u; l < 16u; ++l) {
            lvlTable.LevelGroupOffsets[l] = 0u;
            lvlTable.LevelGroupCounts[l] = 0u;
        }
        for (uint32_t gi = 0u; gi < static_cast<uint32_t>(data.Groups.size()); ++gi) {
            const uint32_t cl = std::min(data.Groups[gi].ChildLevel, 15u);
            if (lvlTable.LevelGroupCounts[cl] == 0u) {
                lvlTable.LevelGroupOffsets[cl] = gi;
            }
            lvlTable.LevelGroupCounts[cl] += 1u;
        }
        std::memcpy(outBlob.data() + sizeof(GPUBlobHeaderV1), &lvlTable, sizeof(lvlTable));

        for (size_t gi = 0u; gi < data.Groups.size(); ++gi) {
            const auto& g = data.Groups[gi];
            GPUBlobGroupV1 bg{};
            bg.BoundsSphere = glm::vec4(g.BoundsSphereCenter, g.BoundsSphereRadius);
            bg.Error = g.Error;
            bg.ChildLevel = g.ChildLevel;
            bg.MaterialSlot = g.MaterialSlot;
            bg.Flags = 0u;
            bg.ChildOffset = g.ChildOffset;
            bg.ChildCount = g.ChildCount;
            bg.ParentOffset = memberChildCount + g.ParentOffset;
            bg.ParentCount = g.ParentCount;
            std::memcpy(outBlob.data() + groupsByteOffset + gi * sizeof(GPUBlobGroupV1), &bg, sizeof(bg));
        }

        for (size_t ni = 0u; ni < data.Nodes.size(); ++ni) {
            const auto& n = data.Nodes[ni];
            GPUBlobNodeV1 bn{};
            bn.SelfSphere = glm::vec4(n.SelfSphereCenter, n.SelfSphereRadius);
            bn.ParentSphere = glm::vec4(n.ParentSphereCenter, n.ParentSphereRadius);
            bn.ConeApexAndCutoff = glm::vec4(n.ConeApex, n.ConeCutoff);
            bn.ConeAxisAndError = glm::vec4(n.ConeAxis, n.SelfError);
            bn.IndexRangeAndMeta = glm::uvec4(
                nodeIndexOffsets[ni],
                n.TriangleCount * 3u,
                n.Level,
                n.MaterialSlot);
            bn.LinksAndFlags = glm::uvec4(
                n.NodeIndex,
                n.ParentGroupIndex,
                n.ChildGroupIndex,
                n.Flags);
            std::memcpy(outBlob.data() + nodesByteOffset + ni * sizeof(GPUBlobNodeV1), &bn, sizeof(bn));
        }

        if (!data.GroupChildNodes.empty()) {
            std::memcpy(outBlob.data() + membersByteOffset,
                        data.GroupChildNodes.data(),
                        data.GroupChildNodes.size() * sizeof(uint32_t));
        }
        if (!data.GroupParentNodes.empty()) {
            std::memcpy(outBlob.data() + membersByteOffset + memberChildCount * sizeof(uint32_t),
                        data.GroupParentNodes.data(),
                        data.GroupParentNodes.size() * sizeof(uint32_t));
        }
        if (!data.RootNodeIndices.empty()) {
            std::memcpy(outBlob.data() + rootListByteOffset,
                        data.RootNodeIndices.data(),
                        data.RootNodeIndices.size() * sizeof(uint32_t));
        }
        if (!expandedIndices.empty()) {
            std::memcpy(outBlob.data() + indicesByteOffset,
                        expandedIndices.data(),
                        expandedIndices.size() * sizeof(uint32_t));
        }
        return true;
    }

} // namespace Kite
