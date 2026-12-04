#include <Kite/VirtualGeometryPage.hpp>

#include <Kite/Compression.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Package.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <numeric>

namespace Kite {

    namespace {

        uint32_t AlignUp4(uint32_t v) {
            return (v + 3u) & ~3u;
        }

        uint32_t AlignUp16(uint32_t v) {
            return (v + 15u) & ~15u;
        }

        uint64_t AlignUp8U64(uint64_t v) {
            return (v + 7ull) & ~7ull;
        }

        bool SafeMulSize(size_t count, size_t elemBytes, size_t& out) {
            if (elemBytes != 0u && count > (std::numeric_limits<size_t>::max)() / elemBytes) {
                return false;
            }
            out = count * elemBytes;
            return true;
        }

        bool SafeAddU64(uint64_t a, uint64_t b, uint64_t& out) {
            if (a > (std::numeric_limits<uint64_t>::max)() - b) {
                return false;
            }
            out = a + b;
            return true;
        }

        void SetError(std::string* outError, const std::string& msg) {
            if (outError) {
                *outError = msg;
            }
        }

        uint32_t ExpandBits10(uint32_t v) {
            v &= 0x3FFu;
            v = (v | (v << 16u)) & 0x030000FFu;
            v = (v | (v << 8u))  & 0x0300F00Fu;
            v = (v | (v << 4u))  & 0x030C30C3u;
            v = (v | (v << 2u))  & 0x09249249u;
            return v;
        }

        uint32_t ComputeMorton30(const glm::vec3& pos, const glm::vec3& bMin, const glm::vec3& bMax) {
            const glm::vec3 span = glm::max(bMax - bMin, glm::vec3(1e-5f));
            const glm::vec3 norm = glm::clamp((pos - bMin) / span, glm::vec3(0.0f), glm::vec3(1.0f));
            const uint32_t ix = static_cast<uint32_t>(std::min(norm.x * 1023.0f, 1023.0f));
            const uint32_t iy = static_cast<uint32_t>(std::min(norm.y * 1023.0f, 1023.0f));
            const uint32_t iz = static_cast<uint32_t>(std::min(norm.z * 1023.0f, 1023.0f));
            return (ExpandBits10(ix) << 2u) | (ExpandBits10(iy) << 1u) | ExpandBits10(iz);
        }

        struct PagePayloadOffsets {
            uint32_t HeadersByteOffset = 0u;
            uint32_t VerticesByteOffset = 0u;
            uint32_t TrianglesByteOffset = 0u;
            uint32_t DAGNodeIndicesByteOffset = 0u;
            uint32_t TotalBytes = 0u;
        };

        PagePayloadOffsets ComputePagePayloadLayout(const StaticClusterDAGData& dag,
                                                    const std::vector<uint32_t>& clusterIndices) {
            const uint32_t clusterCount = static_cast<uint32_t>(clusterIndices.size());
            uint32_t totalVertices = 0u;
            uint32_t totalAlignedTriBytes = 0u;
            for (uint32_t ni : clusterIndices) {
                const auto& n = dag.Nodes[ni];
                totalVertices += n.VertexCount;
                totalAlignedTriBytes += AlignUp4(n.TriangleCount * 3u);
            }

            PagePayloadOffsets layout{};
            layout.HeadersByteOffset = AlignUp16(static_cast<uint32_t>(sizeof(VirtualGeometryPagePayloadHeader)));
            layout.VerticesByteOffset = AlignUp16(
                layout.HeadersByteOffset + clusterCount * static_cast<uint32_t>(sizeof(GPUQuantizedClusterHeader)));
            layout.TrianglesByteOffset = AlignUp16(
                layout.VerticesByteOffset + totalVertices * static_cast<uint32_t>(sizeof(QuantizedClusterVertex)));
            layout.DAGNodeIndicesByteOffset = AlignUp16(
                layout.TrianglesByteOffset + totalAlignedTriBytes);
            layout.TotalBytes = AlignUp16(
                layout.DAGNodeIndicesByteOffset + clusterCount * static_cast<uint32_t>(sizeof(uint32_t)));
            return layout;
        }

        std::vector<uint8_t> PackUncompressedPagePayload(const StaticClusterDAGData& dag,
                                                         uint32_t pageIndex,
                                                         uint32_t groupCount,
                                                         uint32_t headerFlags,
                                                         const std::vector<uint32_t>& clusterIndices) {
            const PagePayloadOffsets layout = ComputePagePayloadLayout(dag, clusterIndices);
            std::vector<uint8_t> payload(layout.TotalBytes, 0u);

            std::vector<GPUQuantizedClusterHeader> pageHeaders(clusterIndices.size());
            uint32_t curVertexByteOffset = layout.VerticesByteOffset;
            uint32_t curTriByteOffset = layout.TrianglesByteOffset;

            for (size_t li = 0u; li < clusterIndices.size(); ++li) {
                const uint32_t ni = clusterIndices[li];
                const auto& n = dag.Nodes[ni];
                GPUQuantizedClusterHeader ch = dag.QuantizedClusterHeaders[ni];
                ch.VertexByteOffset = curVertexByteOffset;
                ch.TriangleByteOffset = curTriByteOffset;
                pageHeaders[li] = ch;

                const size_t vertBytes = static_cast<size_t>(n.VertexCount) * sizeof(QuantizedClusterVertex);
                if (vertBytes > 0u) {
                    std::memcpy(payload.data() + curVertexByteOffset,
                                dag.QuantizedClusterVertices.data() + n.VertexOffset,
                                vertBytes);
                }

                const size_t triBytes = static_cast<size_t>(n.TriangleCount) * 3ull;
                if (triBytes > 0u) {
                    std::memcpy(payload.data() + curTriByteOffset,
                                dag.ClusterTriangles.data() + n.TriangleOffset,
                                triBytes);
                }

                std::memcpy(payload.data() + layout.DAGNodeIndicesByteOffset + li * sizeof(uint32_t),
                            &ni,
                            sizeof(uint32_t));

                curVertexByteOffset += static_cast<uint32_t>(vertBytes);
                curTriByteOffset += AlignUp4(static_cast<uint32_t>(triBytes));
            }

            if (!pageHeaders.empty()) {
                std::memcpy(payload.data() + layout.HeadersByteOffset,
                            pageHeaders.data(),
                            pageHeaders.size() * sizeof(GPUQuantizedClusterHeader));
            }

            VirtualGeometryPagePayloadHeader hdr{};
            hdr.Magic = kVirtualGeometryPageMagic;
            hdr.PageIndex = pageIndex;
            hdr.ClusterCount = static_cast<uint32_t>(clusterIndices.size());
            hdr.GroupCount = groupCount;
            hdr.QuantizedHeadersByteOffset = layout.HeadersByteOffset;
            hdr.VerticesByteOffset = layout.VerticesByteOffset;
            hdr.TrianglesByteOffset = layout.TrianglesByteOffset;
            hdr.DAGNodeIndicesByteOffset = layout.DAGNodeIndicesByteOffset;
            hdr.TotalUncompressedBytes = layout.TotalBytes;
            hdr.QuantizeStepShift = dag.QuantizeStepShift;
            hdr.Flags = headerFlags;
            hdr.PayloadCRC32 = (layout.TotalBytes > sizeof(VirtualGeometryPagePayloadHeader))
                ? ComputeCRC32(payload.data() + sizeof(VirtualGeometryPagePayloadHeader),
                               layout.TotalBytes - sizeof(VirtualGeometryPagePayloadHeader))
                : 0u;

            std::memcpy(payload.data(), &hdr, sizeof(hdr));
            return payload;
        }

        uint32_t ComputeDirectoryCRC32(const VirtualGeometrySectionHeader& hdr,
                                       const VirtualGeometryPageDirectory& dir) {
            VirtualGeometrySectionHeader zeroHdr = hdr;
            zeroHdr.DirectoryCRC32 = 0u;
            zeroHdr.Reserved = 0u;
            uint32_t crc = ComputeCRC32(&zeroHdr, sizeof(zeroHdr), 0u);
            if (!dir.PageDescs.empty()) {
                crc = ComputeCRC32(dir.PageDescs.data(),
                                   dir.PageDescs.size() * sizeof(VirtualGeometryPageDesc), crc);
            }
            if (!dir.DependencyPageIndices.empty()) {
                crc = ComputeCRC32(dir.DependencyPageIndices.data(),
                                   dir.DependencyPageIndices.size() * sizeof(uint16_t), crc);
            }
            if (!dir.FixupEntries.empty()) {
                crc = ComputeCRC32(dir.FixupEntries.data(),
                                   dir.FixupEntries.size() * sizeof(VirtualGeometryFixupEntry), crc);
            }
            if (!dir.ClusterPageMap.empty()) {
                crc = ComputeCRC32(dir.ClusterPageMap.data(),
                                   dir.ClusterPageMap.size() * sizeof(VirtualGeometryClusterPageRef), crc);
            }
            if (!dir.GroupPageMap.empty()) {
                crc = ComputeCRC32(dir.GroupPageMap.data(),
                                   dir.GroupPageMap.size() * sizeof(VirtualGeometryGroupPageRef), crc);
            }
            return crc;
        }

