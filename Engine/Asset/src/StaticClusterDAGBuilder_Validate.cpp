#include "StaticClusterDAGBuilderInternal.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <unordered_set>

namespace Kite {
    using namespace Kite::Detail::ClusterDAG;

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
        if (profile.PreserveArea) {
            h.Update("PRESERVE_AREA_V1");
            std::memcpy(&bits, &profile.PreserveAreaScale, sizeof(bits));
            h.UpdateU32(bits);
        }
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
            if (data.BVHNodes.empty() ||
                data.RootBVHNodeIndex >= data.BVHNodes.size() ||
                data.MaxBVHDepth == 0u ||
                data.MaxBVHDepth > kStaticClusterDAGBVHMaxDepth ||
                data.BVHClusterIndices.size() != data.Nodes.size()) {
                return fail("ClusterDAG v2 N-ary BVH arrays or depth metadata invalid");
            }
        } else {
            if (!data.QuantizedClusterHeaders.empty() || !data.QuantizedClusterVertices.empty() ||
                !data.BVHNodes.empty() || !data.BVHClusterIndices.empty()) {
                return fail("ClusterDAG v1 schema cannot carry quantized v2/BVH arrays");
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

        std::vector<uint32_t> seenNodeVertStamp(data.SourceVertexCount, 0u);
        uint32_t curNodeVertStamp = 0u;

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

            ++curNodeVertStamp;
            for (uint32_t lv = 0u; lv < n.VertexCount; ++lv) {
                const uint32_t gv = data.ClusterVertices[n.VertexOffset + lv];
                if (gv >= data.SourceVertexCount) {
                    return fail("ClusterDAG vertex index out of source bounds");
                }
                if (seenNodeVertStamp[gv] == curNodeVertStamp) {
                    return fail("ClusterDAG node contains duplicate vertex indirection");
                }
                seenNodeVertStamp[gv] = curNodeVertStamp;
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

            const bool preserveAreaMode = (data.Flags & kStaticClusterDAGFlagPreserveArea) != 0u;
            const std::vector<EdgeKey> childBoundary = ComputeOddBoundaryEdges(groupChildIndices);
            const std::vector<EdgeKey> parentBoundary = ComputeOddBoundaryEdges(groupParentIndices);
            if (!preserveAreaMode && childBoundary != parentBoundary) {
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

        std::vector<uint8_t> nodeVisitState(data.Nodes.size(), 0u);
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
            const bool preserveAreaMode = (data.Flags & kStaticClusterDAGFlagPreserveArea) != 0u;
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
                    if (!preserveAreaMode || n.Level == 0u) {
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

            std::vector<uint8_t> bvhNodeState(data.BVHNodes.size(), 0u);
            std::vector<uint8_t> seenClusterInBVH(data.Nodes.size(), 0u);
            std::vector<uint8_t> seenBVHIndexSlot(data.BVHClusterIndices.size(), 0u);
            uint32_t observedMaxDepth = 0u;

            std::function<bool(uint32_t, uint32_t, ClusterBVHChildSlot&)> validateBVHNode =
                [&](uint32_t bvhIdx, uint32_t depthFromRoot, ClusterBVHChildSlot& outSummary) -> bool {
                if (bvhIdx >= data.BVHNodes.size()) return fail("ClusterBVH child node index out of range");
                if (bvhNodeState[bvhIdx] != 0u) return fail("ClusterBVH cycle or DAG-sharing detected across BVH tree");
                if (depthFromRoot > kStaticClusterDAGBVHMaxDepth) return fail("ClusterBVH exceeded kStaticClusterDAGBVHMaxDepth");
                bvhNodeState[bvhIdx] = 1u;

                const ClusterBVHNode& bNode = data.BVHNodes[bvhIdx];
                uint32_t validSlots = 0u;
                glm::vec3 sumMin(std::numeric_limits<float>::max());
                glm::vec3 sumMax(std::numeric_limits<float>::lowest());
                glm::vec3 sumSphC(0.0f);
                float sumSphR = 0.0f;
                float sumMaxParErr = 0.0f;
                float sumMinSelfErr = std::numeric_limits<float>::max();

                for (uint32_t si = 0u; si < kStaticClusterDAGBVHFanout; ++si) {
                    const ClusterBVHChildSlot& slot = bNode.Children[si];
                    if ((slot.Flags & kStaticClusterBVHSlotFlagValid) == 0u) {
                        if (slot.ChildCount != 0u) return fail("ClusterBVH invalid slot has non-zero ChildCount");
                        continue;
                    }
                    if (slot.ChildCount == 0u) return fail("ClusterBVH valid slot cannot have zero ChildCount");

                    ClusterBVHChildSlot childExpect{};
                    if ((slot.Flags & kStaticClusterBVHSlotFlagLeaf) != 0u) {
                        observedMaxDepth = std::max(observedMaxDepth, depthFromRoot);
                        if (static_cast<uint64_t>(slot.ChildOffset) + slot.ChildCount > data.BVHClusterIndices.size()) {
                            return fail("ClusterBVH leaf ChildOffset/ChildCount out of bounds");
                        }
                        childExpect.BoundsMinAndMaxParentError = glm::vec4(glm::vec3(std::numeric_limits<float>::max()), 0.0f);
                        childExpect.BoundsMaxAndMinSelfError = glm::vec4(glm::vec3(std::numeric_limits<float>::lowest()), std::numeric_limits<float>::max());
                        for (uint32_t ci = 0u; ci < slot.ChildCount; ++ci) {
                            const uint32_t idxSlot = slot.ChildOffset + ci;
                            if (seenBVHIndexSlot[idxSlot] != 0u) return fail("ClusterBVH duplicate BVHClusterIndices slice");
                            seenBVHIndexSlot[idxSlot] = 1u;
                            const uint32_t ni = data.BVHClusterIndices[idxSlot];
                            if (ni >= data.Nodes.size()) return fail("ClusterBVH leaf references out-of-range DAG node");
                            if (seenClusterInBVH[ni] != 0u) return fail("ClusterBVH covers DAG node multiple times");
                            seenClusterInBVH[ni] = 1u;
                            const auto& n = data.Nodes[ni];
                            if (slot.BoundsMinAndMaxParentError.x > n.BoundsMin.x + 1e-4f ||
                                slot.BoundsMinAndMaxParentError.y > n.BoundsMin.y + 1e-4f ||
                                slot.BoundsMinAndMaxParentError.z > n.BoundsMin.z + 1e-4f ||
                                slot.BoundsMaxAndMinSelfError.x < n.BoundsMax.x - 1e-4f ||
                                slot.BoundsMaxAndMinSelfError.y < n.BoundsMax.y - 1e-4f ||
                                slot.BoundsMaxAndMinSelfError.z < n.BoundsMax.z - 1e-4f) {
                                return fail("ClusterBVH leaf AABB fails to enclose member DAG node");
                            }
                            if (n.ParentError >= 1e29f ? (slot.BoundsMinAndMaxParentError.w < 1e29f)
                                                       : (slot.BoundsMinAndMaxParentError.w + 1e-5f < n.ParentError)) {
                                return fail("ClusterBVH leaf MaxParentError non-conservative");
                            }
                            if (slot.BoundsMaxAndMinSelfError.w - 1e-5f > n.SelfError) {
                                return fail("ClusterBVH leaf MinSelfError non-conservative");
                            }
                            if (glm::length(n.SelfSphereCenter - glm::vec3(slot.LODSphere)) + n.SelfSphereRadius > slot.LODSphere.w + 5e-3f ||
                                glm::length(n.ParentSphereCenter - glm::vec3(slot.LODSphere)) + n.ParentSphereRadius > slot.LODSphere.w + 5e-3f) {
                                return fail("ClusterBVH leaf LODSphere fails to enclose member Self/Parent spheres");
                            }
                        }
                    } else {
                        if (!validateBVHNode(slot.ChildOffset, depthFromRoot + 1u, childExpect)) {
                            return false;
                        }
                        if (slot.BoundsMinAndMaxParentError.x > childExpect.BoundsMinAndMaxParentError.x + 1e-4f ||
                            slot.BoundsMinAndMaxParentError.y > childExpect.BoundsMinAndMaxParentError.y + 1e-4f ||
                            slot.BoundsMinAndMaxParentError.z > childExpect.BoundsMinAndMaxParentError.z + 1e-4f ||
                            slot.BoundsMaxAndMinSelfError.x < childExpect.BoundsMaxAndMinSelfError.x - 1e-4f ||
                            slot.BoundsMaxAndMinSelfError.y < childExpect.BoundsMaxAndMinSelfError.y - 1e-4f ||
                            slot.BoundsMaxAndMinSelfError.z < childExpect.BoundsMaxAndMinSelfError.z - 1e-4f) {
                            return fail("ClusterBVH inner slot AABB fails to enclose child BVH node");
                        }
                        if (glm::length(glm::vec3(childExpect.LODSphere) - glm::vec3(slot.LODSphere)) + childExpect.LODSphere.w > slot.LODSphere.w + 5e-3f) {
                            return fail("ClusterBVH inner slot LODSphere fails to enclose child LODSphere");
                        }
                        if (childExpect.BoundsMinAndMaxParentError.w >= 1e29f
                                ? (slot.BoundsMinAndMaxParentError.w < 1e29f)
                                : (slot.BoundsMinAndMaxParentError.w + 1e-5f < childExpect.BoundsMinAndMaxParentError.w)) {
                            return fail("ClusterBVH inner slot MaxParentError non-conservative");
                        }
                        if (slot.BoundsMaxAndMinSelfError.w - 1e-5f > childExpect.BoundsMaxAndMinSelfError.w) {
                            return fail("ClusterBVH inner slot MinSelfError non-conservative");
                        }
                    }

                    sumMin = glm::min(sumMin, glm::vec3(slot.BoundsMinAndMaxParentError));
                    sumMax = glm::max(sumMax, glm::vec3(slot.BoundsMaxAndMinSelfError));
                    sumMaxParErr = std::max(sumMaxParErr, slot.BoundsMinAndMaxParentError.w);
                    sumMinSelfErr = std::min(sumMinSelfErr, slot.BoundsMaxAndMinSelfError.w);
                    if (validSlots == 0u) {
                        sumSphC = glm::vec3(slot.LODSphere);
                        sumSphR = slot.LODSphere.w;
                    } else {
                        ExpandSphereToEncloseSphere(sumSphC, sumSphR, glm::vec3(slot.LODSphere), slot.LODSphere.w);
                    }
                    ++validSlots;
                }
                if (validSlots == 0u) return fail("ClusterBVH node contains zero valid child slots");
                outSummary.BoundsMinAndMaxParentError = glm::vec4(sumMin, sumMaxParErr);
                outSummary.BoundsMaxAndMinSelfError = glm::vec4(sumMax, sumMinSelfErr);
                outSummary.LODSphere = glm::vec4(sumSphC, sumSphR);
                bvhNodeState[bvhIdx] = 2u;
                return true;
            };

            ClusterBVHChildSlot rootSummary{};
            if (!validateBVHNode(data.RootBVHNodeIndex, 1u, rootSummary)) {
                return false;
            }
            if (observedMaxDepth != data.MaxBVHDepth) {
                return fail("ClusterBVH MaxBVHDepth disagrees with observed tree depth");
            }
            for (uint8_t s : bvhNodeState) {
                if (s != 2u) return fail("ClusterBVH contains unreachable BVH node");
            }
            for (uint8_t s : seenClusterInBVH) {
                if (s == 0u) return fail("ClusterBVH fails to cover all DAG nodes");
            }
        }
        (void)maxNodeLevel;
        return true;
    }

} // namespace Kite
