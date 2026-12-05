#include <Kite/SkeletalClusterData.hpp>

#include <meshoptimizer.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <tuple>
#include <vector>

namespace Kite {

    namespace {

        constexpr uint32_t AlignUpU32(uint32_t v, uint32_t align) noexcept {
            return (v + (align - 1u)) & ~(align - 1u);
        }

        void ExpandSphereToEnclose(glm::vec3& ioCenter, float& ioRadius,
                                   const glm::vec3& otherCenter, float otherRadius) noexcept {
            const glm::vec3 delta = otherCenter - ioCenter;
            const float dist = glm::length(delta);
            if (dist + otherRadius <= ioRadius) {
                return;
            }
            if (dist + ioRadius <= otherRadius) {
                ioCenter = otherCenter;
                ioRadius = otherRadius;
                return;
            }
            const float newRadius = 0.5f * (ioRadius + dist + otherRadius);
            if (dist > 1e-6f) {
                ioCenter += delta * ((newRadius - ioRadius) / dist);
            }
            ioRadius = newRadius;
        }

        struct SubmeshSpan {
            uint32_t IndexOffset = 0u;
            uint32_t IndexCount = 0u;
            uint32_t MaterialSlot = 0u;
        };

        struct BVHLeafBatch {
            uint32_t ClusterOffset = 0u;
            uint32_t ClusterCount = 0u;
            uint32_t MaterialMaskOrSlot = kStaticClusterDAGInvalidIndex;
            glm::vec3 BoundsMin{ 0.0f };
            glm::vec3 BoundsMax{ 0.0f };
            glm::vec3 Centroid{ 0.0f };
            glm::vec3 LODSphereCenter{ 0.0f };
            float LODSphereRadius = 0.0f;
            float MaxParentError = 1e30f;
            float MinSelfError = 0.0f;
        };

        struct BVHBuildItem {
            bool IsLeaf = false;
            uint32_t Index = 0u;
            uint32_t Depth = 0u;
            uint32_t MaterialMaskOrSlot = kStaticClusterDAGInvalidIndex;
            glm::vec3 BoundsMin{ 0.0f };
            glm::vec3 BoundsMax{ 0.0f };
            glm::vec3 Centroid{ 0.0f };
            glm::vec3 LODSphereCenter{ 0.0f };
            float LODSphereRadius = 0.0f;
            float MaxParentError = 1e30f;
            float MinSelfError = 0.0f;
        };

        ClusterBVHChildSlot MakeSlotFromItem(const BVHBuildItem& item, const std::vector<BVHLeafBatch>& batches) {
            ClusterBVHChildSlot slot{};
            slot.BoundsMinAndMaxParentError = glm::vec4(item.BoundsMin, item.MaxParentError);
            slot.BoundsMaxAndMinSelfError = glm::vec4(item.BoundsMax, item.MinSelfError);
            slot.LODSphere = glm::vec4(item.LODSphereCenter, item.LODSphereRadius);
            slot.Flags = kStaticClusterBVHSlotFlagValid;
            slot.MaterialMaskOrSlot = item.MaterialMaskOrSlot;
            if (item.IsLeaf) {
                const BVHLeafBatch& b = batches[item.Index];
                slot.ChildOffset = b.ClusterOffset;
                slot.ChildCount = b.ClusterCount;
                slot.Flags |= kStaticClusterBVHSlotFlagLeaf;
            } else {
                slot.ChildOffset = item.Index;
                slot.ChildCount = 1u;
            }
            return slot;
        }

        BVHBuildItem MergeBVHItems(std::span<const BVHBuildItem> children,
                                   const std::vector<BVHLeafBatch>& batches,
                                   std::vector<ClusterBVHNode>& outNodes) {
            ClusterBVHNode node{};
            BVHBuildItem out{};
            out.IsLeaf = false;
            out.Index = static_cast<uint32_t>(outNodes.size());
            out.Depth = 1u;
            out.BoundsMin = glm::vec3(std::numeric_limits<float>::max());
            out.BoundsMax = glm::vec3(std::numeric_limits<float>::lowest());
            out.MaxParentError = 0.0f;
            out.MinSelfError = std::numeric_limits<float>::max();
            out.MaterialMaskOrSlot = children[0].MaterialMaskOrSlot;

            for (size_t i = 0u; i < children.size(); ++i) {
                const BVHBuildItem& ch = children[i];
                node.Children[i] = MakeSlotFromItem(ch, batches);
                out.BoundsMin = glm::min(out.BoundsMin, ch.BoundsMin);
                out.BoundsMax = glm::max(out.BoundsMax, ch.BoundsMax);
                out.MaxParentError = std::max(out.MaxParentError, ch.MaxParentError);
                out.MinSelfError = std::min(out.MinSelfError, ch.MinSelfError);
                if (out.MaterialMaskOrSlot != ch.MaterialMaskOrSlot) {
                    out.MaterialMaskOrSlot = kStaticClusterDAGInvalidIndex;
                }
                const uint32_t childDepth = ch.IsLeaf ? 1u : (1u + ch.Depth);
                out.Depth = std::max(out.Depth, childDepth);
                if (i == 0u) {
                    out.LODSphereCenter = ch.LODSphereCenter;
                    out.LODSphereRadius = ch.LODSphereRadius;
                } else {
                    ExpandSphereToEnclose(out.LODSphereCenter, out.LODSphereRadius, ch.LODSphereCenter, ch.LODSphereRadius);
                }
            }
            if (out.MinSelfError == std::numeric_limits<float>::max()) {
                out.MinSelfError = 0.0f;
            }
            out.Centroid = 0.5f * (out.BoundsMin + out.BoundsMax);
            outNodes.push_back(node);
            return out;
        }