        uint64_t ComputeDirectoryByteSize(uint32_t pageCount,
                                          uint32_t depCount,
                                          uint32_t fixupCount,
                                          uint32_t totalClusters,
                                          uint32_t totalGroups) {
            uint64_t bytes = sizeof(VirtualGeometrySectionHeader);
            bytes += static_cast<uint64_t>(pageCount) * sizeof(VirtualGeometryPageDesc);
            bytes += static_cast<uint64_t>(depCount) * sizeof(uint16_t);
            bytes += static_cast<uint64_t>(fixupCount) * sizeof(VirtualGeometryFixupEntry);
            bytes += static_cast<uint64_t>(totalClusters) * sizeof(VirtualGeometryClusterPageRef);
            bytes += static_cast<uint64_t>(totalGroups) * sizeof(VirtualGeometryGroupPageRef);
            return AlignUp8U64(bytes);
        }

        struct PageBuildAccumulator {
            bool IsRoot = false;
            std::vector<uint32_t> Clusters; // Global DAG node indices in emission order
            std::vector<uint32_t> Groups;   // Owned DAG group indices (only ChildNodes reside in this page)
            std::vector<uint32_t> GroupClusterOffsets;
            uint32_t RunningVerts = 0u;
            uint32_t RunningAlignedTriBytes = 0u;
            uint16_t MinLevel = 0xFFFFu;
            uint16_t MaxLevel = 0u;

            uint32_t EstimateWithExtra(uint32_t extraClusters, uint32_t extraVerts, uint32_t extraAlignedTriBytes) const {
                const uint32_t cCount = static_cast<uint32_t>(Clusters.size()) + extraClusters;
                const uint32_t vCount = RunningVerts + extraVerts;
                const uint32_t tBytes = RunningAlignedTriBytes + extraAlignedTriBytes;
                const uint32_t hOff = AlignUp16(static_cast<uint32_t>(sizeof(VirtualGeometryPagePayloadHeader)));
                const uint32_t vOff = AlignUp16(hOff + cCount * static_cast<uint32_t>(sizeof(GPUQuantizedClusterHeader)));
                const uint32_t trOff = AlignUp16(vOff + vCount * static_cast<uint32_t>(sizeof(QuantizedClusterVertex)));
                const uint32_t nOff = AlignUp16(trOff + tBytes);
                return AlignUp16(nOff + cCount * static_cast<uint32_t>(sizeof(uint32_t)));
            }

            void AppendCluster(const StaticClusterDAGData& dag, uint32_t nodeIdx) {
                const auto& n = dag.Nodes[nodeIdx];
                Clusters.push_back(nodeIdx);
                RunningVerts += n.VertexCount;
                RunningAlignedTriBytes += AlignUp4(n.TriangleCount * 3u);
                const uint16_t lvl = static_cast<uint16_t>((std::min)(n.Level, 0xFFFFu));
                MinLevel = (std::min)(MinLevel, lvl);
                MaxLevel = (std::max)(MaxLevel, lvl);
            }
        };

    } // namespace

    SHA256Digest VirtualGeometryPageBuilder::ComputeProfileHash(const VirtualGeometryPageProfile& profile) {
        SHA256Hasher hasher;
        hasher.Update("KITE_VPAG_PROFILE_V1");
        hasher.UpdateU32(kVirtualGeometryPageSchemaVersion);
        hasher.UpdateU32(profile.TargetPageBytes);
        hasher.UpdateU32(profile.MaxPageBytes);
        hasher.UpdateU32(profile.CompressStreamingPages ? 1u : 0u);
        hasher.UpdateU32(profile.UseHighCompression ? 1u : 0u);
        hasher.UpdateU32(static_cast<uint32_t>(profile.CompressionLevel));
        hasher.UpdateU32(profile.AllowSmallTestPageBudget ? 1u : 0u);
        return hasher.Finalize();
    }

