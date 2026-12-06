#include "StaticClusterDAGBuilderInternal.hpp"

#include <meshoptimizer.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace Kite {
    using namespace Kite::Detail::ClusterDAG;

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
        if (profile.PreserveArea) {
            data.Flags |= kStaticClusterDAGFlagPreserveArea;
        }
        std::vector<glm::vec3> clusterVertexPosOverrides;

        std::vector<uint8_t> globalLockedVerts(vertexCount, 0u);
        if (!lockedVertexMask.empty()) {
            for (uint32_t v = 0u; v < vertexCount; ++v) {
                if (lockedVertexMask[v] != 0u) globalLockedVerts[v] = 1u;
            }
        }
        std::vector<QuantizedPosKey> vertexPosKeys(vertexCount);
        bool hasDuplicatePositions = false;
        {
            std::unordered_set<QuantizedPosKey, QuantizedPosKeyHash> uniqPos;
            uniqPos.reserve(vertexCount);
            for (uint32_t v = 0u; v < vertexCount; ++v) {
                vertexPosKeys[v] = MakePosKey(source.Vertices[v]);
                if (!uniqPos.insert(vertexPosKeys[v]).second) {
                    hasDuplicatePositions = true;
                }
            }
        }
        {
            FlatEdgeMap<SrcEdgeInfo> srcEdgeInfo(indexCount / 2u + indexCount / 4u);
            for (const auto& r : data.MaterialRanges) {
                for (uint32_t p = r.IndexOffset; p < r.IndexOffset + r.IndexCount; p += 3u) {
                    const uint32_t a = source.Indices[p + 0u];
                    const uint32_t b = source.Indices[p + 1u];
                    const uint32_t c = source.Indices[p + 2u];
                    const uint64_t edges[3] = {
                        MakeEdgeKeyU64(a, b),
                        MakeEdgeKeyU64(b, c),
                        MakeEdgeKeyU64(c, a)
                    };
                    for (uint64_t ek : edges) {
                        bool inserted = false;
                        SrcEdgeInfo& entry = srcEdgeInfo.FindOrInsert(ek, inserted);
                        entry.Count += 1u;
                        if (inserted) {
                            entry.FirstSlot = r.MaterialSlot;
                        } else if (entry.FirstSlot != r.MaterialSlot) {
                            entry.MultiSlot = 1u;
                        }
                    }
                }
            }
            for (const auto& r : data.MaterialRanges) {
                for (uint32_t p = r.IndexOffset; p < r.IndexOffset + r.IndexCount; p += 3u) {
                    const uint32_t a = source.Indices[p + 0u];
                    const uint32_t b = source.Indices[p + 1u];
                    const uint32_t c = source.Indices[p + 2u];
                    const std::pair<uint32_t, uint32_t> pairs[3] = { { a, b }, { b, c }, { c, a } };
                    for (const auto& pr : pairs) {
                        bool ins = false;
                        const SrcEdgeInfo& info = srcEdgeInfo.FindOrInsert(MakeEdgeKeyU64(pr.first, pr.second), ins);
                        if ((!profile.PreserveArea && profile.LockOpenBorders && info.Count == 1u) ||
                            (profile.LockMaterialSeams && info.MultiSlot != 0u)) {
                            globalLockedVerts[pr.first] = 1u;
                            globalLockedVerts[pr.second] = 1u;
                        }
                    }
                }
            }
            if (profile.LockMaterialSeams && data.MaterialRanges.size() > 1u && hasDuplicatePositions) {
                std::unordered_map<QuantizedPosKey, std::pair<uint32_t, bool>, QuantizedPosKeyHash> posSlots;
                posSlots.reserve(vertexCount / 2u);
                for (const auto& r : data.MaterialRanges) {
                    for (uint32_t p = r.IndexOffset; p < r.IndexOffset + r.IndexCount; ++p) {
                        const uint32_t v = source.Indices[p];
                        const QuantizedPosKey& pk = vertexPosKeys[v];
                        auto [it, ins] = posSlots.emplace(pk, std::make_pair(r.MaterialSlot, false));
                        if (!ins && it->second.first != r.MaterialSlot) {
                            it->second.second = true;
                        }
                    }
                }
                for (uint32_t v = 0u; v < vertexCount; ++v) {
                    const auto it = posSlots.find(vertexPosKeys[v]);
                    if (it != posSlots.end() && it->second.second) {
                        globalLockedVerts[v] = 1u;
                    }
                }
            }
        }
        std::unordered_set<QuantizedPosKey, QuantizedPosKeyHash> globalLockedPosKeys;
        if (hasDuplicatePositions) {
            for (uint32_t v = 0u; v < vertexCount; ++v) {
                if (globalLockedVerts[v] != 0u) {
                    globalLockedPosKeys.insert(vertexPosKeys[v]);
                }
            }
        }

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
                const uint32_t gv = flatBuild.Data.MeshletVertices[ml.VertexOffset + lv];
                data.ClusterVertices.push_back(gv);
                data.ClusterVertexBoundaryFlags.push_back(flatBuild.Data.MeshletVertexBoundaryFlags[ml.VertexOffset + lv]);
                if (profile.PreserveArea) {
                    clusterVertexPosOverrides.push_back(source.Vertices[gv]);
                }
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

        std::map<uint32_t, std::vector<uint32_t>> activeBySlot = level0BySlot;
        std::vector<uint32_t> tmpIndices;
        std::vector<uint32_t> globalToLocal(vertexCount, UINT32_MAX);
        std::vector<uint32_t> vertSharedStamp(vertexCount, 0u);
        std::vector<uint32_t> vertOwnerGroup(vertexCount, UINT32_MAX);
        uint32_t curSharedStamp = 0u;
        std::vector<uint32_t> vertGroupHead(vertexCount, UINT32_MAX);
        struct VertGroupNode { uint32_t GroupIdx; uint32_t Next; };
        std::vector<VertGroupNode> vertGroupPool;
        std::vector<uint32_t> touchedVerts;
        std::vector<uint32_t> groupVisitStamp;
        uint32_t curGroupStamp = 0u;

        std::vector<uint32_t> localToGlobal;
        std::vector<glm::vec3> localPositions;
        std::vector<float> localAttrs;
        std::vector<uint8_t> localLock;
        std::vector<uint8_t> localIsExterior;
        std::vector<uint32_t> localChildIndices;
        std::vector<uint32_t> globalChildIndices;
        std::vector<QuantizedPosKey> localBoundaryPosKeys;
        std::vector<uint32_t> idSeed;
        uint32_t maxBuiltLevel = 0u;

        for (uint32_t level = 0u; level + 1u < maxLevels; ++level) {
            std::vector<PendingGroupWork> levelGroups;
            std::map<uint32_t, std::vector<uint32_t>> slotLevelSharedVerts;
            std::map<uint32_t, std::unordered_set<QuantizedPosKey, QuantizedPosKeyHash>> slotLevelSharedPosLocks;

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

                std::unordered_map<unsigned int, std::vector<uint32_t>> grouped;
                grouped.reserve(partCount + 1u);
                for (size_t i = 0u; i < activeNodes.size(); ++i) {
                    grouped[partIds[i]].push_back(activeNodes[i]);
                }

                std::vector<std::vector<uint32_t>> orderedGroups;
                orderedGroups.reserve(grouped.size());
                for (auto& [pid, members] : grouped) {
                    (void)pid;
                    std::sort(members.begin(), members.end());
                    orderedGroups.push_back(std::move(members));
                }
                std::sort(orderedGroups.begin(), orderedGroups.end(),
                          [](const auto& a, const auto& b) { return a.front() < b.front(); });

                if (orderedGroups.size() > 1u) {
                    vertGroupPool.clear();
                    touchedVerts.clear();
                    groupVisitStamp.assign(orderedGroups.size(), 0u);
                    for (uint32_t gi = 0u; gi < static_cast<uint32_t>(orderedGroups.size()); ++gi) {
                        for (uint32_t ni : orderedGroups[gi]) {
                            const auto& n = data.Nodes[ni];
                            for (uint32_t lv = 0u; lv < n.VertexCount; ++lv) {
                                const uint32_t gv = data.ClusterVertices[n.VertexOffset + lv];
                                if (vertGroupHead[gv] == UINT32_MAX) {
                                    touchedVerts.push_back(gv);
                                }
                                const uint32_t entryIdx = static_cast<uint32_t>(vertGroupPool.size());
                                vertGroupPool.push_back({ gi, vertGroupHead[gv] });
                                vertGroupHead[gv] = entryIdx;
                            }
                        }
                    }

                    for (size_t gi = 0u; gi < orderedGroups.size(); ++gi) {
                        if (orderedGroups[gi].size() != 1u) continue;
                        ++curGroupStamp;
                        if (curGroupStamp == 0u) {
                            groupVisitStamp.assign(orderedGroups.size(), 0u);
                            curGroupStamp = 1u;
                        }
                        size_t bestTarget = orderedGroups.size();
                        const uint32_t onlyNode = orderedGroups[gi][0];
                        const auto& sn = data.Nodes[onlyNode];
                        for (uint32_t lv = 0u; lv < sn.VertexCount; ++lv) {
                            const uint32_t gv = data.ClusterVertices[sn.VertexOffset + lv];
                            for (uint32_t e = vertGroupHead[gv]; e != UINT32_MAX; e = vertGroupPool[e].Next) {
                                const uint32_t gj = vertGroupPool[e].GroupIdx;
                                if (gj == gi || groupVisitStamp[gj] == curGroupStamp) continue;
                                groupVisitStamp[gj] = curGroupStamp;
                                if (orderedGroups[gj].empty() || orderedGroups[gj].size() >= 8u) continue;
                                if (bestTarget == orderedGroups.size() ||
                                    orderedGroups[gj].size() < orderedGroups[bestTarget].size() ||
                                    (orderedGroups[gj].size() == orderedGroups[bestTarget].size() && gj < bestTarget)) {
                                    bestTarget = gj;
                                }
                            }
                        }
                        if (bestTarget < orderedGroups.size()) {
                            orderedGroups[bestTarget].push_back(onlyNode);
                            std::sort(orderedGroups[bestTarget].begin(), orderedGroups[bestTarget].end());
                            for (uint32_t lv = 0u; lv < sn.VertexCount; ++lv) {
                                const uint32_t gv = data.ClusterVertices[sn.VertexOffset + lv];
                                const uint32_t entryIdx = static_cast<uint32_t>(vertGroupPool.size());
                                vertGroupPool.push_back({ static_cast<uint32_t>(bestTarget), vertGroupHead[gv] });
                                vertGroupHead[gv] = entryIdx;
                            }
                            orderedGroups[gi].clear();
                        }
                    }
                    for (uint32_t gv : touchedVerts) {
                        vertGroupHead[gv] = UINT32_MAX;
                    }

                    orderedGroups.erase(
                        std::remove_if(orderedGroups.begin(), orderedGroups.end(),
                                       [](const auto& g) { return g.empty(); }),
                        orderedGroups.end());
                    std::sort(orderedGroups.begin(), orderedGroups.end(),
                              [](const auto& a, const auto& b) { return a.front() < b.front(); });
                }

                ++curSharedStamp;
                if (curSharedStamp == 0u) {
                    vertSharedStamp.assign(vertexCount, 0u);
                    curSharedStamp = 1u;
                }
                std::vector<uint32_t> slotTouched;
                std::vector<uint32_t> slotSharedList;
                for (uint32_t gi = 0u; gi < static_cast<uint32_t>(orderedGroups.size()); ++gi) {
                    for (uint32_t ni : orderedGroups[gi]) {
                        const auto& n = data.Nodes[ni];
                        for (uint32_t lv = 0u; lv < n.VertexCount; ++lv) {
                            const uint32_t gv = data.ClusterVertices[n.VertexOffset + lv];
                            if (vertSharedStamp[gv] != curSharedStamp) {
                                vertSharedStamp[gv] = curSharedStamp;
                                vertOwnerGroup[gv] = gi;
                                slotTouched.push_back(gv);
                            } else if (vertOwnerGroup[gv] != gi) {
                                slotSharedList.push_back(gv);
                            }
                        }
                    }
                }
                std::sort(slotSharedList.begin(), slotSharedList.end());
                slotSharedList.erase(std::unique(slotSharedList.begin(), slotSharedList.end()), slotSharedList.end());
                slotLevelSharedVerts[slot] = std::move(slotSharedList);

                if (hasDuplicatePositions) {
                    std::unordered_map<QuantizedPosKey, uint32_t, QuantizedPosKeyHash> posGroupOwner;
                    posGroupOwner.reserve(slotTouched.size() / 2u + 16u);
                    auto& posShared = slotLevelSharedPosLocks[slot];
                    for (uint32_t gi = 0u; gi < static_cast<uint32_t>(orderedGroups.size()); ++gi) {
                        for (uint32_t ni : orderedGroups[gi]) {
                            const auto& n = data.Nodes[ni];
                            for (uint32_t lv = 0u; lv < n.VertexCount; ++lv) {
                                const uint32_t gv = data.ClusterVertices[n.VertexOffset + lv];
                                const QuantizedPosKey& pk = vertexPosKeys[gv];
                                auto [it, ins] = posGroupOwner.emplace(pk, gi);
                                if (!ins && it->second != gi) {
                                    posShared.insert(pk);
                                }
                            }
                        }
                    }
                }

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
            std::vector<uint8_t> globalSharedFlag(vertexCount, 0u);
            uint32_t activeMarkedSlot = UINT32_MAX;

            for (const auto& work : levelGroups) {
                if (activeMarkedSlot != work.MaterialSlot) {
                    if (activeMarkedSlot != UINT32_MAX) {
                        for (uint32_t gv : slotLevelSharedVerts[activeMarkedSlot]) {
                            globalSharedFlag[gv] = 0u;
                        }
                    }
                    activeMarkedSlot = work.MaterialSlot;
                    for (uint32_t gv : slotLevelSharedVerts[activeMarkedSlot]) {
                        globalSharedFlag[gv] = 1u;
                    }
                }

                localToGlobal.clear();
                localPositions.clear();
                localAttrs.clear();
                localChildIndices.clear();
                globalChildIndices.clear();

                float maxChildSelfError = 0.0f;
                for (uint32_t cIdx : work.Members) {
                    const auto& cn = data.Nodes[cIdx];
                    maxChildSelfError = std::max(maxChildSelfError, cn.SelfError);
                    for (uint32_t lv = 0u; lv < cn.VertexCount; ++lv) {
                        const uint32_t gv = data.ClusterVertices[cn.VertexOffset + lv];
                        const glm::vec3 posVal = (profile.PreserveArea && cn.Level > 0u)
                            ? clusterVertexPosOverrides[cn.VertexOffset + lv]
                            : source.Vertices[gv];
                        if (globalToLocal[gv] == UINT32_MAX) {
                            const uint32_t localV = static_cast<uint32_t>(localToGlobal.size());
                            globalToLocal[gv] = localV;
                            localToGlobal.push_back(gv);
                            localPositions.push_back(posVal);
                            if (attrCount > 0u) {
                                const float* srcAttr = attrBuffer.data() + static_cast<size_t>(gv) * attrCount;
                                localAttrs.insert(localAttrs.end(), srcAttr, srcAttr + attrCount);
                            }
                        } else if (profile.PreserveArea && cn.Level > 0u) {
                            localPositions[globalToLocal[gv]] = posVal;
                        }
                    }
                    for (uint32_t lt = 0u; lt < cn.TriangleCount; ++lt) {
                        const uint32_t tBase = cn.TriangleOffset + lt * 3u;
                        const uint32_t g0 = data.ClusterVertices[cn.VertexOffset + data.ClusterTriangles[tBase + 0u]];
                        const uint32_t g1 = data.ClusterVertices[cn.VertexOffset + data.ClusterTriangles[tBase + 1u]];
                        const uint32_t g2 = data.ClusterVertices[cn.VertexOffset + data.ClusterTriangles[tBase + 2u]];
                        globalChildIndices.push_back(g0);
                        globalChildIndices.push_back(g1);
                        globalChildIndices.push_back(g2);
                        localChildIndices.push_back(globalToLocal[g0]);
                        localChildIndices.push_back(globalToLocal[g1]);
                        localChildIndices.push_back(globalToLocal[g2]);
                    }
                }

                if (localChildIndices.size() < 6u) {
                    for (uint32_t gv : localToGlobal) {
                        globalToLocal[gv] = UINT32_MAX;
                    }
                    continue;
                }

                const uint32_t localVertCount = static_cast<uint32_t>(localToGlobal.size());
                const std::vector<EdgeKey> localBoundaryEdges = ComputeOddBoundaryEdges(localChildIndices);
                localLock.assign(localVertCount, 0u);
                localIsExterior.assign(localVertCount, 0u);
                localBoundaryPosKeys.clear();
                for (const EdgeKey& ek : localBoundaryEdges) {
                    localLock[ek.V0] = meshopt_SimplifyVertex_Lock;
                    localLock[ek.V1] = meshopt_SimplifyVertex_Lock;
                    localIsExterior[ek.V0] = 1u;
                    localIsExterior[ek.V1] = 1u;
                    if (hasDuplicatePositions) {
                        localBoundaryPosKeys.push_back(vertexPosKeys[localToGlobal[ek.V0]]);
                        localBoundaryPosKeys.push_back(vertexPosKeys[localToGlobal[ek.V1]]);
                    }
                }
                if (hasDuplicatePositions && !localBoundaryPosKeys.empty()) {
                    std::sort(localBoundaryPosKeys.begin(), localBoundaryPosKeys.end());
                    localBoundaryPosKeys.erase(std::unique(localBoundaryPosKeys.begin(), localBoundaryPosKeys.end()),
                                               localBoundaryPosKeys.end());
                }

                const auto& slotPosShared = slotLevelSharedPosLocks[work.MaterialSlot];
                for (uint32_t lv = 0u; lv < localVertCount; ++lv) {
                    const uint32_t gv = localToGlobal[lv];
                    if (globalLockedVerts[gv] != 0u || globalSharedFlag[gv] != 0u) {
                        localLock[lv] = meshopt_SimplifyVertex_Lock;
                    } else if (hasDuplicatePositions) {
                        const QuantizedPosKey& pk = vertexPosKeys[gv];
                        if (globalLockedPosKeys.count(pk) != 0u ||
                            slotPosShared.count(pk) != 0u ||
                            std::binary_search(localBoundaryPosKeys.begin(), localBoundaryPosKeys.end(), pk)) {
                            localLock[lv] = meshopt_SimplifyVertex_Lock;
                        }
                    }
                }

                const uint32_t simplifyOptions =
                    meshopt_SimplifyLockBorder |
                    meshopt_SimplifyErrorAbsolute;

                auto trySimplify = [&](float ratio, std::vector<uint32_t>& outSimplified, float& outErr) -> bool {
                    const size_t triCount = localChildIndices.size() / 3u;
                    const size_t targetTris = std::max<size_t>(1u, static_cast<size_t>(std::floor(static_cast<double>(triCount) * ratio)));
                    const size_t targetIdxCount = std::min(localChildIndices.size() - 3u, targetTris * 3u);
                    outSimplified.resize(localChildIndices.size());
                    const size_t outCount = meshopt_simplifyWithAttributes(
                        outSimplified.data(),
                        localChildIndices.data(),
                        localChildIndices.size(),
                        &localPositions[0].x,
                        localVertCount,
                        sizeof(glm::vec3),
                        attrCount > 0u ? localAttrs.data() : nullptr,
                        attrCount > 0u ? attrCount * sizeof(float) : 0u,
                        attrCount > 0u ? attrWeights.data() : nullptr,
                        attrCount,
                        localLock.data(),
                        targetIdxCount,
                        maxAbsError,
                        simplifyOptions,
                        &outErr);
                    if (outCount == 0u || (outCount % 3u) != 0u || outCount >= localChildIndices.size()) {
                        return false;
                    }
                    outSimplified.resize(outCount);
                    if (ComputeOddBoundaryEdges(outSimplified) != localBoundaryEdges) {
                        return false;
                    }
                    return true;
                };

                std::vector<uint32_t> simplified;
                float rawAbsErr = 0.0f;
                bool foliageSimplified = false;
                if (profile.PreserveArea) {
                    std::vector<uint8_t> interGroupLock(localVertCount, 0u);
                    const auto& slotPosShared = slotLevelSharedPosLocks[work.MaterialSlot];
                    for (uint32_t lv = 0u; lv < localVertCount; ++lv) {
                        const uint32_t gv = localToGlobal[lv];
                        if (globalLockedVerts[gv] != 0u || globalSharedFlag[gv] != 0u) {
                            interGroupLock[lv] = 1u;
                        } else if (hasDuplicatePositions &&
                                   (globalLockedPosKeys.count(vertexPosKeys[gv]) != 0u ||
                                    slotPosShared.count(vertexPosKeys[gv]) != 0u)) {
                            interGroupLock[lv] = 1u;
                        }
                    }
                    std::vector<glm::vec3> adjustedPos;
                    foliageSimplified = SimplifyFoliageGroupPreserveArea(
                        localPositions, localAttrs, attrCount, attrWeights,
                        localChildIndices, interGroupLock,
                        targetRatio, maxAbsError, profile.PreserveAreaScale,
                        simplified, adjustedPos, rawAbsErr);
                    if (foliageSimplified) {
                        localPositions = std::move(adjustedPos);
                    }
                }
                if (!foliageSimplified) {
                    if (!trySimplify(targetRatio, simplified, rawAbsErr)) {
                        const float mildRatio = std::max(targetRatio, 0.75f);
                        if (!trySimplify(mildRatio, simplified, rawAbsErr)) {
                            for (uint32_t gv : localToGlobal) {
                                globalToLocal[gv] = UINT32_MAX;
                            }
                            continue;
                        }
                    }
                }

                const size_t maxParents = meshopt_buildMeshletsBound(
                    simplified.size(), profile.BaseMeshletProfile.MaxVertices, profile.BaseMeshletProfile.MaxTriangles);
                if (maxParents == 0u) {
                    for (uint32_t gv : localToGlobal) {
                        globalToLocal[gv] = UINT32_MAX;
                    }
                    continue;
                }

                std::vector<meshopt_Meshlet> pMeshlets(maxParents);
                std::vector<unsigned int> pVerts(std::max<size_t>(simplified.size(), maxParents * profile.BaseMeshletProfile.MaxVertices));
                std::vector<unsigned char> pTris(std::max<size_t>(simplified.size(), maxParents * profile.BaseMeshletProfile.MaxTriangles * 3u));
                const size_t builtParents = meshopt_buildMeshlets(
                    pMeshlets.data(),
                    pVerts.data(),
                    pTris.data(),
                    simplified.data(),
                    simplified.size(),
                    &localPositions[0].x,
                    localVertCount,
                    sizeof(glm::vec3),
                    profile.BaseMeshletProfile.MaxVertices,
                    profile.BaseMeshletProfile.MaxTriangles,
                    profile.BaseMeshletProfile.ConeWeight);
                if (builtParents == 0u) {
                    for (uint32_t gv : localToGlobal) {
                        globalToLocal[gv] = UINT32_MAX;
                    }
                    continue;
                }

                glm::vec3 gMin(std::numeric_limits<float>::max());
                glm::vec3 gMax(std::numeric_limits<float>::lowest());
                for (uint32_t lv : localChildIndices) {
                    gMin = glm::min(gMin, localPositions[lv]);
                    gMax = glm::max(gMax, localPositions[lv]);
                }
                for (uint32_t lv : simplified) {
                    gMin = glm::min(gMin, localPositions[lv]);
                    gMax = glm::max(gMax, localPositions[lv]);
                }
                glm::vec3 groupCenter = 0.5f * (gMin + gMax);
                float groupRadius = 0.0f;
                for (uint32_t lv : localChildIndices) {
                    groupRadius = std::max(groupRadius, glm::length(localPositions[lv] - groupCenter));
                }
                for (uint32_t lv : simplified) {
                    groupRadius = std::max(groupRadius, glm::length(localPositions[lv] - groupCenter));
                }
                groupRadius = groupRadius * (1.0f + 1e-5f) + 1e-5f;
                for (uint32_t cIdx : work.Members) {
                    const auto& cn = data.Nodes[cIdx];
                    ExpandSphereToEncloseSphere(groupCenter, groupRadius, cn.SelfSphereCenter, cn.SelfSphereRadius);
                }

                const float cleanRawErr = std::isfinite(rawAbsErr) && rawAbsErr > 0.0f ? rawAbsErr : 1e-5f;
                const float groupError = std::max(maxChildSelfError + 1e-5f, cleanRawErr);

                std::vector<EdgeKey> globalBoundaryEdges = localBoundaryEdges;
                for (EdgeKey& ek : globalBoundaryEdges) {
                    ek = MakeEdgeKey(localToGlobal[ek.V0], localToGlobal[ek.V1]);
                }
                std::sort(globalBoundaryEdges.begin(), globalBoundaryEdges.end());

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
                group.ExteriorBoundaryEdgeCount = static_cast<uint32_t>(globalBoundaryEdges.size());
                group.ExteriorBoundaryHash = HashEdgeList(globalBoundaryEdges);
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

                for (size_t pi = 0u; pi < builtParents; ++pi) {
                    const meshopt_Meshlet& gm = pMeshlets[pi];
                    if (gm.triangle_count == 0u || gm.vertex_count < 3u) continue;

                    unsigned int* vPtr = pVerts.data() + gm.vertex_offset;
                    unsigned char* tPtr = pTris.data() + gm.triangle_offset;
                    if (profile.BaseMeshletProfile.OptimizeMeshletLocality) {
                        meshopt_optimizeMeshlet(vPtr, tPtr, gm.triangle_count, gm.vertex_count);
                    }
                    const meshopt_Bounds bounds = meshopt_computeMeshletBounds(
                        vPtr, tPtr, gm.triangle_count, &localPositions[0].x, localVertCount, sizeof(glm::vec3));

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
                        const uint32_t localVertIdx = vPtr[lv];
                        const uint32_t gv = localToGlobal[localVertIdx];
                        bMin = glm::min(bMin, localPositions[localVertIdx]);
                        bMax = glm::max(bMax, localPositions[localVertIdx]);
                        data.ClusterVertices.push_back(gv);
                        if (profile.PreserveArea) {
                            clusterVertexPosOverrides.push_back(localPositions[localVertIdx]);
                        }
                        uint8_t bf = 0u;
                        if (localIsExterior[localVertIdx] != 0u || localLock[localVertIdx] != 0u) {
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
                    idSeed.clear();
                    idSeed.push_back(pNode.Level);
                    idSeed.push_back(pNode.MaterialSlot);
                    idSeed.push_back(groupIndex);
                    idSeed.push_back(gm.vertex_count);
                    idSeed.push_back(gm.triangle_count);
                    idSeed.insert(idSeed.end(), data.ClusterVertices.begin() + pNode.VertexOffset, data.ClusterVertices.end());
                    pNode.StableNodeID = ComputeStableDigestU64(
                        "KITE_CDAG_NODE_PAR", data.SourceGeometryHash, pNode.Level, pNode.NodeIndex, idSeed);

                    data.Nodes.push_back(pNode);
                    data.GroupParentNodes.push_back(pNode.NodeIndex);
                    nextBySlot[work.MaterialSlot].push_back(pNode.NodeIndex);
                    ++group.ParentCount;
                    maxBuiltLevel = std::max(maxBuiltLevel, pNode.Level);
                }

                for (uint32_t gv : localToGlobal) {
                    globalToLocal[gv] = UINT32_MAX;
                }

                data.Groups.push_back(group);
                builtAnyGroup = true;
            }

            if (activeMarkedSlot != UINT32_MAX) {
                for (uint32_t gv : slotLevelSharedVerts[activeMarkedSlot]) {
                    globalSharedFlag[gv] = 0u;
                }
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

        PopulateQuantizedClusterData(
            source, data,
            profile.PreserveArea ? std::span<const glm::vec3>(clusterVertexPosOverrides) : std::span<const glm::vec3>{});
        BuildClusterBVH(data);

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

} // namespace Kite