        BVHBuildItem Build4WayBVHRecursive(std::span<uint32_t> batchOrder,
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
                return MergeBVHItems(leafItems, batches, outNodes);
            }

            glm::vec3 cMin(std::numeric_limits<float>::max());
            glm::vec3 cMax(std::numeric_limits<float>::lowest());
            for (uint32_t bi : batchOrder) {
                cMin = glm::min(cMin, batches[bi].Centroid);
                cMax = glm::max(cMax, batches[bi].Centroid);
            }
            const glm::vec3 ext = cMax - cMin;
            uint32_t axis = 0u;
            if (ext.y > ext.x && ext.y >= ext.z) axis = 1u;
            else if (ext.z > ext.x && ext.z > ext.y) axis = 2u;

            std::sort(batchOrder.begin(), batchOrder.end(), [&](uint32_t a, uint32_t b) {
                const float ca = batches[a].Centroid[axis];
                const float cb = batches[b].Centroid[axis];
                if (ca != cb) return ca < cb;
                return a < b;
            });

            std::array<BVHBuildItem, kStaticClusterDAGBVHFanout> childItems{};
            size_t childCount = 0u;
            const size_t n = batchOrder.size();
            for (size_t q = 0u; q < kStaticClusterDAGBVHFanout; ++q) {
                const size_t begin = (q * n) / kStaticClusterDAGBVHFanout;
                const size_t end = ((q + 1u) * n) / kStaticClusterDAGBVHFanout;
                if (begin < end) {
                    childItems[childCount++] = Build4WayBVHRecursive(batchOrder.subspan(begin, end - begin), batches, outNodes);
                }
            }
            return MergeBVHItems(std::span<const BVHBuildItem>(childItems.data(), childCount), batches, outNodes);
        }

        struct SCLUSectionHeaderV1 {
            char Magic[4] = { 'S', 'C', 'L', 'U' };
            uint32_t SchemaVersion = kSkeletalClusterSchemaVersion;
            uint32_t SourceVertexCount = 0u;
            uint32_t SourceIndexCount = 0u;
            uint32_t MaxVerticesPerCluster = kSkeletalClusterMaxVertices;
            uint32_t MaxTrianglesPerCluster = kSkeletalClusterMaxTriangles;
            uint32_t RootBVHNodeIndex = 0u;
            uint32_t MaxBVHDepth = 0u;
            uint32_t ClusterCount = 0u;
            uint32_t ClusterVertexIndexCount = 0u;
            uint32_t LocalTriangleByteCount = 0u;
            uint32_t ClusterBoneIndexCount = 0u;
            uint32_t BVHNodeCount = 0u;
            uint32_t BVHClusterIndexCount = 0u;
            uint32_t Flags = 0u;
            uint32_t Reserved = 0u;
        };
        static_assert(sizeof(SCLUSectionHeaderV1) == 64u, "SCLUSectionHeaderV1 must be 64 bytes");