    VirtualGeometryPageBuildResult VirtualGeometryPageBuilder::Build(const StaticClusterDAGData& dag,
                                                                     const VirtualGeometryPageProfile& profile) {
        VirtualGeometryPageBuildResult result;
        auto fail = [&](std::string msg) -> VirtualGeometryPageBuildResult {
            result.Success = false;
            result.ErrorMessage = std::move(msg);
            return result;
        };

        std::string dagErr;
        if (!StaticClusterDAGBuilder::Validate(dag, nullptr, &dagErr)) {
            return fail("VPAG requires a valid StaticClusterDAGData: " + dagErr);
        }
        if (dag.SchemaVersion != kStaticClusterDAGSchemaVersion ||
            dag.QuantizedClusterHeaders.size() != dag.Nodes.size() ||
            dag.QuantizedClusterVertices.size() != dag.ClusterVertices.size()) {
            return fail("VPAG partitioning requires CDAG Schema v2 quantized cluster payloads");
        }
        if (dag.Nodes.empty() || dag.RootNodeIndices.empty()) {
            return fail("VPAG cannot partition empty ClusterDAG");
        }

        const uint32_t minAllowedTarget = profile.AllowSmallTestPageBudget
            ? 4096u
            : kVirtualGeometryMinTargetPageBytes;
        const uint32_t effectiveMax = std::clamp(
            profile.MaxPageBytes, minAllowedTarget, kVirtualGeometryPhysicalSlotBytes);
        const uint32_t effectiveTarget = std::clamp(
            profile.TargetPageBytes, minAllowedTarget, effectiveMax);

        // Compute spatial AABB for deterministic 30-bit Morton curve ordering.
        glm::vec3 meshMin(std::numeric_limits<float>::max());
        glm::vec3 meshMax(std::numeric_limits<float>::lowest());
        for (const auto& n : dag.Nodes) {
            meshMin = glm::min(meshMin, n.BoundsMin);
            meshMax = glm::max(meshMax, n.BoundsMax);
        }

        const uint32_t nodeCount = static_cast<uint32_t>(dag.Nodes.size());
        const uint32_t groupCount = static_cast<uint32_t>(dag.Groups.size());
        std::vector<uint16_t> nodeToPage(nodeCount, kVirtualGeometryInvalidPageIndex);
        std::vector<uint16_t> nodeToLocalCluster(nodeCount, 0u);

        std::vector<PageBuildAccumulator> accumPages;

        // 1. Always-resident Root Page(s) carrying every top-most coarsest DAG root node.
        std::vector<uint32_t> sortedRoots = dag.RootNodeIndices;
        std::sort(sortedRoots.begin(), sortedRoots.end(), [&](uint32_t a, uint32_t b) {
            const auto& na = dag.Nodes[a];
            const auto& nb = dag.Nodes[b];
            if (na.MaterialSlot != nb.MaterialSlot) return na.MaterialSlot < nb.MaterialSlot;
            const uint32_t ma = ComputeMorton30(na.SelfSphereCenter, meshMin, meshMax);
            const uint32_t mb = ComputeMorton30(nb.SelfSphereCenter, meshMin, meshMax);
            if (ma != mb) return ma < mb;
            return a < b;
        });

        PageBuildAccumulator curRoot;
        curRoot.IsRoot = true;
        for (uint32_t rootNodeIdx : sortedRoots) {
            const auto& rn = dag.Nodes[rootNodeIdx];
            const uint32_t extraVerts = rn.VertexCount;
            const uint32_t extraTriBytes = AlignUp4(rn.TriangleCount * 3u);
            if (!curRoot.Clusters.empty() &&
                curRoot.EstimateWithExtra(1u, extraVerts, extraTriBytes) > effectiveMax) {
                if (accumPages.size() >= kVirtualGeometryInvalidPageIndex - 1u) {
                    return fail("VPAG root page count exceeds 16-bit page index space");
                }
                accumPages.push_back(std::move(curRoot));
                curRoot = PageBuildAccumulator{};
                curRoot.IsRoot = true;
            }
            const uint16_t pageIdx = static_cast<uint16_t>(accumPages.size());
            const uint16_t localIdx = static_cast<uint16_t>(curRoot.Clusters.size());
            curRoot.AppendCluster(dag, rootNodeIdx);
            nodeToPage[rootNodeIdx] = pageIdx;
            nodeToLocalCluster[rootNodeIdx] = localIdx;
        }
        if (!curRoot.Clusters.empty()) {
            accumPages.push_back(std::move(curRoot));
        }

        const uint32_t rootPageCount = static_cast<uint32_t>(accumPages.size());

        // 2. Streaming Pages packed top-down (coarsest ChildLevel -> finest Leaf Level 0), keeping every DAG group atomic.
        if (groupCount > 0u) {
            uint32_t maxChildLevel = 0u;
            for (const auto& g : dag.Groups) {
                maxChildLevel = (std::max)(maxChildLevel, g.ChildLevel);
            }

            std::vector<std::vector<uint32_t>> groupsByLevel(static_cast<size_t>(maxChildLevel) + 1ull);
            for (uint32_t gi = 0u; gi < groupCount; ++gi) {
                groupsByLevel[dag.Groups[gi].ChildLevel].push_back(gi);
            }

            PageBuildAccumulator curStream;
            curStream.IsRoot = false;

            auto flushStreamPage = [&]() -> bool {
                if (curStream.Clusters.empty()) {
                    return true;
                }
                if (accumPages.size() >= kVirtualGeometryInvalidPageIndex - 1u) {
                    return false;
                }
                accumPages.push_back(std::move(curStream));
                curStream = PageBuildAccumulator{};
                curStream.IsRoot = false;
                return true;
            };

            for (int level = static_cast<int>(maxChildLevel); level >= 0; --level) {
                auto& levelGroups = groupsByLevel[static_cast<size_t>(level)];
                if (levelGroups.empty()) {
                    continue;
                }

                std::vector<uint32_t> minParentPage(groupCount, UINT32_MAX);
                std::vector<uint32_t> mortonKeys(groupCount, 0u);
                for (uint32_t gi : levelGroups) {
                    const auto& g = dag.Groups[gi];
                    uint32_t minP = UINT32_MAX;
                    for (uint32_t p = 0u; p < g.ParentCount; ++p) {
                        const uint32_t pNode = dag.GroupParentNodes[g.ParentOffset + p];
                        const uint16_t pPage = nodeToPage[pNode];
                        if (pPage == kVirtualGeometryInvalidPageIndex) {
                            return fail("VPAG internal error: parent node unassigned during top-down group walk");
                        }
                        minP = (std::min)(minP, static_cast<uint32_t>(pPage));
                    }
                    minParentPage[gi] = minP;
                    mortonKeys[gi] = ComputeMorton30(g.BoundsSphereCenter, meshMin, meshMax);
                }

                std::sort(levelGroups.begin(), levelGroups.end(), [&](uint32_t ga, uint32_t gb) {
                    if (minParentPage[ga] != minParentPage[gb]) return minParentPage[ga] < minParentPage[gb];
                    if (mortonKeys[ga] != mortonKeys[gb]) return mortonKeys[ga] < mortonKeys[gb];
                    const auto& a = dag.Groups[ga];
                    const auto& b = dag.Groups[gb];
                    if (a.MaterialSlot != b.MaterialSlot) return a.MaterialSlot < b.MaterialSlot;
                    return ga < gb;
                });

                for (uint32_t gi : levelGroups) {
                    const auto& g = dag.Groups[gi];
                    uint32_t grpExtraVerts = 0u;
                    uint32_t grpExtraTriBytes = 0u;
                    for (uint32_t c = 0u; c < g.ChildCount; ++c) {
                        const uint32_t cNode = dag.GroupChildNodes[g.ChildOffset + c];
                        const auto& cn = dag.Nodes[cNode];
                        grpExtraVerts += cn.VertexCount;
                        grpExtraTriBytes += AlignUp4(cn.TriangleCount * 3u);
                    }

                    const uint32_t curBytes = curStream.EstimateWithExtra(0u, 0u, 0u);
                    const uint32_t nextBytes = curStream.EstimateWithExtra(g.ChildCount, grpExtraVerts, grpExtraTriBytes);
                    if (!curStream.Clusters.empty() &&
                        (nextBytes > effectiveMax || (curBytes >= minAllowedTarget && nextBytes > effectiveTarget))) {
                        if (!flushStreamPage()) {
                            return fail("VPAG streaming page count exceeds 16-bit page index space");
                        }
                    }

                    const uint32_t groupOnlyBytes = curStream.EstimateWithExtra(g.ChildCount, grpExtraVerts, grpExtraTriBytes);
                    if (groupOnlyBytes > effectiveMax) {
                        return fail("Single DAG group exceeds MaxPageBytes (" + std::to_string(groupOnlyBytes) +
                                    " > " + std::to_string(effectiveMax) + ")");
                    }

                    const uint16_t pageIdx = static_cast<uint16_t>(accumPages.size());
                    const uint32_t clusterOffsetInPage = static_cast<uint32_t>(curStream.Clusters.size());
                    curStream.Groups.push_back(gi);
                    curStream.GroupClusterOffsets.push_back(clusterOffsetInPage);

                    for (uint32_t c = 0u; c < g.ChildCount; ++c) {
                        const uint32_t cNode = dag.GroupChildNodes[g.ChildOffset + c];
                        const uint16_t localIdx = static_cast<uint16_t>(curStream.Clusters.size());
                        curStream.AppendCluster(dag, cNode);
                        nodeToPage[cNode] = pageIdx;
                        nodeToLocalCluster[cNode] = localIdx;
                    }
                }
            }

            if (!flushStreamPage()) {
                return fail("VPAG streaming page count exceeds 16-bit page index space");
            }

            // Merge a small tail streaming page into the previous streaming page when combined size fits <= effectiveMax.
            if (accumPages.size() >= static_cast<size_t>(rootPageCount) + 2ull) {
                PageBuildAccumulator& prevPage = accumPages[accumPages.size() - 2ull];
                const PageBuildAccumulator& lastPage = accumPages.back();
                const uint32_t lastBytes = lastPage.EstimateWithExtra(0u, 0u, 0u);
                const uint32_t combinedBytes = prevPage.EstimateWithExtra(
                    static_cast<uint32_t>(lastPage.Clusters.size()),
                    lastPage.RunningVerts,
                    lastPage.RunningAlignedTriBytes);
                if (lastBytes < effectiveTarget && combinedBytes <= effectiveMax) {
                    const uint16_t mergedPageIdx = static_cast<uint16_t>(accumPages.size() - 2ull);
                    for (size_t giLocal = 0u; giLocal < lastPage.Groups.size(); ++giLocal) {
                        const uint32_t gi = lastPage.Groups[giLocal];
                        const uint32_t shiftedOff = static_cast<uint32_t>(prevPage.Clusters.size()) +
                                                    lastPage.GroupClusterOffsets[giLocal];
                        prevPage.Groups.push_back(gi);
                        prevPage.GroupClusterOffsets.push_back(shiftedOff);
                    }
                    for (uint32_t cNode : lastPage.Clusters) {
                        const uint16_t localIdx = static_cast<uint16_t>(prevPage.Clusters.size());
                        prevPage.AppendCluster(dag, cNode);
                        nodeToPage[cNode] = mergedPageIdx;
                        nodeToLocalCluster[cNode] = localIdx;
                    }
                    accumPages.pop_back();
                }
            }
        }

        for (uint32_t ni = 0u; ni < nodeCount; ++ni) {
            if (nodeToPage[ni] == kVirtualGeometryInvalidPageIndex) {
                return fail("VPAG partitioning missed DAG node " + std::to_string(ni));
            }
        }

        // 3. Build Directory mappings, FixupEntries, topological DependencyPageIndices, and compressed page payloads.
        VirtualGeometryPageData outData;
        auto& dir = outData.Directory;
        dir.SchemaVersion = kVirtualGeometryPageSchemaVersion;
        dir.RootPageCount = rootPageCount;
        dir.StreamingPageCount = static_cast<uint32_t>(accumPages.size()) - rootPageCount;
        dir.TotalClusterCount = nodeCount;
        dir.TotalGroupCount = groupCount;
        dir.MaxPageUncompressedBytes = effectiveMax;
        dir.QuantizeStepShift = dag.QuantizeStepShift;
        dir.SourceGeometryHash = dag.SourceGeometryHash;
        dir.PageDescs.resize(accumPages.size());
        dir.ClusterPageMap.resize(nodeCount);
        dir.GroupPageMap.resize(groupCount);
        outData.PagePayloads.resize(accumPages.size());

        for (uint32_t ni = 0u; ni < nodeCount; ++ni) {
            dir.ClusterPageMap[ni] = VirtualGeometryClusterPageRef{
                nodeToPage[ni],
                nodeToLocalCluster[ni]
            };
        }

        std::vector<uint16_t> tempDeps;
        std::string compErr;
        for (uint32_t pageIdx = 0u; pageIdx < static_cast<uint32_t>(accumPages.size()); ++pageIdx) {
            const auto& acc = accumPages[pageIdx];
            VirtualGeometryPageDesc& desc = dir.PageDescs[pageIdx];
            desc.PageIndex = static_cast<uint16_t>(pageIdx);
            desc.ClusterCount = static_cast<uint32_t>(acc.Clusters.size());
            desc.GroupCount = static_cast<uint32_t>(acc.Groups.size());
            desc.MinLevel = (acc.MinLevel == 0xFFFFu) ? 0u : acc.MinLevel;
            desc.MaxLevel = acc.MaxLevel;
            desc.FirstDependencyIndex = static_cast<uint32_t>(dir.DependencyPageIndices.size());
            desc.FirstFixupIndex = static_cast<uint32_t>(dir.FixupEntries.size());

            tempDeps.clear();
            for (size_t giLocal = 0u; giLocal < acc.Groups.size(); ++giLocal) {
                const uint32_t gi = acc.Groups[giLocal];
                const auto& g = dag.Groups[gi];
                const uint16_t childOffsetInPage = static_cast<uint16_t>(acc.GroupClusterOffsets[giLocal]);
                dir.GroupPageMap[gi] = VirtualGeometryGroupPageRef{
                    static_cast<uint16_t>(pageIdx),
                    static_cast<uint16_t>(g.ChildCount)
                };

                for (uint32_t p = 0u; p < g.ParentCount; ++p) {
                    const uint32_t pNode = dag.GroupParentNodes[g.ParentOffset + p];
                    const uint16_t pPage = nodeToPage[pNode];
                    if (pPage > pageIdx) {
                        return fail("VPAG topological violation: parent page > child page");
                    }
                    VirtualGeometryFixupEntry fix{};
                    fix.GroupIndex = gi;
                    fix.ParentNodeIndex = pNode;
                    fix.ParentPageIndex = pPage;
                    fix.ChildPageIndex = static_cast<uint16_t>(pageIdx);
                    fix.ChildClusterOffset = childOffsetInPage;
                    fix.ChildClusterCount = static_cast<uint16_t>(g.ChildCount);
                    dir.FixupEntries.push_back(fix);
                    if (pPage < pageIdx) {
                        tempDeps.push_back(pPage);
                    }
                }
            }

            std::sort(tempDeps.begin(), tempDeps.end());
            tempDeps.erase(std::unique(tempDeps.begin(), tempDeps.end()), tempDeps.end());
            dir.DependencyPageIndices.insert(dir.DependencyPageIndices.end(), tempDeps.begin(), tempDeps.end());
            desc.DependencyCount = static_cast<uint32_t>(tempDeps.size());
            desc.FixupCount = static_cast<uint32_t>(dir.FixupEntries.size()) - desc.FirstFixupIndex;

            uint16_t pageFlags = 0u;
            if (acc.IsRoot) {
                pageFlags |= kVirtualGeometryPageFlagRoot;
            }
            if (!tempDeps.empty()) {
                pageFlags |= kVirtualGeometryPageFlagHasStreamingDeps;
            }

            std::vector<uint8_t> uncompressed = PackUncompressedPagePayload(
                dag,
                pageIdx,
                desc.GroupCount,
                static_cast<uint32_t>(pageFlags),
                acc.Clusters);

            desc.UncompressedSize = static_cast<uint32_t>(uncompressed.size());
            desc.UncompressedCRC32 = ComputeCRC32(uncompressed.data(), uncompressed.size());

            // Root Page(s) stay uncompressed for zero-decompress initial draw; Streaming Pages use LZ4.
            if (!acc.IsRoot && profile.CompressStreamingPages) {
                std::vector<uint8_t> compressed;
                if (!CompressLZ4(uncompressed, compressed, profile.UseHighCompression, profile.CompressionLevel, &compErr)) {
                    return fail("VPAG LZ4 compression failed for page " + std::to_string(pageIdx) + ": " + compErr);
                }
                if (!compressed.empty() && compressed.size() < uncompressed.size()) {
                    pageFlags |= kVirtualGeometryPageFlagCompressedLZ4;
                    outData.PagePayloads[pageIdx] = std::move(compressed);
                } else {
                    outData.PagePayloads[pageIdx] = std::move(uncompressed);
                }
            } else {
                outData.PagePayloads[pageIdx] = std::move(uncompressed);
            }

            desc.Flags = pageFlags;
            desc.CompressedSize = static_cast<uint32_t>(outData.PagePayloads[pageIdx].size());
            desc.CompressedCRC32 = ComputeCRC32(outData.PagePayloads[pageIdx].data(), outData.PagePayloads[pageIdx].size());
        }

        // 4. Compute exact DirectoryBytes and 8-byte aligned page FileByteOffsets.
        dir.DirectoryBytes = ComputeDirectoryByteSize(
            static_cast<uint32_t>(dir.PageDescs.size()),
            static_cast<uint32_t>(dir.DependencyPageIndices.size()),
            static_cast<uint32_t>(dir.FixupEntries.size()),
            dir.TotalClusterCount,
            dir.TotalGroupCount);

        uint64_t cursor = dir.DirectoryBytes;
        for (uint32_t pageIdx = 0u; pageIdx < static_cast<uint32_t>(dir.PageDescs.size()); ++pageIdx) {
            dir.PageDescs[pageIdx].FileByteOffset = cursor;
            cursor = AlignUp8U64(cursor + static_cast<uint64_t>(dir.PageDescs[pageIdx].CompressedSize));
            if (pageIdx + 1u == dir.RootPageCount) {
                dir.RootPagesTotalBytes = cursor - dir.DirectoryBytes;
            }
        }
        if (dir.RootPageCount == 0u) {
            dir.RootPagesTotalBytes = 0ull;
        }
        dir.TotalVPAGSectionBytes = cursor;

        std::string valErr;
        if (!Validate(outData, &dag, &valErr)) {
            return fail("Built VPAG data failed validation: " + valErr);
        }

        result.Success = true;
        result.Data = std::move(outData);
        result.Diagnostics.push_back(
            "Built VPAG: pages=" + std::to_string(result.Data.Directory.PageCount()) +
            " (root=" + std::to_string(result.Data.Directory.RootPageCount) +
            ", streaming=" + std::to_string(result.Data.Directory.StreamingPageCount) +
            "), clusters=" + std::to_string(result.Data.Directory.TotalClusterCount));
        return result;
    }

