#include "StaticClusterDAGBuilderInternal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>

namespace Kite::Detail::ClusterDAG {

    bool IsFiniteVec3(const glm::vec3& v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    QuantizedPosKey MakePosKey(const glm::vec3& p) {
        auto quant = [](float v) -> int64_t {
            const double clean = (std::fabs(static_cast<double>(v)) < 1e-12) ? 0.0 : static_cast<double>(v);
            return static_cast<int64_t>(std::llround(clean * 100000.0));
        };
        return { quant(p.x), quant(p.y), quant(p.z) };
    }

    EdgeKey MakeEdgeKey(uint32_t a, uint32_t b) {
        return (a <= b) ? EdgeKey{ a, b } : EdgeKey{ b, a };
    }

    std::vector<EdgeKey> ComputeOddBoundaryEdges(std::span<const uint32_t> indices) {
        std::vector<uint64_t> edges;
        edges.reserve(indices.size());
        for (size_t i = 0u; i + 2u < indices.size(); i += 3u) {
            edges.push_back(MakeEdgeKeyU64(indices[i + 0u], indices[i + 1u]));
            edges.push_back(MakeEdgeKeyU64(indices[i + 1u], indices[i + 2u]));
            edges.push_back(MakeEdgeKeyU64(indices[i + 2u], indices[i + 0u]));
        }
        std::sort(edges.begin(), edges.end());
        std::vector<EdgeKey> boundary;
        boundary.reserve(edges.size() / 4u);
        size_t i = 0u;
        while (i < edges.size()) {
            size_t j = i + 1u;
            while (j < edges.size() && edges[j] == edges[i]) {
                ++j;
            }
            if (((j - i) & 1u) != 0u) {
                const uint64_t ek = edges[i];
                boundary.push_back(EdgeKey{ static_cast<uint32_t>(ek >> 32u), static_cast<uint32_t>(ek & 0xFFFFFFFFull) });
            }
            i = j;
        }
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

    namespace {

        struct BVHLeafBatch {
            glm::vec3 BoundsMin{ 0.0f };
            glm::vec3 BoundsMax{ 0.0f };
            glm::vec3 Centroid{ 0.0f };
            glm::vec3 LODSphereCenter{ 0.0f };
            float LODSphereRadius = 0.0f;
            float MaxParentError = 0.0f;
            float MinSelfError = 0.0f;
            uint32_t ClusterOffset = 0u;
            uint32_t ClusterCount = 0u;
            uint32_t FirstClusterIndex = 0u;
            uint32_t MaxLevel = 0u;
            uint32_t MaterialMaskOrSlot = kStaticClusterDAGInvalidIndex;
        };

        struct BVHBuildItem {
            bool IsLeaf = false;
            uint32_t Index = 0u;
            uint32_t Depth = 1u;
            glm::vec3 BoundsMin{ 0.0f };
            glm::vec3 BoundsMax{ 0.0f };
            glm::vec3 Centroid{ 0.0f };
            glm::vec3 LODSphereCenter{ 0.0f };
            float LODSphereRadius = 0.0f;
            float MaxParentError = 0.0f;
            float MinSelfError = 0.0f;
            uint32_t MaxLevel = 0u;
            uint32_t MaterialMaskOrSlot = kStaticClusterDAGInvalidIndex;
        };

        ClusterBVHChildSlot MakeBVHSlotFromItem(const BVHBuildItem& item, const std::vector<BVHLeafBatch>& leafBatches) {
            ClusterBVHChildSlot slot{};
            slot.BoundsMinAndMaxParentError = glm::vec4(item.BoundsMin, item.MaxParentError);
            slot.BoundsMaxAndMinSelfError = glm::vec4(item.BoundsMax, item.MinSelfError);
            slot.LODSphere = glm::vec4(item.LODSphereCenter, item.LODSphereRadius);
            slot.Flags = kStaticClusterBVHSlotFlagValid | ((item.MaxLevel & 0xFFu) << 8u);
            slot.MaterialMaskOrSlot = item.MaterialMaskOrSlot;
            if (item.IsLeaf) {
                const BVHLeafBatch& b = leafBatches[item.Index];
                slot.ChildOffset = b.ClusterOffset;
                slot.ChildCount = b.ClusterCount;
                slot.Flags |= kStaticClusterBVHSlotFlagLeaf;
            } else {
                slot.ChildOffset = item.Index;
                slot.ChildCount = 1u;
            }
            return slot;
        }

        BVHBuildItem MergeBVHItemsIntoNode(std::span<const BVHBuildItem> children,
                                           const std::vector<BVHLeafBatch>& leafBatches,
                                           std::vector<ClusterBVHNode>& outNodes) {
            ClusterBVHNode node{};
            BVHBuildItem outItem{};
            outItem.IsLeaf = false;
            outItem.Index = static_cast<uint32_t>(outNodes.size());
            outItem.Depth = 1u;
            outItem.BoundsMin = glm::vec3(std::numeric_limits<float>::max());
            outItem.BoundsMax = glm::vec3(std::numeric_limits<float>::lowest());
            outItem.MaxParentError = 0.0f;
            outItem.MinSelfError = std::numeric_limits<float>::max();
            outItem.MaxLevel = 0u;
            outItem.MaterialMaskOrSlot = children[0].MaterialMaskOrSlot;

            for (size_t i = 0u; i < children.size(); ++i) {
                const BVHBuildItem& ch = children[i];
                node.Children[i] = MakeBVHSlotFromItem(ch, leafBatches);
                outItem.BoundsMin = glm::min(outItem.BoundsMin, ch.BoundsMin);
                outItem.BoundsMax = glm::max(outItem.BoundsMax, ch.BoundsMax);
                outItem.MaxParentError = std::max(outItem.MaxParentError, ch.MaxParentError);
                outItem.MinSelfError = std::min(outItem.MinSelfError, ch.MinSelfError);
                outItem.MaxLevel = std::max(outItem.MaxLevel, ch.MaxLevel);
                if (outItem.MaterialMaskOrSlot != ch.MaterialMaskOrSlot) {
                    outItem.MaterialMaskOrSlot = kStaticClusterDAGInvalidIndex;
                }
                const uint32_t childSlotDepth = ch.IsLeaf ? 1u : (1u + ch.Depth);
                outItem.Depth = std::max(outItem.Depth, childSlotDepth);
                if (i == 0u) {
                    outItem.LODSphereCenter = ch.LODSphereCenter;
                    outItem.LODSphereRadius = ch.LODSphereRadius;
                } else {
                    ExpandSphereToEncloseSphere(
                        outItem.LODSphereCenter, outItem.LODSphereRadius, ch.LODSphereCenter, ch.LODSphereRadius);
                }
            }
            if (outItem.MinSelfError == std::numeric_limits<float>::max()) {
                outItem.MinSelfError = 0.0f;
            }
            outItem.Centroid = 0.5f * (outItem.BoundsMin + outItem.BoundsMax);
            outNodes.push_back(node);
            return outItem;
        }

        BVHBuildItem BuildSpatial4WayBVH(std::span<uint32_t> batchOrder,
                                         const std::vector<BVHLeafBatch>& batches,
                                         std::vector<ClusterBVHNode>& outNodes) {
            auto makeLeafItem = [&](uint32_t batchIdx) -> BVHBuildItem {
                const BVHLeafBatch& b = batches[batchIdx];
                BVHBuildItem item{};
                item.IsLeaf = true;
                item.Index = batchIdx;
                item.Depth = 1u;
                item.BoundsMin = b.BoundsMin;
                item.BoundsMax = b.BoundsMax;
                item.Centroid = b.Centroid;
                item.LODSphereCenter = b.LODSphereCenter;
                item.LODSphereRadius = b.LODSphereRadius;
                item.MaxParentError = b.MaxParentError;
                item.MinSelfError = b.MinSelfError;
                item.MaxLevel = b.MaxLevel;
                item.MaterialMaskOrSlot = b.MaterialMaskOrSlot;
                return item;
            };

            if (batchOrder.size() == 1u) {
                return makeLeafItem(batchOrder[0]);
            }
            if (batchOrder.size() <= kStaticClusterDAGBVHFanout) {
                std::vector<BVHBuildItem> leafItems;
                leafItems.reserve(batchOrder.size());
                for (uint32_t bi : batchOrder) {
                    leafItems.push_back(makeLeafItem(bi));
                }
                return MergeBVHItemsIntoNode(leafItems, batches, outNodes);
            }

            auto splitOnLongestAxis = [&](std::span<uint32_t> sub, size_t mid) {
                glm::vec3 cMin(std::numeric_limits<float>::max());
                glm::vec3 cMax(std::numeric_limits<float>::lowest());
                for (uint32_t bi : sub) {
                    cMin = glm::min(cMin, batches[bi].Centroid);
                    cMax = glm::max(cMax, batches[bi].Centroid);
                }
                const glm::vec3 ext = cMax - cMin;
                uint32_t axis = 0u;
                if (ext.y > ext.x && ext.y >= ext.z) axis = 1u;
                else if (ext.z > ext.x && ext.z > ext.y) axis = 2u;

                std::nth_element(sub.begin(), sub.begin() + mid, sub.end(), [&](uint32_t a, uint32_t b) {
                    const BVHLeafBatch& ba = batches[a];
                    const BVHLeafBatch& bb = batches[b];
                    const float va = ba.Centroid[axis];
                    const float vb = bb.Centroid[axis];
                    if (va != vb) return va < vb;
                    return std::tie(ba.Centroid.x, ba.Centroid.y, ba.Centroid.z, ba.FirstClusterIndex) <
                           std::tie(bb.Centroid.x, bb.Centroid.y, bb.Centroid.z, bb.FirstClusterIndex);
                });
            };

            const size_t n = batchOrder.size();
            const size_t mid = n / 2u;
            splitOnLongestAxis(batchOrder, mid);

            const size_t q1 = mid / 2u;
            if (mid >= 2u && q1 > 0u) {
                splitOnLongestAxis(batchOrder.subspan(0u, mid), q1);
            }
            const size_t rightLen = n - mid;
            const size_t q3Rel = rightLen / 2u;
            if (rightLen >= 2u && q3Rel > 0u) {
                splitOnLongestAxis(batchOrder.subspan(mid, rightLen), q3Rel);
            }

            const std::pair<size_t, size_t> spans[4] = {
                { 0u, q1 },
                { q1, mid - q1 },
                { mid, q3Rel },
                { mid + q3Rel, rightLen - q3Rel }
            };

            std::vector<BVHBuildItem> children;
            children.reserve(4u);
            for (const auto& [off, cnt] : spans) {
                if (cnt == 0u) continue;
                children.push_back(BuildSpatial4WayBVH(batchOrder.subspan(off, cnt), batches, outNodes));
            }
            return MergeBVHItemsIntoNode(children, batches, outNodes);
        }

    } // namespace

    void BuildClusterBVH(StaticClusterDAGData& data) {
        data.BVHNodes.clear();
        data.BVHClusterIndices.clear();
        data.RootBVHNodeIndex = 0u;
        data.MaxBVHDepth = 0u;
        if (data.Nodes.empty()) {
            return;
        }

        std::vector<BVHLeafBatch> leafBatches;
        leafBatches.reserve(data.Groups.size() + (data.RootNodeIndices.size() + 3u) / 4u + 1u);
        data.BVHClusterIndices.reserve(data.Nodes.size());

        auto appendBatch = [&](std::span<const uint32_t> memberNodes) -> uint32_t {
            BVHLeafBatch batch{};
            batch.ClusterOffset = static_cast<uint32_t>(data.BVHClusterIndices.size());
            batch.ClusterCount = static_cast<uint32_t>(memberNodes.size());
            batch.FirstClusterIndex = memberNodes[0];
            batch.BoundsMin = glm::vec3(std::numeric_limits<float>::max());
            batch.BoundsMax = glm::vec3(std::numeric_limits<float>::lowest());
            batch.MaxParentError = 0.0f;
            batch.MinSelfError = std::numeric_limits<float>::max();
            batch.MaxLevel = 0u;
            batch.MaterialMaskOrSlot = data.Nodes[memberNodes[0]].MaterialSlot;

            for (size_t i = 0u; i < memberNodes.size(); ++i) {
                const uint32_t ni = memberNodes[i];
                const auto& n = data.Nodes[ni];
                data.BVHClusterIndices.push_back(ni);
                batch.BoundsMin = glm::min(batch.BoundsMin, n.BoundsMin);
                batch.BoundsMax = glm::max(batch.BoundsMax, n.BoundsMax);
                batch.MaxParentError = std::max(batch.MaxParentError, n.ParentError);
                batch.MinSelfError = std::min(batch.MinSelfError, n.SelfError);
                batch.MaxLevel = std::max(batch.MaxLevel, n.Level);
                if (batch.MaterialMaskOrSlot != n.MaterialSlot) {
                    batch.MaterialMaskOrSlot = kStaticClusterDAGInvalidIndex;
                }
                if (i == 0u) {
                    batch.LODSphereCenter = n.SelfSphereCenter;
                    batch.LODSphereRadius = n.SelfSphereRadius;
                } else {
                    ExpandSphereToEncloseSphere(
                        batch.LODSphereCenter, batch.LODSphereRadius, n.SelfSphereCenter, n.SelfSphereRadius);
                }
                ExpandSphereToEncloseSphere(
                    batch.LODSphereCenter, batch.LODSphereRadius, n.ParentSphereCenter, n.ParentSphereRadius);
            }
            if (batch.MinSelfError == std::numeric_limits<float>::max()) {
                batch.MinSelfError = 0.0f;
            }
            batch.Centroid = 0.5f * (batch.BoundsMin + batch.BoundsMax);
            const uint32_t idx = static_cast<uint32_t>(leafBatches.size());
            leafBatches.push_back(batch);
            return idx;
        };

        std::vector<uint32_t> rootBucket;
        {
            std::vector<uint32_t> rootsSorted = data.RootNodeIndices;
            std::sort(rootsSorted.begin(), rootsSorted.end(), [&](uint32_t a, uint32_t b) {
                const auto& na = data.Nodes[a];
                const auto& nb = data.Nodes[b];
                if (na.MaterialSlot != nb.MaterialSlot) return na.MaterialSlot < nb.MaterialSlot;
                const glm::vec3 ca = 0.5f * (na.BoundsMin + na.BoundsMax);
                const glm::vec3 cb = 0.5f * (nb.BoundsMin + nb.BoundsMax);
                return std::tie(ca.x, ca.y, ca.z, a) < std::tie(cb.x, cb.y, cb.z, b);
            });
            size_t cursor = 0u;
            while (cursor < rootsSorted.size()) {
                const uint32_t slot = data.Nodes[rootsSorted[cursor]].MaterialSlot;
                size_t endSameSlot = cursor + 1u;
                while (endSameSlot < rootsSorted.size() &&
                       data.Nodes[rootsSorted[endSameSlot]].MaterialSlot == slot &&
                       (endSameSlot - cursor) < kStaticClusterDAGBVHFanout) {
                    ++endSameSlot;
                }
                rootBucket.push_back(appendBatch(std::span<const uint32_t>(rootsSorted.data() + cursor, endSameSlot - cursor)));
                cursor = endSameSlot;
            }
        }

        std::map<uint32_t, std::vector<uint32_t>> levelBuckets;
        for (const auto& g : data.Groups) {
            levelBuckets[g.ChildLevel].push_back(
                appendBatch(std::span<const uint32_t>(data.GroupChildNodes.data() + g.ChildOffset, g.ChildCount)));
        }

        std::vector<BVHBuildItem> bucketRoots;
        bucketRoots.reserve(1u + levelBuckets.size());
        if (!rootBucket.empty()) {
            bucketRoots.push_back(BuildSpatial4WayBVH(rootBucket, leafBatches, data.BVHNodes));
        }
        for (auto& [lvl, bucket] : levelBuckets) {
            (void)lvl;
            if (!bucket.empty()) {
                bucketRoots.push_back(BuildSpatial4WayBVH(bucket, leafBatches, data.BVHNodes));
            }
        }

        if (bucketRoots.size() == 1u && bucketRoots[0].IsLeaf) {
            std::array<BVHBuildItem, 1> single = { bucketRoots[0] };
            bucketRoots[0] = MergeBVHItemsIntoNode(single, leafBatches, data.BVHNodes);
        } else {
            while (bucketRoots.size() > 1u) {
                std::sort(bucketRoots.begin(), bucketRoots.end(), [](const BVHBuildItem& a, const BVHBuildItem& b) {
                    const uint32_t da = a.IsLeaf ? 0u : a.Depth;
                    const uint32_t db = b.IsLeaf ? 0u : b.Depth;
                    if (da != db) return da < db;
                    return std::tie(a.MaxParentError, a.Index) < std::tie(b.MaxParentError, b.Index);
                });
                const size_t mergeCount = std::min<size_t>(kStaticClusterDAGBVHFanout, bucketRoots.size());
                const BVHBuildItem merged = MergeBVHItemsIntoNode(
                    std::span<const BVHBuildItem>(bucketRoots.data(), mergeCount), leafBatches, data.BVHNodes);
                bucketRoots.erase(bucketRoots.begin(), bucketRoots.begin() + mergeCount);
                bucketRoots.push_back(merged);
            }
        }

        const BVHBuildItem rootItem = bucketRoots[0];
        uint32_t oldRootIdx = rootItem.Index;
        data.MaxBVHDepth = rootItem.Depth;
        if (oldRootIdx != 0u) {
            std::swap(data.BVHNodes[0], data.BVHNodes[oldRootIdx]);
            for (auto& bNode : data.BVHNodes) {
                for (uint32_t si = 0u; si < kStaticClusterDAGBVHFanout; ++si) {
                    auto& slot = bNode.Children[si];
                    if ((slot.Flags & kStaticClusterBVHSlotFlagValid) != 0u &&
                        (slot.Flags & kStaticClusterBVHSlotFlagLeaf) == 0u) {
                        if (slot.ChildOffset == oldRootIdx) slot.ChildOffset = 0u;
                        else if (slot.ChildOffset == 0u) slot.ChildOffset = oldRootIdx;
                    }
                }
            }
        }
        data.RootBVHNodeIndex = 0u;
    }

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

    uint32_t AlignUp(uint32_t v, uint32_t a) {
        return (v + (a - 1u)) & ~(a - 1u);
    }

    bool ExtractQuantizedDelta(const QuantizedClusterVertex& v, int32_t& outDX, int32_t& outDY, int32_t& outDZ) {
        outDX = static_cast<int32_t>(v.Word0 & 0x3FFFu) - kStaticClusterDAGQuantizedDeltaBias;
        outDY = static_cast<int32_t>((v.Word0 >> 14u) & 0x3FFFu) - kStaticClusterDAGQuantizedDeltaBias;
        outDZ = static_cast<int32_t>(v.Word1 & 0x3FFFu) - kStaticClusterDAGQuantizedDeltaBias;
        return outDX >= kStaticClusterDAGQuantizedDeltaMin && outDX <= kStaticClusterDAGQuantizedDeltaMax &&
               outDY >= kStaticClusterDAGQuantizedDeltaMin && outDY <= kStaticClusterDAGQuantizedDeltaMax &&
               outDZ >= kStaticClusterDAGQuantizedDeltaMin && outDZ <= kStaticClusterDAGQuantizedDeltaMax;
    }

    void PopulateQuantizedClusterData(const KiteMeshSource& source,
                                      StaticClusterDAGData& data,
                                      std::span<const glm::vec3> clusterVertexPosOverrides) {
        const uint32_t vertexCount = static_cast<uint32_t>(source.Vertices.size());
        const bool hasPosOverrides = (clusterVertexPosOverrides.size() == data.ClusterVertices.size() && !data.ClusterVertices.empty());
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

        double maxAbsCoord = 0.0;
        if (hasPosOverrides) {
            for (const auto& v : clusterVertexPosOverrides) {
                maxAbsCoord = std::max(maxAbsCoord, static_cast<double>(std::fabs(v.x)));
                maxAbsCoord = std::max(maxAbsCoord, static_cast<double>(std::fabs(v.y)));
                maxAbsCoord = std::max(maxAbsCoord, static_cast<double>(std::fabs(v.z)));
            }
        } else {
            for (const auto& v : source.Vertices) {
                maxAbsCoord = std::max(maxAbsCoord, static_cast<double>(std::fabs(v.x)));
                maxAbsCoord = std::max(maxAbsCoord, static_cast<double>(std::fabs(v.y)));
                maxAbsCoord = std::max(maxAbsCoord, static_cast<double>(std::fabs(v.z)));
            }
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
            globalGridX[vi] = StaticClusterDAGBuilder::QuantizePositionAxis(source.Vertices[vi].x, chosenStepShift);
            globalGridY[vi] = StaticClusterDAGBuilder::QuantizePositionAxis(source.Vertices[vi].y, chosenStepShift);
            globalGridZ[vi] = StaticClusterDAGBuilder::QuantizePositionAxis(source.Vertices[vi].z, chosenStepShift);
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
                const uint32_t slotIdx = n.VertexOffset + lv;
                const uint32_t gv = data.ClusterVertices[slotIdx];
                const int64_t qx = (hasPosOverrides && n.Level > 0u)
                    ? StaticClusterDAGBuilder::QuantizePositionAxis(clusterVertexPosOverrides[slotIdx].x, chosenStepShift)
                    : globalGridX[gv];
                const int64_t qy = (hasPosOverrides && n.Level > 0u)
                    ? StaticClusterDAGBuilder::QuantizePositionAxis(clusterVertexPosOverrides[slotIdx].y, chosenStepShift)
                    : globalGridY[gv];
                const int64_t qz = (hasPosOverrides && n.Level > 0u)
                    ? StaticClusterDAGBuilder::QuantizePositionAxis(clusterVertexPosOverrides[slotIdx].z, chosenStepShift)
                    : globalGridZ[gv];
                qMinX = std::min<int64_t>(qMinX, qx);
                qMinY = std::min<int64_t>(qMinY, qy);
                qMinZ = std::min<int64_t>(qMinZ, qz);
                qMaxX = std::max<int64_t>(qMaxX, qx);
                qMaxY = std::max<int64_t>(qMaxY, qy);
                qMaxZ = std::max<int64_t>(qMaxZ, qz);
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
                const uint32_t slotIdx = n.VertexOffset + lv;
                const uint32_t gv = data.ClusterVertices[slotIdx];
                const glm::vec2 uv = hasQuantUVs ? source.UVs[gv] : glm::vec2(0.0f);
                const bool isExterior = (data.ClusterVertexBoundaryFlags[slotIdx] & kStaticClusterDAGVertexBoundaryExterior) != 0u;
                const glm::vec3& encPos = (hasPosOverrides && n.Level > 0u)
                    ? clusterVertexPosOverrides[slotIdx]
                    : source.Vertices[gv];
                data.QuantizedClusterVertices[slotIdx] = StaticClusterDAGBuilder::EncodeQuantizedClusterVertex(
                    ch,
                    encPos,
                    smoothNormals[gv],
                    smoothTangents[gv],
                    smoothTangentSigns[gv],
                    vertexHasTangent[gv] != 0u,
                    uv,
                    isExterior);
            }
        }
    }

} // namespace Kite::Detail::ClusterDAG