        bool ValidateBasicCounts(const SkeletalClusterData& clusters, std::string* outError) {
            auto fail = [&](std::string msg) {
                if (outError) *outError = std::move(msg);
                return false;
            };
            if (clusters.SchemaVersion != kSkeletalClusterSchemaVersion) {
                return fail("SkeletalClusterData schema version mismatch");
            }
            if (clusters.SourceVertexCount == 0u || clusters.SourceIndexCount == 0u ||
                (clusters.SourceIndexCount % 3u) != 0u) {
                return fail("SkeletalClusterData has invalid source vertex or index counts");
            }
            if (clusters.Clusters.empty() || clusters.BVHNodes.empty()) {
                return fail("SkeletalClusterData must contain clusters and BVH nodes");
            }
            if (clusters.RootBVHNodeIndex >= clusters.BVHNodes.size()) {
                return fail("SkeletalClusterData RootBVHNodeIndex out of bounds");
            }
            if (clusters.BVHClusterIndices.size() != clusters.Clusters.size()) {
                return fail("SkeletalClusterData BVHClusterIndices count mismatch");
            }

            uint64_t totalClusterTris = 0ull;
            for (size_t ci = 0u; ci < clusters.Clusters.size(); ++ci) {
                const auto& desc = clusters.Clusters[ci];
                const uint32_t vOff = desc.VertexAndTriRange.x;
                const uint32_t vCnt = desc.VertexAndTriRange.y;
                const uint32_t tOff = desc.VertexAndTriRange.z;
                const uint32_t tCnt = desc.VertexAndTriRange.w;
                const uint32_t bOff = desc.BoneAndMaterialRange.x;
                const uint32_t bCnt = desc.BoneAndMaterialRange.y;

                if (vCnt < 3u || vCnt > clusters.MaxVerticesPerCluster ||
                    tCnt == 0u || tCnt > clusters.MaxTrianglesPerCluster) {
                    return fail("Skeletal cluster vertex or triangle count out of bounds");
                }
                if (static_cast<uint64_t>(vOff) + vCnt > clusters.ClusterVertexIndices.size()) {
                    return fail("Skeletal cluster vertex index range out of bounds");
                }
                if (static_cast<uint64_t>(tOff) + static_cast<uint64_t>(tCnt) * 3ull > clusters.ClusterLocalTriangles.size()) {
                    return fail("Skeletal cluster local triangle range out of bounds");
                }
                if (static_cast<uint64_t>(bOff) + bCnt > clusters.ClusterBoneIndices.size()) {
                    return fail("Skeletal cluster active bone index range out of bounds");
                }
                if (!std::isfinite(desc.BindSphere.w) || desc.BindSphere.w < 0.0f ||
                    !std::isfinite(desc.BindBoundsMinAndError.w) || desc.BindBoundsMinAndError.w < 0.0f) {
                    return fail("Skeletal cluster has invalid bind sphere or error");
                }
                for (uint32_t lv = 0u; lv < vCnt; ++lv) {
                    if (clusters.ClusterVertexIndices[vOff + lv] >= clusters.SourceVertexCount) {
                        return fail("Skeletal cluster references out-of-bounds canonical vertex index");
                    }
                }
                for (uint32_t ti = 0u; ti < tCnt * 3u; ++ti) {
                    if (clusters.ClusterLocalTriangles[tOff + ti] >= vCnt) {
                        return fail("Skeletal cluster local triangle index exceeds cluster vertex count");
                    }
                }
                totalClusterTris += tCnt;
            }

            if (totalClusterTris * 3ull != clusters.SourceIndexCount) {
                return fail("Skeletal clusters do not partition exact source triangle count");
            }

            for (uint32_t idx : clusters.BVHClusterIndices) {
                if (idx >= clusters.Clusters.size()) {
                    return fail("Skeletal BVHClusterIndices entry out of bounds");
                }
            }
            for (const auto& node : clusters.BVHNodes) {
                for (const auto& slot : node.Children) {
                    if ((slot.Flags & kStaticClusterBVHSlotFlagValid) == 0u) continue;
                    if ((slot.Flags & kStaticClusterBVHSlotFlagLeaf) != 0u) {
                        if (slot.ChildCount == 0u ||
                            static_cast<uint64_t>(slot.ChildOffset) + slot.ChildCount > clusters.BVHClusterIndices.size()) {
                            return fail("Skeletal BVH leaf child range out of bounds");
                        }
                    } else if (slot.ChildOffset >= clusters.BVHNodes.size()) {
                        return fail("Skeletal BVH internal child index out of bounds");
                    }
                }
            }
            return true;
        }

    } // namespace

    SkeletalClusterBuildResult SkeletalClusterBuilder::Build(const SkeletalMeshData& source,
                                                             const SkeletalClusterBuildProfile& profile) {
        SkeletalClusterBuildResult result{};
        auto fail = [&](std::string msg) {
            result.Success = false;
            result.ErrorMessage = std::move(msg);
            return result;
        };

        std::string valErr;
        if (!source.Validate(&valErr)) {
            return fail("Source SkeletalMeshData invalid: " + valErr);
        }

        const uint32_t maxVerts = std::clamp(profile.MaxVertices, 3u, kSkeletalClusterMaxVertices);
        const uint32_t maxTris = std::clamp(profile.MaxTriangles, 1u, kSkeletalClusterMaxTriangles);
        const uint32_t leafClusterCap = std::clamp(profile.MaxClustersPerLeaf, 1u, 16u);
        const size_t vertexCount = source.Vertices.size();
        const size_t indexCount = source.Indices.size();

        std::vector<SubmeshSpan> spans;
        if (source.Submeshes.empty()) {
            spans.push_back({ 0u, static_cast<uint32_t>(indexCount), 0u });
        } else {
            spans.reserve(source.Submeshes.size());
            for (const auto& sm : source.Submeshes) {
                spans.push_back({ sm.FirstIndex, sm.IndexCount, sm.MaterialSlot });
            }
        }

        SkeletalClusterData data{};
        data.SchemaVersion = kSkeletalClusterSchemaVersion;
        data.SourceVertexCount = static_cast<uint32_t>(vertexCount);
        data.SourceIndexCount = static_cast<uint32_t>(indexCount);
        data.MaxVerticesPerCluster = maxVerts;
        data.MaxTrianglesPerCluster = maxTris;

        std::vector<uint32_t> activeBonesScratch;

        for (const auto& span : spans) {
            const size_t maxMeshlets = meshopt_buildMeshletsBound(span.IndexCount, maxVerts, maxTris);
            if (maxMeshlets == 0u) {
                return fail("meshopt_buildMeshletsBound returned 0");
            }
            std::vector<meshopt_Meshlet> meshlets(maxMeshlets);
            std::vector<unsigned int> mlVertices(std::max<size_t>(span.IndexCount, maxMeshlets * maxVerts));
            std::vector<unsigned char> mlTriangles(std::max<size_t>(span.IndexCount, maxMeshlets * maxTris * 3u));

            const size_t builtCount = meshopt_buildMeshlets(
                meshlets.data(),
                mlVertices.data(),
                mlTriangles.data(),
                source.Indices.data() + span.IndexOffset,
                span.IndexCount,
                &source.Vertices[0].Position.x,
                vertexCount,
                sizeof(SkeletalVertex),
                maxVerts,
                maxTris,
                std::clamp(profile.ConeWeight, 0.0f, 1.0f));
            if (builtCount == 0u) {
                return fail("meshopt_buildMeshlets produced 0 clusters");
            }

            for (size_t mi = 0u; mi < builtCount; ++mi) {
                const meshopt_Meshlet& gm = meshlets[mi];
                if (gm.triangle_count == 0u || gm.vertex_count < 3u) continue;

                unsigned int* vPtr = mlVertices.data() + gm.vertex_offset;
                unsigned char* tPtr = mlTriangles.data() + gm.triangle_offset;
                meshopt_optimizeMeshlet(vPtr, tPtr, gm.triangle_count, gm.vertex_count);

                const meshopt_Bounds bounds = meshopt_computeMeshletBounds(
                    vPtr, tPtr, gm.triangle_count,
                    &source.Vertices[0].Position.x,
                    vertexCount,
                    sizeof(SkeletalVertex));

                SkeletalClusterDescriptor desc{};
                desc.VertexAndTriRange.x = static_cast<uint32_t>(data.ClusterVertexIndices.size());
                desc.VertexAndTriRange.y = gm.vertex_count;
                desc.VertexAndTriRange.z = static_cast<uint32_t>(data.ClusterLocalTriangles.size());
                desc.VertexAndTriRange.w = gm.triangle_count;

                glm::vec3 bMin(std::numeric_limits<float>::max());
                glm::vec3 bMax(std::numeric_limits<float>::lowest());
                activeBonesScratch.clear();

                for (uint32_t lv = 0u; lv < gm.vertex_count; ++lv) {
                    const uint32_t gv = vPtr[lv];
                    const SkeletalVertex& sv = source.Vertices[gv];
                    bMin = glm::min(bMin, sv.Position);
                    bMax = glm::max(bMax, sv.Position);
                    data.ClusterVertexIndices.push_back(gv);

                    for (int k = 0; k < 4; ++k) {
                        if (sv.JointWeights[k] > 1e-4f) {
                            activeBonesScratch.push_back(sv.JointIndices[k]);
                        }
                    }
                }
                if (activeBonesScratch.empty()) {
                    activeBonesScratch.push_back(0u);
                } else {
                    std::sort(activeBonesScratch.begin(), activeBonesScratch.end());
                    activeBonesScratch.erase(
                        std::unique(activeBonesScratch.begin(), activeBonesScratch.end()),
                        activeBonesScratch.end());
                }

                desc.BoneAndMaterialRange.x = static_cast<uint32_t>(data.ClusterBoneIndices.size());
                desc.BoneAndMaterialRange.y = static_cast<uint32_t>(activeBonesScratch.size());
                desc.BoneAndMaterialRange.z = span.MaterialSlot;
                desc.BoneAndMaterialRange.w = 0u;
                data.ClusterBoneIndices.insert(
                    data.ClusterBoneIndices.end(), activeBonesScratch.begin(), activeBonesScratch.end());

                double edgeSum = 0.0;
                for (uint32_t ti = 0u; ti < gm.triangle_count; ++ti) {
                    const uint8_t i0 = tPtr[ti * 3u + 0u];
                    const uint8_t i1 = tPtr[ti * 3u + 1u];
                    const uint8_t i2 = tPtr[ti * 3u + 2u];
                    data.ClusterLocalTriangles.push_back(i0);
                    data.ClusterLocalTriangles.push_back(i1);
                    data.ClusterLocalTriangles.push_back(i2);

                    const glm::vec3& p0 = source.Vertices[vPtr[i0]].Position;
                    const glm::vec3& p1 = source.Vertices[vPtr[i1]].Position;
                    const glm::vec3& p2 = source.Vertices[vPtr[i2]].Position;
                    edgeSum += static_cast<double>(glm::length(p1 - p0)) +
                               static_cast<double>(glm::length(p2 - p1)) +
                               static_cast<double>(glm::length(p0 - p2));
                }
                const float avgEdge = static_cast<float>(edgeSum / std::max<double>(1.0, static_cast<double>(gm.triangle_count) * 3.0));
                const float geomError = std::max(1e-4f, avgEdge * 0.10f);

                desc.BindSphere = glm::vec4(bounds.center[0], bounds.center[1], bounds.center[2], std::max(bounds.radius, 1e-5f));
                desc.BindBoundsMinAndError = glm::vec4(bMin, geomError);
                desc.BindBoundsMaxAndCone = glm::vec4(bMax, bounds.cone_cutoff);
                data.Clusters.push_back(desc);
            }
        }

        if (data.Clusters.empty()) {
            return fail("No skeletal clusters emitted");
        }

        // Order clusters spatially for deterministic leaf batching, then build 4-way CBVH.
        std::vector<uint32_t> sortedClusters(data.Clusters.size());
        for (uint32_t i = 0u; i < static_cast<uint32_t>(data.Clusters.size()); ++i) {
            sortedClusters[i] = i;
        }
        if (sortedClusters.size() > leafClusterCap) {
            std::sort(sortedClusters.begin(), sortedClusters.end(), [&](uint32_t a, uint32_t b) {
                const glm::vec3 ca(data.Clusters[a].BindSphere);
                const glm::vec3 cb(data.Clusters[b].BindSphere);
                const uint64_t ka = (static_cast<uint64_t>(data.Clusters[a].BoneAndMaterialRange.z) << 32u) | a;
                const uint64_t kb = (static_cast<uint64_t>(data.Clusters[b].BoneAndMaterialRange.z) << 32u) | b;
                if (data.Clusters[a].BoneAndMaterialRange.z != data.Clusters[b].BoneAndMaterialRange.z) {
                    return data.Clusters[a].BoneAndMaterialRange.z < data.Clusters[b].BoneAndMaterialRange.z;
                }
                if (ca.y != cb.y) return ca.y < cb.y;
                if (ca.x != cb.x) return ca.x < cb.x;
                if (ca.z != cb.z) return ca.z < cb.z;
                return ka < kb;
            });
        }

        data.BVHClusterIndices = sortedClusters;
        std::vector<BVHLeafBatch> leafBatches;
        for (size_t offset = 0u; offset < sortedClusters.size(); offset += leafClusterCap) {
            const size_t count = std::min<size_t>(leafClusterCap, sortedClusters.size() - offset);
            BVHLeafBatch batch{};
            batch.ClusterOffset = static_cast<uint32_t>(offset);
            batch.ClusterCount = static_cast<uint32_t>(count);
            batch.BoundsMin = glm::vec3(std::numeric_limits<float>::max());
            batch.BoundsMax = glm::vec3(std::numeric_limits<float>::lowest());
            batch.MaxParentError = 0.0f;
            batch.MinSelfError = std::numeric_limits<float>::max();
            batch.MaterialMaskOrSlot = data.Clusters[sortedClusters[offset]].BoneAndMaterialRange.z;

            for (size_t k = 0u; k < count; ++k) {
                const auto& c = data.Clusters[sortedClusters[offset + k]];
                batch.BoundsMin = glm::min(batch.BoundsMin, glm::vec3(c.BindBoundsMinAndError));
                batch.BoundsMax = glm::max(batch.BoundsMax, glm::vec3(c.BindBoundsMaxAndCone));
                batch.MaxParentError = std::max(batch.MaxParentError, c.BindBoundsMinAndError.w);
                batch.MinSelfError = std::min(batch.MinSelfError, c.BindBoundsMinAndError.w);
                if (batch.MaterialMaskOrSlot != c.BoneAndMaterialRange.z) {
                    batch.MaterialMaskOrSlot = kStaticClusterDAGInvalidIndex;
                }
                if (k == 0u) {
                    batch.LODSphereCenter = glm::vec3(c.BindSphere);
                    batch.LODSphereRadius = c.BindSphere.w;
                } else {
                    ExpandSphereToEnclose(
                        batch.LODSphereCenter, batch.LODSphereRadius, glm::vec3(c.BindSphere), c.BindSphere.w);
                }
            }
            if (batch.MinSelfError == std::numeric_limits<float>::max()) {
                batch.MinSelfError = 0.0f;
            }
            batch.Centroid = 0.5f * (batch.BoundsMin + batch.BoundsMax);
            leafBatches.push_back(batch);
        }

        std::vector<uint32_t> batchOrder(leafBatches.size());
        for (uint32_t i = 0u; i < static_cast<uint32_t>(leafBatches.size()); ++i) {
            batchOrder[i] = i;
        }
        BVHBuildItem root = Build4WayBVHRecursive(batchOrder, leafBatches, data.BVHNodes);
        if (root.IsLeaf) {
            root = MergeBVHItems(std::span<const BVHBuildItem>(&root, 1u), leafBatches, data.BVHNodes);
        }
        data.RootBVHNodeIndex = root.Index;
        data.MaxBVHDepth = root.Depth;

        if (!Validate(data, source, &valErr)) {
            return fail("Built SkeletalClusterData failed self-validation: " + valErr);
        }

        result.Success = true;
        result.Data = std::move(data);
        return result;
    }

    bool SkeletalClusterBuilder::Validate(const SkeletalClusterData& clusters,
                                          const SkeletalMeshData& source,
                                          std::string* outError) {
        if (clusters.SourceVertexCount != source.Vertices.size() ||
            clusters.SourceIndexCount != source.Indices.size()) {
            if (outError) *outError = "SkeletalClusterData counts do not match source SkeletalMeshData";
            return false;
        }
        return ValidateBasicCounts(clusters, outError);
    }

    bool SkeletalClusterBuilder::PackGPUBlob(const SkeletalClusterData& clusters,
                                             std::vector<uint8_t>& outBlob,
                                             std::string* outError) {
        outBlob.clear();
        if (!ValidateBasicCounts(clusters, outError)) {
            return false;
        }

        const uint32_t descBytes = static_cast<uint32_t>(clusters.Clusters.size() * sizeof(SkeletalClusterDescriptor));
        const uint32_t vertIdxBytes = static_cast<uint32_t>(clusters.ClusterVertexIndices.size() * sizeof(uint32_t));
        const uint32_t triBytes = static_cast<uint32_t>(clusters.ClusterLocalTriangles.size());
        const uint32_t boneBytes = static_cast<uint32_t>(clusters.ClusterBoneIndices.size() * sizeof(uint32_t));
        const uint32_t bvhNodeBytes = static_cast<uint32_t>(clusters.BVHNodes.size() * sizeof(ClusterBVHNode));
        const uint32_t bvhClusterIdxBytes = static_cast<uint32_t>(clusters.BVHClusterIndices.size() * sizeof(uint32_t));

        SkeletalClusterGPUHeader hdr{};
        hdr.ClusterCount = static_cast<uint32_t>(clusters.Clusters.size());
        hdr.SourceVertexCount = clusters.SourceVertexCount;
        hdr.ClusterVertexIndexCount = static_cast<uint32_t>(clusters.ClusterVertexIndices.size());
        hdr.LocalTriangleByteCount = triBytes;
        hdr.ActiveBoneIndexCount = static_cast<uint32_t>(clusters.ClusterBoneIndices.size());
        hdr.BVHNodeCount = static_cast<uint32_t>(clusters.BVHNodes.size());
        hdr.RootBVHNodeIndex = clusters.RootBVHNodeIndex;
        hdr.MaxBVHDepth = clusters.MaxBVHDepth;
        hdr.BVHClusterIndexCount = static_cast<uint32_t>(clusters.BVHClusterIndices.size());

        hdr.DescriptorsByteOffset = AlignUpU32(static_cast<uint32_t>(sizeof(SkeletalClusterGPUHeader)), 16u);
        hdr.VertexIndicesByteOffset = AlignUpU32(hdr.DescriptorsByteOffset + descBytes, 16u);
        hdr.LocalTrianglesByteOffset = AlignUpU32(hdr.VertexIndicesByteOffset + vertIdxBytes, 16u);
        hdr.ActiveBonesByteOffset = AlignUpU32(hdr.LocalTrianglesByteOffset + AlignUpU32(triBytes, 4u), 16u);
        hdr.BVHNodesByteOffset = AlignUpU32(hdr.ActiveBonesByteOffset + boneBytes, 16u);
        hdr.BVHClusterIndicesByteOffset = AlignUpU32(hdr.BVHNodesByteOffset + bvhNodeBytes, 16u);
        hdr.TotalBlobBytes = AlignUpU32(hdr.BVHClusterIndicesByteOffset + bvhClusterIdxBytes, 16u);

        outBlob.assign(hdr.TotalBlobBytes, 0u);
        std::memcpy(outBlob.data(), &hdr, sizeof(hdr));
        std::memcpy(outBlob.data() + hdr.DescriptorsByteOffset, clusters.Clusters.data(), descBytes);
        std::memcpy(outBlob.data() + hdr.VertexIndicesByteOffset, clusters.ClusterVertexIndices.data(), vertIdxBytes);
        std::memcpy(outBlob.data() + hdr.LocalTrianglesByteOffset, clusters.ClusterLocalTriangles.data(), triBytes);
        if (boneBytes > 0u) {
            std::memcpy(outBlob.data() + hdr.ActiveBonesByteOffset, clusters.ClusterBoneIndices.data(), boneBytes);
        }
        std::memcpy(outBlob.data() + hdr.BVHNodesByteOffset, clusters.BVHNodes.data(), bvhNodeBytes);
        std::memcpy(outBlob.data() + hdr.BVHClusterIndicesByteOffset, clusters.BVHClusterIndices.data(), bvhClusterIdxBytes);
        return true;
    }

    bool SkeletalClusterBuilder::SerializeSCLUSection(const SkeletalClusterData& clusters,
                                                      std::vector<uint8_t>& outBytes,
                                                      std::string* outError) {
        outBytes.clear();
        if (!ValidateBasicCounts(clusters, outError)) {
            return false;
        }

        SCLUSectionHeaderV1 hdr{};
        hdr.SchemaVersion = clusters.SchemaVersion;
        hdr.SourceVertexCount = clusters.SourceVertexCount;
        hdr.SourceIndexCount = clusters.SourceIndexCount;
        hdr.MaxVerticesPerCluster = clusters.MaxVerticesPerCluster;
        hdr.MaxTrianglesPerCluster = clusters.MaxTrianglesPerCluster;
        hdr.RootBVHNodeIndex = clusters.RootBVHNodeIndex;
        hdr.MaxBVHDepth = clusters.MaxBVHDepth;
        hdr.ClusterCount = static_cast<uint32_t>(clusters.Clusters.size());
        hdr.ClusterVertexIndexCount = static_cast<uint32_t>(clusters.ClusterVertexIndices.size());
        hdr.LocalTriangleByteCount = static_cast<uint32_t>(clusters.ClusterLocalTriangles.size());
        hdr.ClusterBoneIndexCount = static_cast<uint32_t>(clusters.ClusterBoneIndices.size());
        hdr.BVHNodeCount = static_cast<uint32_t>(clusters.BVHNodes.size());
        hdr.BVHClusterIndexCount = static_cast<uint32_t>(clusters.BVHClusterIndices.size());

        auto appendBytes = [&](const void* ptr, size_t n) {
            if (n == 0u) return;
            const auto* p = static_cast<const uint8_t*>(ptr);
            outBytes.insert(outBytes.end(), p, p + n);
        };
        appendBytes(&hdr, sizeof(hdr));
        appendBytes(clusters.Clusters.data(), clusters.Clusters.size() * sizeof(SkeletalClusterDescriptor));
        appendBytes(clusters.ClusterVertexIndices.data(), clusters.ClusterVertexIndices.size() * sizeof(uint32_t));
        appendBytes(clusters.ClusterLocalTriangles.data(), clusters.ClusterLocalTriangles.size());
        appendBytes(clusters.ClusterBoneIndices.data(), clusters.ClusterBoneIndices.size() * sizeof(uint32_t));
        appendBytes(clusters.BVHNodes.data(), clusters.BVHNodes.size() * sizeof(ClusterBVHNode));
        appendBytes(clusters.BVHClusterIndices.data(), clusters.BVHClusterIndices.size() * sizeof(uint32_t));
        return true;
    }

    bool SkeletalClusterBuilder::DeserializeSCLUSection(std::span<const uint8_t> bytes,
                                                        SkeletalClusterData& outClusters,
                                                        std::string* outError) {
        outClusters = {};
        auto fail = [&](std::string msg) {
            outClusters = {};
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

        SCLUSectionHeaderV1 hdr{};
        if (!readBytes(&hdr, sizeof(hdr))) {
            return fail("SCLU section smaller than 64-byte header");
        }
        if (std::memcmp(hdr.Magic, "SCLU", 4) != 0 || hdr.SchemaVersion != kSkeletalClusterSchemaVersion) {
            return fail("SCLU header magic or schema version mismatch");
        }
        if (hdr.MaxVerticesPerCluster == 0u || hdr.MaxVerticesPerCluster > kSkeletalClusterMaxVertices ||
            hdr.MaxTrianglesPerCluster == 0u || hdr.MaxTrianglesPerCluster > kSkeletalClusterMaxTriangles ||
            hdr.ClusterCount == 0u || hdr.BVHNodeCount == 0u || hdr.RootBVHNodeIndex >= hdr.BVHNodeCount ||
            hdr.BVHClusterIndexCount != hdr.ClusterCount || hdr.Flags != 0u) {
            return fail("SCLU header metadata invalid");
        }

        auto checkedMul = [](uint32_t count, size_t elemSize, size_t& outTotal) -> bool {
            if (static_cast<uint64_t>(count) > std::numeric_limits<size_t>::max() / elemSize) return false;
            outTotal = static_cast<size_t>(count) * elemSize;
            return true;
        };
        size_t descB = 0u, vIdxB = 0u, triB = 0u, boneB = 0u, bvhB = 0u, bvhIdxB = 0u;
        if (!checkedMul(hdr.ClusterCount, sizeof(SkeletalClusterDescriptor), descB) ||
            !checkedMul(hdr.ClusterVertexIndexCount, sizeof(uint32_t), vIdxB) ||
            !checkedMul(hdr.LocalTriangleByteCount, sizeof(uint8_t), triB) ||
            !checkedMul(hdr.ClusterBoneIndexCount, sizeof(uint32_t), boneB) ||
            !checkedMul(hdr.BVHNodeCount, sizeof(ClusterBVHNode), bvhB) ||
            !checkedMul(hdr.BVHClusterIndexCount, sizeof(uint32_t), bvhIdxB)) {
            return fail("SCLU payload size overflow");
        }

        const size_t totalPayload = descB + vIdxB + triB + boneB + bvhB + bvhIdxB;
        if (descB > remaining || vIdxB > remaining - descB ||
            triB > remaining - descB - vIdxB ||
            boneB > remaining - descB - vIdxB - triB ||
            bvhB > remaining - descB - vIdxB - triB - boneB ||
            bvhIdxB > remaining - descB - vIdxB - triB - boneB - bvhB ||
            totalPayload != remaining) {
            return fail("SCLU payload truncated or has trailing bytes");
        }

        SkeletalClusterData parsed{};
        parsed.SchemaVersion = hdr.SchemaVersion;
        parsed.SourceVertexCount = hdr.SourceVertexCount;
        parsed.SourceIndexCount = hdr.SourceIndexCount;
        parsed.MaxVerticesPerCluster = hdr.MaxVerticesPerCluster;
        parsed.MaxTrianglesPerCluster = hdr.MaxTrianglesPerCluster;
        parsed.RootBVHNodeIndex = hdr.RootBVHNodeIndex;
        parsed.MaxBVHDepth = hdr.MaxBVHDepth;
        parsed.Clusters.resize(hdr.ClusterCount);
        parsed.ClusterVertexIndices.resize(hdr.ClusterVertexIndexCount);
        parsed.ClusterLocalTriangles.resize(hdr.LocalTriangleByteCount);
        parsed.ClusterBoneIndices.resize(hdr.ClusterBoneIndexCount);
        parsed.BVHNodes.resize(hdr.BVHNodeCount);
        parsed.BVHClusterIndices.resize(hdr.BVHClusterIndexCount);

        if (!readBytes(parsed.Clusters.data(), descB) ||
            !readBytes(parsed.ClusterVertexIndices.data(), vIdxB) ||
            !readBytes(parsed.ClusterLocalTriangles.data(), triB) ||
            !readBytes(parsed.ClusterBoneIndices.data(), boneB) ||
            !readBytes(parsed.BVHNodes.data(), bvhB) ||
            !readBytes(parsed.BVHClusterIndices.data(), bvhIdxB)) {
            return fail("SCLU payload read failure");
        }

        if (!ValidateBasicCounts(parsed, outError)) {
            return false;
        }
        outClusters = std::move(parsed);
        return true;
    }

    bool SkeletalClusterBuilder::MakeSCLUSectionInput(const SkeletalClusterData& clusters,
                                                      SectionedBinaryWriter::SectionInput& outSection,
                                                      std::string* outError) {
        outSection = {};
        std::memcpy(outSection.FourCC, kSkeletalClusterSectionFourCC, 4);
        outSection.SchemaVersion = kSkeletalClusterSchemaVersion;
        outSection.Flags = KTDC_SECTION_OPTIONAL_FALLBACK;
        return SerializeSCLUSection(clusters, outSection.Data, outError);
    }

} // namespace Kite