    bool VirtualGeometryPageBuilder::Validate(const VirtualGeometryPageData& data,
                                              const StaticClusterDAGData* optionalDAG,
                                              std::string* outError) {
        const auto& dir = data.Directory;
        if (dir.SchemaVersion != kVirtualGeometryPageSchemaVersion) {
            SetError(outError, "Unsupported VPAG schema version");
            return false;
        }
        if (dir.PageDescs.empty() || dir.RootPageCount == 0u ||
            dir.RootPageCount + dir.StreamingPageCount != dir.PageDescs.size() ||
            data.PagePayloads.size() != dir.PageDescs.size()) {
            SetError(outError, "VPAG page/root counts disagree");
            return false;
        }
        if (dir.MaxPageUncompressedBytes == 0u ||
            dir.MaxPageUncompressedBytes > kVirtualGeometryPhysicalSlotBytes) {
            SetError(outError, "VPAG MaxPageUncompressedBytes exceeds 128 KB slot budget");
            return false;
        }
        if (dir.ClusterPageMap.size() != dir.TotalClusterCount ||
            dir.GroupPageMap.size() != dir.TotalGroupCount) {
            SetError(outError, "VPAG cluster/group map sizes mismatch");
            return false;
        }

        const uint64_t expectedDirBytes = ComputeDirectoryByteSize(
            static_cast<uint32_t>(dir.PageDescs.size()),
            static_cast<uint32_t>(dir.DependencyPageIndices.size()),
            static_cast<uint32_t>(dir.FixupEntries.size()),
            dir.TotalClusterCount,
            dir.TotalGroupCount);
        if (dir.DirectoryBytes != expectedDirBytes ||
            dir.TotalVPAGSectionBytes < dir.DirectoryBytes) {
            SetError(outError, "VPAG DirectoryBytes / TotalVPAGSectionBytes invalid");
            return false;
        }

        uint32_t summedClusters = 0u;
        uint32_t summedGroups = 0u;
        uint64_t prevEnd = dir.DirectoryBytes;
        for (uint32_t pageIdx = 0u; pageIdx < static_cast<uint32_t>(dir.PageDescs.size()); ++pageIdx) {
            const auto& desc = dir.PageDescs[pageIdx];
            const auto& stored = data.PagePayloads[pageIdx];
            if (desc.PageIndex != pageIdx) {
                SetError(outError, "VPAG PageDesc PageIndex mismatch");
                return false;
            }
            if (desc.ClusterCount == 0u ||
                desc.UncompressedSize > dir.MaxPageUncompressedBytes ||
                desc.CompressedSize != stored.size()) {
                SetError(outError, "VPAG PageDesc payload sizes out of bounds");
                return false;
            }
            if (desc.FileByteOffset < prevEnd ||
                desc.FileByteOffset > dir.TotalVPAGSectionBytes ||
                desc.CompressedSize > dir.TotalVPAGSectionBytes - desc.FileByteOffset) {
                SetError(outError, "VPAG page byte range out of bounds or overlapping");
                return false;
            }
            prevEnd = desc.FileByteOffset + desc.CompressedSize;

            const bool isRoot = (pageIdx < dir.RootPageCount);
            if (((desc.Flags & kVirtualGeometryPageFlagRoot) != 0u) != isRoot) {
                SetError(outError, "VPAG root flag mismatch on page " + std::to_string(pageIdx));
                return false;
            }
            if (isRoot && (desc.Flags & kVirtualGeometryPageFlagCompressedLZ4) != 0u) {
                SetError(outError, "VPAG Root Page must remain uncompressed");
                return false;
            }
            if (static_cast<uint64_t>(desc.FirstDependencyIndex) + desc.DependencyCount > dir.DependencyPageIndices.size() ||
                static_cast<uint64_t>(desc.FirstFixupIndex) + desc.FixupCount > dir.FixupEntries.size()) {
                SetError(outError, "VPAG dependency/fixup slice out of bounds");
                return false;
            }
            for (uint32_t di = 0u; di < desc.DependencyCount; ++di) {
                const uint16_t dep = dir.DependencyPageIndices[desc.FirstDependencyIndex + di];
                if (dep >= pageIdx) {
                    SetError(outError, "VPAG non-topological page dependency");
                    return false;
                }
            }
            for (uint32_t fi = 0u; fi < desc.FixupCount; ++fi) {
                const auto& fix = dir.FixupEntries[desc.FirstFixupIndex + fi];
                if (fix.ChildPageIndex != pageIdx ||
                    fix.ParentPageIndex > pageIdx ||
                    fix.GroupIndex >= dir.TotalGroupCount ||
                    fix.ParentNodeIndex >= dir.TotalClusterCount ||
                    static_cast<uint32_t>(fix.ChildClusterOffset) + fix.ChildClusterCount > desc.ClusterCount) {
                    SetError(outError, "VPAG FixupEntry invalid");
                    return false;
                }
            }

            std::vector<uint8_t> decoded;
            if (!DecodePagePayload(dir, pageIdx, stored, decoded, outError)) {
                return false;
            }

            summedClusters += desc.ClusterCount;
            summedGroups += desc.GroupCount;
        }

        if (summedClusters != dir.TotalClusterCount || summedGroups != dir.TotalGroupCount) {
            SetError(outError, "VPAG total cluster/group counts do not sum to directory totals");
            return false;
        }

        if (optionalDAG) {
            if (optionalDAG->Nodes.size() != dir.TotalClusterCount ||
                optionalDAG->Groups.size() != dir.TotalGroupCount ||
                optionalDAG->SourceGeometryHash != dir.SourceGeometryHash) {
                SetError(outError, "VPAG directory does not match StaticClusterDAGData");
                return false;
            }
            for (uint32_t ni = 0u; ni < dir.TotalClusterCount; ++ni) {
                const auto ref = dir.ClusterPageMap[ni];
                if (ref.PageIndex >= dir.PageDescs.size() ||
                    ref.LocalClusterIndex >= dir.PageDescs[ref.PageIndex].ClusterCount) {
                    SetError(outError, "VPAG ClusterPageMap entry out of range");
                    return false;
                }
            }
        }
        return true;
    }

    bool VirtualGeometryPageBuilder::SerializeVPAGSection(const VirtualGeometryPageData& data,
                                                          std::vector<uint8_t>& outBytes,
                                                          std::string* outError) {
        outBytes.clear();
        if (!Validate(data, nullptr, outError)) {
            return false;
        }

        const auto& dir = data.Directory;
        VirtualGeometrySectionHeader hdr{};
        hdr.SchemaVersion = dir.SchemaVersion;
        hdr.Flags = 0u;
        hdr.PageCount = static_cast<uint32_t>(dir.PageDescs.size());
        hdr.RootPageCount = dir.RootPageCount;
        hdr.StreamingPageCount = dir.StreamingPageCount;
        hdr.TotalClusterCount = dir.TotalClusterCount;
        hdr.TotalGroupCount = dir.TotalGroupCount;
        hdr.TotalFixupCount = static_cast<uint32_t>(dir.FixupEntries.size());
        hdr.TotalDependencyCount = static_cast<uint32_t>(dir.DependencyPageIndices.size());
        hdr.MaxPageUncompressedBytes = dir.MaxPageUncompressedBytes;
        hdr.QuantizeStepShift = dir.QuantizeStepShift;
        hdr.DirectoryBytes = dir.DirectoryBytes;
        hdr.RootPagesTotalBytes = dir.RootPagesTotalBytes;
        hdr.TotalVPAGSectionBytes = dir.TotalVPAGSectionBytes;
        std::memcpy(hdr.SourceGeometryHash, dir.SourceGeometryHash.Bytes.data(), 32u);
        hdr.DirectoryCRC32 = ComputeDirectoryCRC32(hdr, dir);

        outBytes.assign(static_cast<size_t>(dir.TotalVPAGSectionBytes), 0u);
        size_t cursor = 0u;
        auto writeArr = [&](const void* src, size_t bytes) {
            if (bytes == 0u) return;
            std::memcpy(outBytes.data() + cursor, src, bytes);
            cursor += bytes;
        };

        writeArr(&hdr, sizeof(hdr));
        writeArr(dir.PageDescs.data(), dir.PageDescs.size() * sizeof(VirtualGeometryPageDesc));
        writeArr(dir.DependencyPageIndices.data(), dir.DependencyPageIndices.size() * sizeof(uint16_t));
        writeArr(dir.FixupEntries.data(), dir.FixupEntries.size() * sizeof(VirtualGeometryFixupEntry));
        writeArr(dir.ClusterPageMap.data(), dir.ClusterPageMap.size() * sizeof(VirtualGeometryClusterPageRef));
        writeArr(dir.GroupPageMap.data(), dir.GroupPageMap.size() * sizeof(VirtualGeometryGroupPageRef));

        for (size_t i = 0u; i < dir.PageDescs.size(); ++i) {
            const auto& desc = dir.PageDescs[i];
            const auto& payload = data.PagePayloads[i];
            if (!payload.empty()) {
                std::memcpy(outBytes.data() + desc.FileByteOffset, payload.data(), payload.size());
            }
        }
        return true;
    }

    bool VirtualGeometryPageBuilder::MakeVPAGSectionInput(const VirtualGeometryPageData& data,
                                                          SectionedBinaryWriter::SectionInput& outSection,
                                                          std::string* outError) {
        outSection = {};
        std::memcpy(outSection.FourCC, "VPAG", 4u);
        outSection.SchemaVersion = kVirtualGeometryPageSchemaVersion;
        outSection.Flags = KTDC_SECTION_OPTIONAL_FALLBACK;
        outSection.UncompressedSizeOrFlags = data.Directory.MaxPageUncompressedBytes;
        return SerializeVPAGSection(data, outSection.Data, outError);
    }

    bool VirtualGeometryPageBuilder::ParseVPAGDirectory(std::span<const uint8_t> bytes,
                                                          VirtualGeometryPageDirectory& outDirectory,
                                                          std::string* outError) {
        outDirectory = {};
        if (bytes.size() < sizeof(VirtualGeometrySectionHeader)) {
            SetError(outError, "VPAG buffer smaller than VirtualGeometrySectionHeader");
            return false;
        }

        VirtualGeometrySectionHeader hdr{};
        std::memcpy(&hdr, bytes.data(), sizeof(hdr));
        if (std::memcmp(hdr.Magic, "VPAG", 4u) != 0) {
            SetError(outError, "VPAG section magic mismatch");
            return false;
        }
        if (hdr.SchemaVersion != kVirtualGeometryPageSchemaVersion) {
            SetError(outError, "VPAG schema version mismatch");
            return false;
        }
        if (hdr.Flags != 0u || hdr.Reserved != 0u) {
            SetError(outError, "VPAG unsupported header flags");
            return false;
        }
        if (hdr.PageCount == 0u || hdr.RootPageCount == 0u ||
            hdr.RootPageCount > hdr.PageCount ||
            hdr.RootPageCount + hdr.StreamingPageCount != hdr.PageCount) {
            SetError(outError, "VPAG header page count mismatch");
            return false;
        }
        if (hdr.TotalClusterCount == 0u ||
            hdr.MaxPageUncompressedBytes == 0u ||
            hdr.MaxPageUncompressedBytes > kVirtualGeometryPhysicalSlotBytes) {
            SetError(outError, "VPAG header cluster or slot size invalid");
            return false;
        }

        size_t pageB = 0u, depB = 0u, fixB = 0u, cluB = 0u, grpB = 0u;
        if (!SafeMulSize(hdr.PageCount, sizeof(VirtualGeometryPageDesc), pageB) ||
            !SafeMulSize(hdr.TotalDependencyCount, sizeof(uint16_t), depB) ||
            !SafeMulSize(hdr.TotalFixupCount, sizeof(VirtualGeometryFixupEntry), fixB) ||
            !SafeMulSize(hdr.TotalClusterCount, sizeof(VirtualGeometryClusterPageRef), cluB) ||
            !SafeMulSize(hdr.TotalGroupCount, sizeof(VirtualGeometryGroupPageRef), grpB)) {
            SetError(outError, "VPAG directory size overflow");
            return false;
        }

        const uint64_t expectedDirBytes = ComputeDirectoryByteSize(
            hdr.PageCount, hdr.TotalDependencyCount, hdr.TotalFixupCount, hdr.TotalClusterCount, hdr.TotalGroupCount);
        if (hdr.DirectoryBytes != expectedDirBytes ||
            hdr.TotalVPAGSectionBytes < hdr.DirectoryBytes ||
            hdr.RootPagesTotalBytes > hdr.TotalVPAGSectionBytes - hdr.DirectoryBytes ||
            static_cast<uint64_t>(bytes.size()) < hdr.DirectoryBytes) {
            SetError(outError, "VPAG directory bounds mismatch");
            return false;
        }

        VirtualGeometryPageDirectory dir;
        dir.SchemaVersion = hdr.SchemaVersion;
        dir.RootPageCount = hdr.RootPageCount;
        dir.StreamingPageCount = hdr.StreamingPageCount;
        dir.TotalClusterCount = hdr.TotalClusterCount;
        dir.TotalGroupCount = hdr.TotalGroupCount;
        dir.MaxPageUncompressedBytes = hdr.MaxPageUncompressedBytes;
        dir.QuantizeStepShift = hdr.QuantizeStepShift;
        dir.DirectoryBytes = hdr.DirectoryBytes;
        dir.RootPagesTotalBytes = hdr.RootPagesTotalBytes;
        dir.TotalVPAGSectionBytes = hdr.TotalVPAGSectionBytes;
        std::memcpy(dir.SourceGeometryHash.Bytes.data(), hdr.SourceGeometryHash, 32u);

        dir.PageDescs.resize(hdr.PageCount);
        dir.DependencyPageIndices.resize(hdr.TotalDependencyCount);
        dir.FixupEntries.resize(hdr.TotalFixupCount);
        dir.ClusterPageMap.resize(hdr.TotalClusterCount);
        dir.GroupPageMap.resize(hdr.TotalGroupCount);

        size_t cursor = sizeof(VirtualGeometrySectionHeader);
        auto readArr = [&](void* dst, size_t sz) {
            if (sz == 0u) return;
            std::memcpy(dst, bytes.data() + cursor, sz);
            cursor += sz;
        };
        readArr(dir.PageDescs.data(), pageB);
        readArr(dir.DependencyPageIndices.data(), depB);
        readArr(dir.FixupEntries.data(), fixB);
        readArr(dir.ClusterPageMap.data(), cluB);
        readArr(dir.GroupPageMap.data(), grpB);

        const uint32_t calcDirCrc = ComputeDirectoryCRC32(hdr, dir);
        if (calcDirCrc != hdr.DirectoryCRC32) {
            SetError(outError, "VPAG DirectoryCRC32 mismatch");
            return false;
        }

        uint64_t prevEnd = dir.DirectoryBytes;
        uint64_t rootEnd = dir.DirectoryBytes;
        for (uint32_t pageIdx = 0u; pageIdx < hdr.PageCount; ++pageIdx) {
            const auto& desc = dir.PageDescs[pageIdx];
            if (desc.PageIndex != pageIdx ||
                desc.ClusterCount == 0u ||
                desc.UncompressedSize > dir.MaxPageUncompressedBytes ||
                desc.FileByteOffset < prevEnd ||
                desc.FileByteOffset > dir.TotalVPAGSectionBytes ||
                desc.CompressedSize > dir.TotalVPAGSectionBytes - desc.FileByteOffset) {
                SetError(outError, "VPAG page descriptor out of bounds");
                return false;
            }
            prevEnd = desc.FileByteOffset + desc.CompressedSize;
            if (pageIdx < dir.RootPageCount) {
                rootEnd = AlignUp8U64(prevEnd);
            }
            if (static_cast<uint64_t>(desc.FirstDependencyIndex) + desc.DependencyCount > dir.DependencyPageIndices.size() ||
                static_cast<uint64_t>(desc.FirstFixupIndex) + desc.FixupCount > dir.FixupEntries.size()) {
                SetError(outError, "VPAG dependency/fixup slice out of bounds");
                return false;
            }
            for (uint32_t di = 0u; di < desc.DependencyCount; ++di) {
                if (dir.DependencyPageIndices[desc.FirstDependencyIndex + di] >= pageIdx) {
                    SetError(outError, "VPAG dependency index is not strictly topological (< pageIndex)");
                    return false;
                }
            }
        }
        if (rootEnd - dir.DirectoryBytes != dir.RootPagesTotalBytes) {
            SetError(outError, "VPAG RootPagesTotalBytes disagrees with root page offsets");
            return false;
        }

        outDirectory = std::move(dir);
        return true;
    }

    bool VirtualGeometryPageBuilder::DeserializeVPAGSection(std::span<const uint8_t> bytes,
                                                            VirtualGeometryPageData& outData,
                                                            std::string* outError) {
        outData = {};
        if (!ParseVPAGDirectory(bytes, outData.Directory, outError)) {
            outData = {};
            return false;
        }
        if (static_cast<uint64_t>(bytes.size()) != outData.Directory.TotalVPAGSectionBytes) {
            outData = {};
            SetError(outError, "VPAG section byte length disagrees with TotalVPAGSectionBytes");
            return false;
        }

        outData.PagePayloads.resize(outData.Directory.PageDescs.size());
        for (size_t i = 0u; i < outData.Directory.PageDescs.size(); ++i) {
            const auto& desc = outData.Directory.PageDescs[i];
            outData.PagePayloads[i].resize(desc.CompressedSize);
            if (desc.CompressedSize > 0u) {
                std::memcpy(outData.PagePayloads[i].data(),
                            bytes.data() + desc.FileByteOffset,
                            desc.CompressedSize);
            }
        }

        if (!Validate(outData, nullptr, outError)) {
            outData = {};
            return false;
        }
        return true;
    }

    bool VirtualGeometryPageBuilder::ValidateDecodedPagePayload(const VirtualGeometryPageDirectory& directory,
                                                                uint32_t pageIndex,
                                                                std::span<const uint8_t> uncompressedPayload,
                                                                std::string* outError) {
        if (pageIndex >= directory.PageDescs.size()) {
            SetError(outError, "VPAG pageIndex out of range");
            return false;
        }
        const auto& desc = directory.PageDescs[pageIndex];
        if (uncompressedPayload.size() != desc.UncompressedSize ||
            uncompressedPayload.size() < sizeof(VirtualGeometryPagePayloadHeader)) {
            SetError(outError, "VPAG decoded page byte length mismatch");
            return false;
        }
        const uint32_t calcFullCrc = ComputeCRC32(uncompressedPayload.data(), uncompressedPayload.size());
        if (calcFullCrc != desc.UncompressedCRC32) {
            SetError(outError, "VPAG uncompressed page CRC32 mismatch");
            return false;
        }

        VirtualGeometryPagePayloadHeader hdr{};
        std::memcpy(&hdr, uncompressedPayload.data(), sizeof(hdr));
        if (hdr.Magic != kVirtualGeometryPageMagic ||
            hdr.PageIndex != pageIndex ||
            hdr.ClusterCount != desc.ClusterCount ||
            hdr.GroupCount != desc.GroupCount ||
            hdr.QuantizeStepShift != directory.QuantizeStepShift ||
            hdr.TotalUncompressedBytes != desc.UncompressedSize) {
            SetError(outError, "VPAG decoded page header metadata mismatch");
            return false;
        }

        const uint32_t calcBodyCrc = (hdr.TotalUncompressedBytes > sizeof(hdr))
            ? ComputeCRC32(uncompressedPayload.data() + sizeof(hdr),
                           hdr.TotalUncompressedBytes - sizeof(hdr))
            : 0u;
        if (calcBodyCrc != hdr.PayloadCRC32) {
            SetError(outError, "VPAG decoded page PayloadCRC32 mismatch");
            return false;
        }

        const uint64_t headersEnd = static_cast<uint64_t>(hdr.QuantizedHeadersByteOffset) +
            static_cast<uint64_t>(hdr.ClusterCount) * sizeof(GPUQuantizedClusterHeader);
        const uint64_t nodeIdxEnd = static_cast<uint64_t>(hdr.DAGNodeIndicesByteOffset) +
            static_cast<uint64_t>(hdr.ClusterCount) * sizeof(uint32_t);
        if (hdr.QuantizedHeadersByteOffset < sizeof(hdr) ||
            headersEnd > hdr.VerticesByteOffset ||
            hdr.VerticesByteOffset > hdr.TrianglesByteOffset ||
            hdr.TrianglesByteOffset > hdr.DAGNodeIndicesByteOffset ||
            nodeIdxEnd > hdr.TotalUncompressedBytes) {
            SetError(outError, "VPAG decoded page sub-array offsets out of bounds");
            return false;
        }

        return true;
    }

    bool VirtualGeometryPageBuilder::DecodePagePayloadInto(const VirtualGeometryPageDirectory& directory,
                                                           uint32_t pageIndex,
                                                           std::span<const uint8_t> storedBytes,
                                                           std::span<uint8_t> dstUncompressed,
                                                           std::string* outError) {
        if (pageIndex >= directory.PageDescs.size()) {
            SetError(outError, "VPAG pageIndex out of range");
            return false;
        }
        const auto& desc = directory.PageDescs[pageIndex];
        if (storedBytes.size() != desc.CompressedSize) {
            SetError(outError, "VPAG stored page byte count disagrees with PageDesc::CompressedSize");
            return false;
        }
        if (dstUncompressed.size() != desc.UncompressedSize) {
            SetError(outError, "VPAG decode destination span size disagrees with PageDesc::UncompressedSize");
            return false;
        }

        const uint32_t calcStoredCrc = ComputeCRC32(storedBytes.data(), storedBytes.size());
        if (calcStoredCrc != desc.CompressedCRC32) {
            SetError(outError, "VPAG stored page CompressedCRC32 mismatch");
            return false;
        }

        if ((desc.Flags & kVirtualGeometryPageFlagCompressedLZ4) != 0u) {
            std::string lz4Err;
            if (!DecompressLZ4Into(storedBytes, dstUncompressed, &lz4Err)) {
                SetError(outError, "VPAG LZ4 decompression failed: " + lz4Err);
                return false;
            }
        } else {
            if (storedBytes.size() != dstUncompressed.size()) {
                SetError(outError, "VPAG uncompressed stored page size mismatch");
                return false;
            }
            if (!storedBytes.empty()) {
                std::memcpy(dstUncompressed.data(), storedBytes.data(), storedBytes.size());
            }
        }

        return ValidateDecodedPagePayload(directory, pageIndex, dstUncompressed, outError);
    }

    bool VirtualGeometryPageBuilder::DecodePagePayload(const VirtualGeometryPageDirectory& directory,
                                                       uint32_t pageIndex,
                                                       std::span<const uint8_t> storedBytes,
                                                       std::vector<uint8_t>& outUncompressed,
                                                       std::string* outError) {
        outUncompressed.clear();
        if (pageIndex >= directory.PageDescs.size()) {
            SetError(outError, "VPAG pageIndex out of range");
            return false;
        }
        const auto& desc = directory.PageDescs[pageIndex];
        outUncompressed.resize(desc.UncompressedSize);
        if (!DecodePagePayloadInto(directory, pageIndex, storedBytes, outUncompressed, outError)) {
            outUncompressed.clear();
            return false;
        }
        return true;
    }

    bool VirtualGeometryPageBuilder::InspectPageCluster(std::span<const uint8_t> uncompressedPayload,
                                                        uint16_t localClusterIndex,
                                                        GPUQuantizedClusterHeader& outHeader,
                                                        std::vector<QuantizedClusterVertex>& outVertices,
                                                        std::vector<uint8_t>& outTriangles,
                                                        uint32_t& outDAGNodeIndex,
                                                        std::string* outError) {
        outHeader = {};
        outVertices.clear();
        outTriangles.clear();
        outDAGNodeIndex = kStaticClusterDAGInvalidIndex;

        if (uncompressedPayload.size() < sizeof(VirtualGeometryPagePayloadHeader)) {
            SetError(outError, "VPAG page payload smaller than header");
            return false;
        }
        VirtualGeometryPagePayloadHeader hdr{};
        std::memcpy(&hdr, uncompressedPayload.data(), sizeof(hdr));
        if (hdr.Magic != kVirtualGeometryPageMagic ||
            uncompressedPayload.size() < hdr.TotalUncompressedBytes ||
            localClusterIndex >= hdr.ClusterCount) {
            SetError(outError, "VPAG cluster inspection parameters invalid");
            return false;
        }

        const size_t qHdrOff = static_cast<size_t>(hdr.QuantizedHeadersByteOffset) +
            static_cast<size_t>(localClusterIndex) * sizeof(GPUQuantizedClusterHeader);
        const size_t nodeIdxOff = static_cast<size_t>(hdr.DAGNodeIndicesByteOffset) +
            static_cast<size_t>(localClusterIndex) * sizeof(uint32_t);
        if (qHdrOff + sizeof(GPUQuantizedClusterHeader) > uncompressedPayload.size() ||
            nodeIdxOff + sizeof(uint32_t) > uncompressedPayload.size()) {
            SetError(outError, "VPAG cluster header or DAG node index out of bounds");
            return false;
        }

        std::memcpy(&outHeader, uncompressedPayload.data() + qHdrOff, sizeof(GPUQuantizedClusterHeader));
        std::memcpy(&outDAGNodeIndex, uncompressedPayload.data() + nodeIdxOff, sizeof(uint32_t));

        const size_t vertBytes = static_cast<size_t>(outHeader.VertexCount) * sizeof(QuantizedClusterVertex);
        const size_t triBytes = static_cast<size_t>(outHeader.TriangleCount) * 3ull;
        if (static_cast<size_t>(outHeader.VertexByteOffset) + vertBytes > uncompressedPayload.size() ||
            static_cast<size_t>(outHeader.TriangleByteOffset) + triBytes > uncompressedPayload.size()) {
            SetError(outError, "VPAG cluster vertex/triangle slice out of bounds");
            return false;
        }

        outVertices.resize(outHeader.VertexCount);
        if (vertBytes > 0u) {
            std::memcpy(outVertices.data(), uncompressedPayload.data() + outHeader.VertexByteOffset, vertBytes);
        }
        outTriangles.resize(triBytes);
        if (triBytes > 0u) {
            std::memcpy(outTriangles.data(), uncompressedPayload.data() + outHeader.TriangleByteOffset, triBytes);
        }
        return true;
    }

    bool VirtualGeometryPageBuilder::OpenStreamFromFile(const std::filesystem::path& kitebinPath,
                                                          VirtualGeometryOpenedStream& outStream,
                                                          std::string* outError) {
        outStream = {};
        const FileSystem::FileStatResult st = FileSystem::StatFile(kitebinPath);
        if (!st.Exists || !st.IsRegularFile || st.Size < sizeof(KTDCHeader)) {
            SetError(outError, "KTDC .kitebin asset missing or smaller than header");
            return false;
        }

        constexpr uint64_t kInitialPrefixRead = 4096ull;
        const uint64_t prefixSize = (std::min)(st.Size, kInitialPrefixRead);
        std::vector<uint8_t> ktdcPrefix;
        std::string ioErr;
        if (!FileSystem::ReadFileRange(kitebinPath, 0ull, prefixSize, ktdcPrefix, &ioErr)) {
            SetError(outError, ioErr);
            return false;
        }
        outStream.BytesReadFromStorage += ktdcPrefix.size();

        KTDCHeader rawHdr{};
        std::memcpy(&rawHdr, ktdcPrefix.data(), sizeof(rawHdr));
        if (rawHdr.PayloadOffset64 > prefixSize && rawHdr.PayloadOffset64 <= st.Size &&
            rawHdr.SectionCount <= 1024u) {
            if (!FileSystem::ReadFileRange(kitebinPath, 0ull, rawHdr.PayloadOffset64, ktdcPrefix, &ioErr)) {
                SetError(outError, ioErr);
                return false;
            }
            outStream.BytesReadFromStorage += ktdcPrefix.size();
        }

        SectionedBinaryReader ktdcReader;
        if (!ktdcReader.ParseHeaderAndTable(ktdcPrefix, "MESH", &ioErr)) {
            SetError(outError, ioErr);
            return false;
        }
        const KTDCSectionEntry* vpagSec = ktdcReader.FindSection("VPAG");
        if (!vpagSec) {
            SetError(outError, "KTDC .kitebin does not contain a VPAG streaming section");
            return false;
        }
        if (vpagSec->SectionSchemaVersion != kVirtualGeometryPageSchemaVersion ||
            vpagSec->Size64 < sizeof(VirtualGeometrySectionHeader)) {
            SetError(outError, "KTDC VPAG section version mismatch or truncated");
            return false;
        }

        std::vector<uint8_t> vpagHdrBytes;
        if (!FileSystem::ReadFileRange(
                kitebinPath, vpagSec->Offset64, sizeof(VirtualGeometrySectionHeader), vpagHdrBytes, &ioErr)) {
            SetError(outError, ioErr);
            return false;
        }
        outStream.BytesReadFromStorage += vpagHdrBytes.size();

        VirtualGeometrySectionHeader vpagHdr{};
        std::memcpy(&vpagHdr, vpagHdrBytes.data(), sizeof(vpagHdr));
        if (std::memcmp(vpagHdr.Magic, "VPAG", 4u) != 0 ||
            vpagHdr.SchemaVersion != kVirtualGeometryPageSchemaVersion ||
            vpagHdr.TotalVPAGSectionBytes != vpagSec->Size64 ||
            vpagHdr.DirectoryBytes < sizeof(VirtualGeometrySectionHeader) ||
            vpagHdr.DirectoryBytes > vpagSec->Size64 ||
            vpagHdr.RootPagesTotalBytes > vpagSec->Size64 - vpagHdr.DirectoryBytes) {
            SetError(outError, "VPAG section header invalid inside KTDC container");
            return false;
        }

        const uint64_t initialSpan = vpagHdr.DirectoryBytes + vpagHdr.RootPagesTotalBytes;
        std::vector<uint8_t> dirAndRoots;
        if (!FileSystem::ReadFileRange(kitebinPath, vpagSec->Offset64, initialSpan, dirAndRoots, &ioErr)) {
            SetError(outError, ioErr);
            return false;
        }
        outStream.BytesReadFromStorage += dirAndRoots.size();

        if (!ParseVPAGDirectory(
                std::span<const uint8_t>(dirAndRoots.data(), static_cast<size_t>(vpagHdr.DirectoryBytes)),
                outStream.Directory,
                outError)) {
            outStream = {};
            return false;
        }

        outStream.VPAGSectionFileOffset = vpagSec->Offset64;
        outStream.VPAGSectionSizeBytes = vpagSec->Size64;
        outStream.RootPagePayloads.resize(outStream.Directory.RootPageCount);
        for (uint32_t r = 0u; r < outStream.Directory.RootPageCount; ++r) {
            const auto& rDesc = outStream.Directory.PageDescs[r];
            if (rDesc.FileByteOffset < outStream.Directory.DirectoryBytes ||
                rDesc.FileByteOffset + rDesc.CompressedSize > initialSpan) {
                outStream = {};
                SetError(outError, "VPAG Root Page extends outside RootPagesTotalBytes");
                return false;
            }
            const std::span<const uint8_t> stored(
                dirAndRoots.data() + rDesc.FileByteOffset,
                rDesc.CompressedSize);
            if (!DecodePagePayload(outStream.Directory, r, stored, outStream.RootPagePayloads[r], outError)) {
                outStream = {};
                return false;
            }
        }
        return true;
    }

    bool VirtualGeometryPageBuilder::ReadAndDecodePageFromFile(const std::filesystem::path& kitebinPath,
                                                               const VirtualGeometryOpenedStream& stream,
                                                               uint32_t pageIndex,
                                                               std::vector<uint8_t>& outUncompressed,
                                                               std::string* outError) {
        outUncompressed.clear();
        if (pageIndex >= stream.Directory.PageDescs.size()) {
            SetError(outError, "Requested VPAG pageIndex out of range");
            return false;
        }
        const auto& desc = stream.Directory.PageDescs[pageIndex];
        uint64_t relOffset = 0ull;
        uint64_t relEnd = 0ull;
        if (!SafeAddU64(stream.VPAGSectionFileOffset, desc.FileByteOffset, relOffset) ||
            !SafeAddU64(desc.FileByteOffset, desc.CompressedSize, relEnd) ||
            relEnd > stream.VPAGSectionSizeBytes) {
            SetError(outError, "VPAG page byte range exceeds section bounds");
            return false;
        }

        std::vector<uint8_t> storedBytes;
        if (!FileSystem::ReadFileRange(kitebinPath, relOffset, desc.CompressedSize, storedBytes, outError)) {
            return false;
        }
        return DecodePagePayload(stream.Directory, pageIndex, storedBytes, outUncompressed, outError);
    }

    bool VirtualGeometryPageBuilder::ReadAndDecodePageFromPackage(const Package& pkg,
                                                                  const std::string& virtualPath,
                                                                  const VirtualGeometryOpenedStream& stream,
                                                                  uint32_t pageIndex,
                                                                  std::vector<uint8_t>& outUncompressed,
                                                                  std::string* outError) {
        outUncompressed.clear();
        if (pageIndex >= stream.Directory.PageDescs.size()) {
            SetError(outError, "Requested VPAG pageIndex out of range");
            return false;
        }
        const auto& desc = stream.Directory.PageDescs[pageIndex];
        uint64_t relOffset = 0ull;
        uint64_t relEnd = 0ull;
        if (!SafeAddU64(stream.VPAGSectionFileOffset, desc.FileByteOffset, relOffset) ||
            !SafeAddU64(desc.FileByteOffset, desc.CompressedSize, relEnd) ||
            relEnd > stream.VPAGSectionSizeBytes) {
            SetError(outError, "VPAG page byte range exceeds section bounds");
            return false;
        }

        std::vector<uint8_t> storedBytes;
        if (!pkg.TryReadEntryRange(virtualPath, relOffset, desc.CompressedSize, storedBytes, outError)) {
            return false;
        }
        return DecodePagePayload(stream.Directory, pageIndex, storedBytes, outUncompressed, outError);
    }

} // namespace Kite
