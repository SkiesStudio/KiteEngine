#include <Kite/AssetSerializer.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/GeometryCooker.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/GPUClusterDAGSelector.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/VisibilityBufferPass.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHILight.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHITransform.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#define DAG_CHECK(cond, msg)                                                                  \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";   \
            return false;                                                                     \
        }                                                                                     \
    } while (0)

namespace {
    using namespace Kite;
    using namespace Kite::RHI;

    struct UndirectedEdge {
        uint32_t A = 0u;
        uint32_t B = 0u;
        bool operator==(const UndirectedEdge&) const = default;
        bool operator<(const UndirectedEdge& o) const {
            return std::tie(A, B) < std::tie(o.A, o.B);
        }
    };

    std::vector<UndirectedEdge> ComputeBoundaryLoop(std::span<const uint32_t> indices) {
        std::map<UndirectedEdge, uint32_t> counts;
        for (size_t i = 0u; i + 2u < indices.size(); i += 3u) {
            auto add = [&](uint32_t u, uint32_t v) {
                counts[u <= v ? UndirectedEdge{ u, v } : UndirectedEdge{ v, u }] += 1u;
            };
            add(indices[i + 0u], indices[i + 1u]);
            add(indices[i + 1u], indices[i + 2u]);
            add(indices[i + 2u], indices[i + 0u]);
        }
        std::vector<UndirectedEdge> edges;
        for (const auto& [e, c] : counts) {
            if ((c & 1u) != 0u) edges.push_back(e);
        }
        return edges;
    }

    KiteMeshSource CreateSubdividedGridSource(const std::string& name,
                                              uint32_t segX,
                                              uint32_t segZ,
                                              float width,
                                              float depth,
                                              float waveAmp,
                                              uint32_t splitZForMaterial = 0u,
                                              std::vector<StaticMeshMaterialRange>* outRanges = nullptr) {
        KiteMeshSource mesh;
        mesh.Name = name;
        const uint32_t vx = segX + 1u;
        const uint32_t vz = segZ + 1u;
        mesh.Vertices.resize(static_cast<size_t>(vx) * vz);
        mesh.Normals.resize(static_cast<size_t>(vx) * vz);
        mesh.UVs.resize(static_cast<size_t>(vx) * vz);

        for (uint32_t z = 0u; z < vz; ++z) {
            const float tz = static_cast<float>(z) / static_cast<float>(segZ);
            const float pz = (tz - 0.5f) * depth;
            for (uint32_t x = 0u; x < vx; ++x) {
                const float tx = static_cast<float>(x) / static_cast<float>(segX);
                const float px = (tx - 0.5f) * width;
                const float py = waveAmp * std::sin(tx * 6.28318f * 1.5f) * std::cos(tz * 6.28318f * 1.5f);
                const size_t vi = static_cast<size_t>(z) * vx + x;
                mesh.Vertices[vi] = { px, py, pz };
                mesh.Normals[vi] = { 0.0f, 1.0f, 0.0f };
                mesh.UVs[vi] = { tx * 4.0f, tz * 4.0f };
            }
        }

        if (outRanges) outRanges->clear();
        const uint32_t splitRow = (splitZForMaterial > 0u && splitZForMaterial < segZ) ? splitZForMaterial : segZ;
        uint32_t mat0End = 0u;
        for (uint32_t z = 0u; z < segZ; ++z) {
            if (z == splitRow && outRanges) {
                mat0End = static_cast<uint32_t>(mesh.Indices.size());
            }
            for (uint32_t x = 0u; x < segX; ++x) {
                const uint32_t i00 = z * vx + x;
                const uint32_t i10 = z * vx + (x + 1u);
                const uint32_t i01 = (z + 1u) * vx + x;
                const uint32_t i11 = (z + 1u) * vx + (x + 1u);
                // CCW winding for upward (+Y) normal in RH coordinates
                mesh.Indices.push_back(i00);
                mesh.Indices.push_back(i01);
                mesh.Indices.push_back(i11);
                mesh.Indices.push_back(i00);
                mesh.Indices.push_back(i11);
                mesh.Indices.push_back(i10);
            }
        }
        if (outRanges) {
            if (splitRow < segZ && mat0End > 0u && mat0End < mesh.Indices.size()) {
                outRanges->push_back({ 0u, 0u, mat0End });
                outRanges->push_back({ 1u, mat0End, static_cast<uint32_t>(mesh.Indices.size()) - mat0End });
            } else {
                outRanges->push_back({ 0u, 0u, static_cast<uint32_t>(mesh.Indices.size()) });
            }
        }
        mesh.BoundingSize = { width, std::max(0.25f, waveAmp * 2.0f), depth };
        mesh.HalfExtent = mesh.BoundingSize * 0.5f;
        return mesh;
    }

    float HalfToFloat(uint16_t h) {
        const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16u;
        uint32_t exp = (h >> 10u) & 0x1Fu;
        uint32_t mant = h & 0x3FFu;
        uint32_t bits = 0u;
        if (exp == 0u) {
            if (mant == 0u) bits = sign;
            else {
                exp = 1u;
                while ((mant & 0x400u) == 0u) { mant <<= 1u; --exp; }
                mant &= 0x3FFu;
                bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
            }
        } else if (exp == 31u) {
            bits = sign | 0x7F800000u | (mant << 13u);
        } else {
            bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
        }
        float out = 0.0f;
        std::memcpy(&out, &bits, sizeof(float));
        return out;
    }

    std::vector<glm::uvec2> ReadbackRG32UInt(RHITexture& tex, RHIResourceLayout currentLayout = RHIResourceLayout::ShaderResource) {
        auto& device = RHIDevice::Get();
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        if (!w || !h) return {};
        const uint32_t rawRow = w * 8u;
        const uint32_t align = std::max<uint32_t>(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = (rawRow + align - 1u) & ~(align - 1u);
        RHIBufferDesc desc{};
        desc.Size = static_cast<uint64_t>(rowPitch) * h;
        desc.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(desc) || !cmd.Init() || !cmd.Begin()) return {};
        cmd.TransitionTexture(tex.GetNative(), currentLayout, RHIResourceLayout::CopySource);
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = rowPitch;
        layout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return {};
        std::vector<glm::uvec2> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            const auto* row = reinterpret_cast<const uint32_t*>(mapped + static_cast<size_t>(y) * rowPitch);
            for (uint32_t x = 0u; x < w; ++x) {
                out[static_cast<size_t>(y) * w + x] = { row[x * 2u + 0u], row[x * 2u + 1u] };
            }
        }
        rb.Unmap();
        return out;
    }

    std::vector<glm::vec4> ReadbackRGBA16F(RHITexture& tex, RHIResourceLayout currentLayout = RHIResourceLayout::ShaderResource) {
        auto& device = RHIDevice::Get();
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        if (!w || !h) return {};
        const uint32_t rawRow = w * 8u;
        const uint32_t align = std::max<uint32_t>(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = (rawRow + align - 1u) & ~(align - 1u);
        RHIBufferDesc desc{};
        desc.Size = static_cast<uint64_t>(rowPitch) * h;
        desc.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(desc) || !cmd.Init() || !cmd.Begin()) return {};
        cmd.TransitionTexture(tex.GetNative(), currentLayout, RHIResourceLayout::CopySource);
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = rowPitch;
        layout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return {};
        std::vector<glm::vec4> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            const auto* row = reinterpret_cast<const uint16_t*>(mapped + static_cast<size_t>(y) * rowPitch);
            for (uint32_t x = 0u; x < w; ++x) {
                out[static_cast<size_t>(y) * w + x] = glm::vec4(
                    HalfToFloat(row[x * 4u + 0u]),
                    HalfToFloat(row[x * 4u + 1u]),
                    HalfToFloat(row[x * 4u + 2u]),
                    HalfToFloat(row[x * 4u + 3u]));
            }
        }
        rb.Unmap();
        return out;
    }

    bool RunCPUTests() {
        static_assert(sizeof(GPUClusterDAGHeader) == 64);
        static_assert(sizeof(GPUClusterDAGLevelTable) == 128);
        static_assert(sizeof(GPUClusterDAGGroup) == 48);
        static_assert(sizeof(GPUClusterDAGNode) == 96);
        static_assert(sizeof(GPUSelectedCluster) == 32);
        static_assert(sizeof(DAGInstanceInput) == 32);
        static_assert(sizeof(DAGCutConstants) == 64);
        static_assert(sizeof(DAGCutTelemetry) == 64);

        // 1. C23-07.1 Deterministic multi-level Cluster DAG cook on subdivided grid
        const KiteMeshSource gridMesh = CreateSubdividedGridSource("DAG_Grid_28x28", 28u, 28u, 10.0f, 10.0f, 0.35f);
        StaticClusterDAGProfile dagProfile{};
        dagProfile.BaseMeshletProfile.MaxVertices = 64u;
        dagProfile.BaseMeshletProfile.MaxTriangles = 126u;
        dagProfile.TargetClustersPerGroup = 4u;
        dagProfile.SimplifyTargetRatio = 0.5f;

        const StaticClusterDAGBuildResult buildA = StaticClusterDAGBuilder::Build(gridMesh, dagProfile);
        const StaticClusterDAGBuildResult buildB = StaticClusterDAGBuilder::Build(gridMesh, dagProfile);
        DAG_CHECK(buildA.Success && buildB.Success, "Deterministic ClusterDAG build failed: " + buildA.ErrorMessage);
        DAG_CHECK(buildA.Data == buildB.Data, "ClusterDAG build is non-deterministic");
        DAG_CHECK(buildA.Data.LevelCount >= 3u, "Expected >= 3 DAG levels on 28x28 grid");
        DAG_CHECK(buildA.Data.Groups.size() >= 3u, "Expected >= 3 DAG groups on 28x28 grid");

        std::vector<uint8_t> gpuBlobA, gpuBlobB;
        std::string blobErr;
        DAG_CHECK(StaticClusterDAGBuilder::PackGPUHierarchyBlob(buildA.Data, gpuBlobA, &blobErr) &&
                  StaticClusterDAGBuilder::PackGPUHierarchyBlob(buildB.Data, gpuBlobB, &blobErr) &&
                  gpuBlobA == gpuBlobB,
                  "PackGPUHierarchyBlob determinism failed: " + blobErr);

        // Verify per-group boundary loop preservation AND mixed-level cut seam closure
        for (const auto& g : buildA.Data.Groups) {
            std::vector<uint32_t> childTris, parentTris, tmp;
            for (uint32_t c = 0u; c < g.ChildCount; ++c) {
                buildA.Data.BuildNodeExpandedIndices(buildA.Data.GroupChildNodes[g.ChildOffset + c], tmp);
                childTris.insert(childTris.end(), tmp.begin(), tmp.end());
            }
            for (uint32_t p = 0u; p < g.ParentCount; ++p) {
                buildA.Data.BuildNodeExpandedIndices(buildA.Data.GroupParentNodes[g.ParentOffset + p], tmp);
                parentTris.insert(parentTris.end(), tmp.begin(), tmp.end());
            }
            DAG_CHECK(ComputeBoundaryLoop(childTris) == ComputeBoundaryLoop(parentTris),
                      "Group exterior boundary loop changed across parent/child replacement");
        }

        // Verify mixed-level neighbor cut (refine only one group at highest child level) matches outer mesh boundary identically
        {
            std::set<uint32_t> mixedCut(buildA.Data.RootNodeIndices.begin(), buildA.Data.RootNodeIndices.end());
            const auto& topG = buildA.Data.Groups.back();
            bool parentsInCut = true;
            for (uint32_t p = 0u; p < topG.ParentCount; ++p) {
                if (mixedCut.count(buildA.Data.GroupParentNodes[topG.ParentOffset + p]) == 0u) parentsInCut = false;
            }
            if (parentsInCut) {
                for (uint32_t p = 0u; p < topG.ParentCount; ++p) mixedCut.erase(buildA.Data.GroupParentNodes[topG.ParentOffset + p]);
                for (uint32_t c = 0u; c < topG.ChildCount; ++c) mixedCut.insert(buildA.Data.GroupChildNodes[topG.ChildOffset + c]);
            }
            std::vector<uint32_t> cutTris, tmp;
            for (uint32_t ni : mixedCut) {
                buildA.Data.BuildNodeExpandedIndices(ni, tmp);
                cutTris.insert(cutTris.end(), tmp.begin(), tmp.end());
            }
            std::vector<uint32_t> srcIndicesCopy = gridMesh.Indices;
            DAG_CHECK(ComputeBoundaryLoop(cutTris) == ComputeBoundaryLoop(srcIndicesCopy),
                      "Mixed-level DAG cut altered mesh exterior boundary / introduced crack!");
        }

        // 2. Multi-material + open border + caller lock preservation
        {
            std::vector<StaticMeshMaterialRange> ranges;
            const KiteMeshSource twoMatMesh = CreateSubdividedGridSource(
                "DAG_TwoMat_24x24", 24u, 24u, 8.0f, 8.0f, 0.25f, 12u, &ranges);
            std::vector<uint8_t> callerLocks(twoMatMesh.Vertices.size(), 0u);
            callerLocks[twoMatMesh.Indices[0]] = 1u;
            const auto multiRes = StaticClusterDAGBuilder::Build(twoMatMesh, dagProfile, ranges, callerLocks);
            DAG_CHECK(multiRes.Success && !multiRes.Data.Groups.empty(),
                      "Multi-material ClusterDAG build failed: " + multiRes.ErrorMessage);
            for (const auto& g : multiRes.Data.Groups) {
                for (uint32_t c = 0u; c < g.ChildCount; ++c) {
                    DAG_CHECK(multiRes.Data.Nodes[multiRes.Data.GroupChildNodes[g.ChildOffset + c]].MaterialSlot == g.MaterialSlot,
                              "Cross-material child in group");
                }
                for (uint32_t p = 0u; p < g.ParentCount; ++p) {
                    DAG_CHECK(multiRes.Data.Nodes[multiRes.Data.GroupParentNodes[g.ParentOffset + p]].MaterialSlot == g.MaterialSlot,
                              "Cross-material parent in group");
                }
            }
        }

        // 3. C23-07.1 Topology Validator fault injection
        {
            std::string err;
            DAG_CHECK(StaticClusterDAGBuilder::Validate(buildA.Data, &gridMesh, &err), "Valid DAG failed Validate(): " + err);

            // (a) Cycle detection
            {
                StaticClusterDAGData bad = buildA.Data;
                const uint32_t l0 = bad.GroupChildNodes[bad.Groups[0].ChildOffset];
                bad.Nodes[l0].ChildGroupIndex = bad.Groups[0].GroupIndex;
                DAG_CHECK(!StaticClusterDAGBuilder::Validate(bad, nullptr, &err), "Cycle was not detected");
            }
            // (b) Invalid slice range
            {
                StaticClusterDAGData bad = buildA.Data;
                bad.Nodes[0].TriangleOffset += 3u;
                DAG_CHECK(!StaticClusterDAGBuilder::Validate(bad, nullptr, &err), "Invalid slice range was not detected");
            }
            // (c) Incomplete group replacement
            {
                StaticClusterDAGData bad = buildA.Data;
                bad.Nodes[bad.GroupChildNodes[bad.Groups[0].ChildOffset]].ParentGroupIndex = kStaticClusterDAGInvalidIndex;
                DAG_CHECK(!StaticClusterDAGBuilder::Validate(bad, nullptr, &err), "Incomplete group replacement was not detected");
            }
            // (d) Non-monotonic error
            {
                StaticClusterDAGData bad = buildA.Data;
                bad.Groups[0].Error = 0.0f;
                DAG_CHECK(!StaticClusterDAGBuilder::Validate(bad, nullptr, &err), "Non-monotonic error was not detected");
            }
            // (e) Non-enclosing sphere
            {
                StaticClusterDAGData bad = buildA.Data;
                bad.Groups[0].BoundsSphereRadius *= 0.1f;
                DAG_CHECK(!StaticClusterDAGBuilder::Validate(bad, nullptr, &err), "Non-enclosing group sphere was not detected");
            }
            // (f) Broken seam
            {
                StaticClusterDAGData bad = buildA.Data;
                const uint32_t parIdx = bad.GroupParentNodes[bad.Groups[0].ParentOffset];
                auto& pn = bad.Nodes[parIdx];
                if (pn.VertexCount > 0u) {
                    bad.ClusterVertices[pn.VertexOffset] = (bad.ClusterVertices[pn.VertexOffset] + 1u) % bad.SourceVertexCount;
                }
                DAG_CHECK(!StaticClusterDAGBuilder::Validate(bad, nullptr, &err), "Broken exterior seam was not detected");
            }
            // (g) Broken leaf coverage
            {
                StaticClusterDAGData bad = buildA.Data;
                bad.LeafSourceTriangleIndices[0] = bad.LeafSourceTriangleIndices[1];
                DAG_CHECK(!StaticClusterDAGBuilder::Validate(bad, nullptr, &err), "Broken coverage was not detected");
            }
            // (h) Duplicate StableNodeID
            {
                StaticClusterDAGData bad = buildA.Data;
                bad.Nodes[1].StableNodeID = bad.Nodes[0].StableNodeID;
                DAG_CHECK(!StaticClusterDAGBuilder::Validate(bad, nullptr, &err), "Duplicate StableNodeID was not detected");
            }
        }

        // 4. KTDC v3 CDAG serialization, Cooker invalidation & corrupt fallback
        {
            GeometryCookRequest cookReq{};
            cookReq.ClusterDAGProfile = dagProfile;
            SHA256Digest contentHash{};
            contentHash.Bytes.fill(0x3Au);
            SHA256Digest profileHash{};
            profileHash.Bytes.fill(0x5Bu);

            const SHA256Digest key1 = GeometryCooker::ComputeStaticMeshProductKey(
                1001ull, "meshes/dag_grid.kite", contentHash, profileHash, cookReq.LODProfile, true, cookReq.MeshletProfile, true, dagProfile, true);
            GeometryCookRequest diffReq = cookReq;
            diffReq.ClusterDAGProfile.SimplifyTargetRatio = 0.7f;
            const SHA256Digest key2 = GeometryCooker::ComputeStaticMeshProductKey(
                1001ull, "meshes/dag_grid.kite", contentHash, profileHash, diffReq.LODProfile, true, diffReq.MeshletProfile, true, diffReq.ClusterDAGProfile, true);
            DAG_CHECK(key1 != key2, "ClusterDAGProfile change did not invalidate GeometryCooker product key");

            std::vector<uint8_t> ktdcBytes;
            std::string cookErr;
            StaticMeshLODChain cookedLODs;
            StaticMeshletData cookedMeshlets;
            StaticClusterDAGData cookedDAG;
            DAG_CHECK(GeometryCooker::CookStaticMeshBinary(
                          gridMesh, key1, cookReq, true, ktdcBytes, cookErr, &cookedLODs, true, &cookedMeshlets, true, &cookedDAG),
                      "CookStaticMeshBinary with CDAG failed: " + cookErr);

            KiteMeshSource decodedMesh;
            KiteBinaryLoadDiagnostics diag;
            DAG_CHECK(AssetSerializer::DeserializeKiteBinaryFromMemory(ktdcBytes, decodedMesh, &diag),
                      "DeserializeKiteBinaryFromMemory failed on cooked CDAG asset");
            DAG_CHECK(diag.HasDerivedClusterDAG && !diag.ClusterDAGFallbackToDiscreteLOD,
                      "Expected valid HasDerivedClusterDAG on roundtrip");
            DAG_CHECK(decodedMesh.DerivedClusterDAG == cookedDAG, "Decoded DerivedClusterDAG differs from cooked DAG");

            // Inject corrupt CDAG payload -> BASE + LODS still load via fallback
            SectionedBinaryReader reader;
            DAG_CHECK(reader.Parse(ktdcBytes, "MESH"), "Failed parsing KTDC sections");
            std::vector<SectionedBinaryWriter::SectionInput> mutated;
            for (const auto& sec : reader.Sections()) {
                SectionedBinaryWriter::SectionInput si{};
                std::memcpy(si.FourCC, sec.SectionFourCC, 4);
                si.SchemaVersion = sec.SectionSchemaVersion;
                si.Flags = sec.SectionFlags;
                std::span<const uint8_t> payload;
                reader.ReadSection(sec.SectionFourCC, sec.SectionSchemaVersion, payload);
                si.Data.assign(payload.begin(), payload.end());
                if (std::memcmp(sec.SectionFourCC, "CDAG", 4) == 0 && si.Data.size() > 64u) {
                    si.Data[20] ^= 0xFFu;
                    si.Data[48] ^= 0xAAu;
                }
                mutated.push_back(std::move(si));
            }
            std::vector<uint8_t> corruptBytes;
            DAG_CHECK(SectionedBinaryWriter::Serialize("MESH", key1, mutated, corruptBytes), "Failed re-serializing corrupt CDAG");
            KiteMeshSource fallbackMesh;
            KiteBinaryLoadDiagnostics fbDiag;
            DAG_CHECK(AssetSerializer::DeserializeKiteBinaryFromMemory(corruptBytes, fallbackMesh, &fbDiag),
                      "BASE mesh failed loading when optional CDAG section was corrupt");
            DAG_CHECK(fbDiag.UsedOptionalFallback && !fbDiag.HasDerivedClusterDAG &&
                      fbDiag.ClusterDAGFallbackToDiscreteLOD && !fbDiag.ClusterDAGFallbackReason.empty(),
                      "Corrupt CDAG did not record optional discrete-LOD fallback diagnostics");
        }

        std::cout << "[ClusterDAG] CPU tests PASSED (levels=" << buildA.Data.LevelCount
                  << ", groups=" << buildA.Data.Groups.size()
                  << ", roots=" << buildA.Data.RootNodeIndices.size()
                  << ", nodes=" << buildA.Data.Nodes.size() << ")\n";
        return true;
    }

    GPUInstanceData MakeTestInstance(uint32_t entityId,
                                     const glm::mat4& world,
                                     const ArenaGeometryHandle& geo,
                                     const glm::vec3& bMin,
                                     const glm::vec3& bMax) {
        GPUInstanceData inst{};
        PackMatrixColumns(world, inst.WorldCol0, inst.WorldCol1, inst.WorldCol2, inst.WorldCol3);
        PackMatrixColumns(world, inst.PrevWorldCol0, inst.PrevWorldCol1, inst.PrevWorldCol2, inst.PrevWorldCol3);
        const glm::vec3 c = glm::vec3(world * glm::vec4(0.5f * (bMin + bMax), 1.0f));
        const float sx = glm::length(glm::vec3(world[0]));
        const float sy = glm::length(glm::vec3(world[1]));
        const float sz = glm::length(glm::vec3(world[2]));
        const float maxScale = std::max({ sx, sy, sz, 1e-6f });
        inst.WorldBoundsSphere = glm::vec4(c, 0.5f * glm::length(bMax - bMin) * maxScale);
        inst.LocalBoundsMinAndScale = glm::vec4(bMin, maxScale);
        inst.LocalBoundsMaxAndPad = glm::vec4(bMax, 0.0f);
        inst.IdentityAndGeneration = { entityId, entityId, 0u, static_cast<uint32_t>(geo.GeometryGeneration & 0xFFFFFFFFull) };
        inst.ArenaOffsets = {
            static_cast<uint32_t>(geo.VertexByteOffset),
            static_cast<uint32_t>(geo.IndexByteOffset),
            geo.HasMeshlets ? static_cast<uint32_t>(geo.MeshletDescByteOffset) : 0u,
            static_cast<uint32_t>(geo.LODRecordByteOffset)
        };
        uint32_t flags = kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident;
        if (geo.HasMeshlets) flags |= kGPUInstanceFlagHasMeshlets;
        if (geo.HierarchyByteSize > 0ull) flags |= kGPUInstanceFlagHasClusterDAG;
        inst.MaterialAndFlags = {
            0u,
            PackLODSurfaceCull(static_cast<uint8_t>(geo.LODCount), 0u, SurfaceType::Opaque, CullMode::Back),
            flags,
            kGPUPipelineBucketOpaqueCullBack
        };
        inst.PrimaryGeometryAndMatGen = {
            geo.BaseIndex, geo.IndexCount, static_cast<uint32_t>(geo.BaseVertex), 1u
        };
        inst.ClusterAndReserved = {
            geo.HasMeshlets ? geo.MeshletCount : 0u,
            geo.HierarchyByteSize > 0ull ? static_cast<uint32_t>(geo.HierarchyByteOffset) : 0u,
            geo.HierarchyByteSize > 0ull ? static_cast<uint32_t>(geo.HierarchyByteSize) : 0u,
            0u
        };
        return inst;
    }

    std::shared_ptr<RHIMesh> BuildRHIMeshFromSource(const KiteMeshSource& src, const StaticMeshLODChain& lods, const char* name) {
        std::vector<RHIRawMeshLODInput> rawLevels;
        if (!lods.Levels.empty()) {
            for (const auto& lv : lods.Levels) {
                RHIRawMeshLODInput inp{};
                inp.Positions = lv.Positions;
                inp.Normals = lv.Normals;
                inp.UVs = lv.UVs;
                inp.Indices = lv.Indices;
                inp.ObjectSpaceError = lv.ObjectSpaceError;
                inp.RelativeError = lv.RelativeError;
                rawLevels.push_back(std::move(inp));
            }
        } else {
            RHIRawMeshLODInput inp{};
            inp.Positions = src.Vertices;
            inp.Normals = src.Normals;
            inp.UVs = src.UVs;
            inp.Indices = src.Indices;
            rawLevels.push_back(std::move(inp));
        }
        return RHIMesh::CreateFromRawWithLODs(rawLevels, glm::vec4(0.85f, 0.85f, 0.85f, 1.0f), name);
    }

    bool RunGPUTests(RHIType backend) {
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        devDesc.EnableNRIValidation = true;
        auto& device = RHIDevice::Get();
        DAG_CHECK(device.Init(devDesc), "RHIDevice::Init failed");
        DAG_CHECK(RHIShaderCompiler::Get().Init(), "RHIShaderCompiler::Init failed");
        DAG_CHECK(RHIBindlessRegistry::Get().InitWithDesc({}), "RHIBindlessRegistry init failed");
        struct RhiGuard {
            RHIDevice& dev;
            ~RhiGuard() {
                dev.WaitIdle();
                RHIBindlessRegistry::Get().Shutdown();
                RHIMaterial::ReleaseDefaultTextures();
                RHIShaderCompiler::Get().Shutdown();
                dev.Shutdown();
            }
        } guard{ device };

        const uint32_t initialErrCount = GetRHIValidationErrorCount();

        // Cook grid asset once (LODs + Meshlets + ClusterDAG + GPU blob)
        const KiteMeshSource gridSrc = CreateSubdividedGridSource("DAG_GPU_Grid", 28u, 28u, 10.0f, 10.0f, 0.35f);
        GeometryCookRequest cookReq{};
        cookReq.ClusterDAGProfile.BaseMeshletProfile.MaxVertices = 64u;
        cookReq.ClusterDAGProfile.BaseMeshletProfile.MaxTriangles = 126u;
        cookReq.ClusterDAGProfile.TargetClustersPerGroup = 4u;
        cookReq.ClusterDAGProfile.SimplifyTargetRatio = 0.5f;

        std::vector<uint8_t> cookedBytes;
        std::string cookErr;
        StaticMeshLODChain lodChain;
        StaticMeshletData meshlets;
        StaticClusterDAGData cdag;
        DAG_CHECK(GeometryCooker::CookStaticMeshBinary(
                      gridSrc, {}, cookReq, true, cookedBytes, cookErr, &lodChain, true, &meshlets, true, &cdag),
                  "CookStaticMeshBinary GPU fixture failed: " + cookErr);

        std::vector<uint8_t> gpuHierBlob;
        std::string blobErr;
        DAG_CHECK(StaticClusterDAGBuilder::PackGPUHierarchyBlob(cdag, gpuHierBlob, &blobErr),
                  "PackGPUHierarchyBlob failed: " + blobErr);

        auto gridMesh = BuildRHIMeshFromSource(gridSrc, lodChain, "DAG_GPU_GridMesh");
        auto gridView = gridMesh ? gridMesh->CaptureView() : nullptr;
        DAG_CHECK(gridView && gridView->IsValid(), "Failed building RHIMesh for DAG fixture");

        // =====================================================================
        // Test 1: C23-06.3 Budget Admission, Replacement & Fallback Recheck with Production CDAG
        // =====================================================================
        {
            UnifiedGeometryArena budgetArena;
            UnifiedGeometryArenaDesc aDesc{};
            aDesc.InitialCapacityBytes = 2ull * 1024ull * 1024ull;
            aDesc.MaxCapacityBytes = 8ull * 1024ull * 1024ull;
            aDesc.DeviceMemoryBudgetBytes = 8ull * 1024ull * 1024ull;
            aDesc.OptionalProductBudgetBytes = 1024ull; // Too small for meshlets + CDAG!
            aDesc.StagingBudgetBytes = 4ull * 1024ull * 1024ull;
            DAG_CHECK(budgetArena.Init(aDesc), "budgetArena.Init failed");

            AssetGeometryAdmissionRequest req{};
            req.AssetKey = 42ull;
            req.AssetName = "BudgetCDAGGrid";
            req.FallbackMeshView = gridView;
            req.OptionalMeshlets = &meshlets;
            req.OptionalHierarchyData = gpuHierBlob.data();
            req.OptionalHierarchyBytes = gpuHierBlob.size();

            AssetAdmissionReport repTight{};
            const ArenaGeometryHandle hTight = budgetArena.AdmitAssetGeneration(req, nullptr, &repTight);
            DAG_CHECK(hTight.Valid && repTight.FallbackResident && !repTight.MeshletsResident && !repTight.HierarchyResident &&
                      budgetArena.GetStats().BudgetRejectionCount > 0u,
                      "Tight budget did not reject optional CDAG while preserving fallback");

            // Relax budget -> admit fallback + meshlets + CDAG, then hot-reload replacement
            budgetArena.SetMemoryBudgets(8ull * 1024ull * 1024ull, 8ull * 1024ull * 1024ull, 4ull * 1024ull * 1024ull);
            AssetAdmissionReport repFit{};
            const ArenaGeometryHandle hFit = budgetArena.AdmitAssetGeneration(req, nullptr, &repFit);
            DAG_CHECK(hFit.Valid && hFit.HasHierarchy && repFit.HierarchyResident &&
                      repFit.HierarchyBytes >= gpuHierBlob.size() &&
                      budgetArena.GetStats().HierarchyUsedBytes > 0ull,
                      "Relaxed budget failed admitting production CDAG hierarchy");

            req.PreviousInFlightToken = device.GetLastSubmittedToken();
            AssetAdmissionReport repReload{};
            const ArenaGeometryHandle hReload = budgetArena.AdmitAssetGeneration(req, nullptr, &repReload);
            DAG_CHECK(hReload.Valid && hReload.HasHierarchy && repReload.HierarchyResident,
                      "Hot reload of CDAG generation failed");
            DAG_CHECK(device.WaitIdle(), "WaitIdle failed");
            budgetArena.ReclaimCompletedAllocations();
            DAG_CHECK(budgetArena.GetStats().OverlappingRetiredBytes == 0ull,
                      "Retired hierarchy blocks were not reclaimed after GPU completion");
            budgetArena.Shutdown();
        }

        // =====================================================================
        // Test 2 & 3 & 4: Arena + Stream Setup
        // =====================================================================
        UnifiedGeometryArena arena;
        DAG_CHECK(arena.Init({ 4ull * 1024ull * 1024ull, 32ull * 1024ull * 1024ull, "DAGMainArena" }), "Main arena init failed");
        AssetGeometryAdmissionRequest admitReq{};
        admitReq.AssetKey = 100ull;
        admitReq.AssetName = "DAGGridMain";
        admitReq.FallbackMeshView = gridView;
        admitReq.OptionalMeshlets = &meshlets;
        admitReq.OptionalHierarchyData = gpuHierBlob.data();
        admitReq.OptionalHierarchyBytes = gpuHierBlob.size();
        const ArenaGeometryHandle geoHandle = arena.AdmitAssetGeneration(admitReq);
        DAG_CHECK(geoHandle.Valid && geoHandle.HasHierarchy && geoHandle.HierarchyByteSize == gpuHierBlob.size(),
                  "Main arena failed admitting CDAG mesh");

        // Also upload a deliberately corrupt CDAG header blob to test InvalidHierarchy fallback on GPU
        std::vector<uint8_t> corruptHier = gpuHierBlob;
        corruptHier[0] = 0xDEu; corruptHier[1] = 0xADu;
        uint64_t corruptOff = 0ull;
        DAG_CHECK(arena.SuballocateAndUploadRaw(corruptHier.data(), corruptHier.size(), corruptOff),
                  "Failed uploading corrupt CDAG fixture");

        ArenaGeometryHandle corruptGeo = geoHandle;
        corruptGeo.HierarchyByteOffset = corruptOff;
        corruptGeo.HierarchyByteSize = corruptHier.size();

        // Register 1 default matte-checker GPUBindlessMaterialRecord
        GPUBindlessMaterialRecord matRec{};
        matRec.BaseColor = { 0.85f, 0.35f, 0.2f, 1.0f };
        matRec.SecondaryColor = { 0.25f, 0.65f, 0.85f, 1.0f };
        matRec.PBRParams = { 0.55f, 0.05f, 1.0f, 1.0f };
        matRec.UVAndCoat = { 4.0f, 4.0f, 0.0f, 0.0f };
        matRec.TextureIndices0 = {
            RHIBindlessRegistry::Get().GetFallbackWhiteIndex(),
            RHIBindlessRegistry::Get().GetFallbackFlatNormalIndex(),
            RHIBindlessRegistry::Get().GetFallbackHalfRoughnessIndex(),
            RHIBindlessRegistry::Get().GetFallbackBlackIndex()
        };
        matRec.TextureIndices1AndMeta = {
            RHIBindlessRegistry::Get().GetFallbackWhiteIndex(),
            RHIBindlessRegistry::Get().GetFallbackBlackIndex(),
            PackBindlessMaterialMeta(RHIBindlessRegistry::SamplerAniso16xIndex, 0u, kVisMaterialFlagBuiltInOpaque),
            1u
        };
        const auto matHandle = RHIBindlessRegistry::Get().RegisterMaterialRecord(matRec);
        DAG_CHECK(matHandle.IsValid() && RHIBindlessRegistry::Get().FlushMaterialHeap(),
                  "Failed registering/flushing bindless material for DAG tests");

        // Mirror exact arena bytes on CPU for EvaluateClusterDAGCutCPU oracle
        const uint64_t arenaBytesTotal = arena.GetBuffer()->GetSize();
        std::vector<uint8_t> cpuArenaMirror(static_cast<size_t>(arenaBytesTotal), 0u);
        {
            RHIBufferDesc rbDesc{};
            rbDesc.Size = arenaBytesTotal;
            rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
            RHIBuffer rb;
            RHICommandBuffer cmd;
            DAG_CHECK(rb.Init(rbDesc) && cmd.Init() && cmd.Begin(), "Mirror readback init failed");
            cmd.CopyBuffer(*rb.GetNative(), 0ull, *arena.GetBuffer()->GetNative(), 0ull, arenaBytesTotal);
            DAG_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Mirror readback submit failed");
            const void* ptr = rb.Map();
            DAG_CHECK(ptr != nullptr, "Mirror readback map failed");
            std::memcpy(cpuArenaMirror.data(), ptr, cpuArenaMirror.size());
            rb.Unmap();
        }

        // =====================================================================
        // Test 2: Exact CPU vs GPU Cut Selection Parity (HardwareCountBuffer & FixedCount)
        // =====================================================================
        auto runParitySuite = [&](RHIIndirectCountMode countMode) -> bool {
            GPUClusterDAGSelector selector;
            GPUClusterDAGSelectorDesc selDesc{};
            selDesc.MaxInstances = 16u;
            selDesc.MaxOutputClusters = 256u;
            selDesc.RequestedCountMode = countMode;
            selDesc.FrameSlotCount = 2u;
            DAG_CHECK(selector.Init(selDesc), "GPUClusterDAGSelector::Init failed: " + selector.GetDiagnostic());
            DAG_CHECK(selector.GetLayoutValidation().Valid &&
                      selector.GetLayoutValidation().RootDwords < MaxD3D12RootSignatureDwords,
                      "GPUClusterDAGSelector RootSignature validation failed");

            std::vector<GPUInstanceData> cpuInstances = {
                MakeTestInstance(10u, glm::mat4(1.0f), geoHandle, gridSrc.HalfExtent * -1.0f, gridSrc.HalfExtent),
                MakeTestInstance(20u, glm::translate(glm::mat4(1.0f), glm::vec3(15.0f, 0.0f, 0.0f)), corruptGeo,
                                 gridSrc.HalfExtent * -1.0f, gridSrc.HalfExtent)
            };
            RHIBuffer instBuf;
            DAG_CHECK(instBuf.Init(RHIBufferDesc::Structured(
                static_cast<uint32_t>(cpuInstances.size()), sizeof(GPUInstanceData), false, RHIMemoryLocation::HostUpload, "ParityInst"),
                cpuInstances.data()), "Parity instBuf init failed");

            const glm::mat4 proj = glm::perspectiveZO(glm::radians(60.0f), 1.0f, 0.1f, 500.0f);
            const float projScale = ComputeDAGProjectionScalePixels(proj, 512u);

            auto verifyCase = [&](const char* label,
                                  const glm::vec3& camPos,
                                  float errThreshPx,
                                  uint32_t maxSteps,
                                  uint32_t maxGlobalOut,
                                  std::span<const DAGInstanceInput> inputs,
                                  bool assertMixedLevels = false,
                                  uint32_t expectInvalidMin = 0u,
                                  uint32_t expectTravHitMin = 0u,
                                  uint32_t expectOutClampMin = 0u) -> bool {
                DAGCutConstants c{};
                c.CameraPosAndNear = glm::vec4(camPos, 0.1f);
                c.ProjectionParams = { projScale, errThreshPx, 512.0f, 1.0f };
                c.Budgets = { static_cast<uint32_t>(inputs.size()), maxGlobalOut, maxSteps, kClusterDAGMaxGPUNodesPerMesh };
                c.FlagsAndArena = { 0u, static_cast<uint32_t>(arenaBytesTotal), 1u, 0u };

                DAG_CHECK(selector.Prepare(c, inputs, *arena.GetBuffer(), instBuf),
                          std::string(label) + ": selector.Prepare failed: " + selector.GetDiagnostic());

                RenderGraph graph;
                DAG_CHECK(selector.DeclareSelectPass(graph, "ClusterDAGSelect", *arena.GetBuffer(), instBuf),
                          std::string(label) + ": DeclareSelectPass failed");
                DAG_CHECK(graph.Compile(true), std::string(label) + ": RenderGraph::Compile failed: " + graph.GetError());

                RHICommandBuffer cmd;
                DAG_CHECK(cmd.Init() && cmd.Begin(), std::string(label) + ": cmd Begin failed");
                DAG_CHECK(graph.BeginPass("ClusterDAGSelect", cmd), std::string(label) + ": BeginPass failed: " + graph.GetError());
                DAG_CHECK(selector.RecordSelect(cmd), std::string(label) + ": RecordSelect failed");
                graph.EndRecording();
                DAG_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), std::string(label) + ": cmd Submit/WaitIdle failed");
                selector.StampCompletion(device.GetLastSubmittedToken());

                DAGCutTelemetry gpuTel{};
                std::vector<GPUSelectedCluster> gpuClusters;
                std::vector<VisDrawRecord> gpuVisRecs;
                std::vector<nri::DrawIndexedDesc> gpuArgs;
                DAG_CHECK(selector.ReadbackSelection(gpuTel, gpuClusters, gpuVisRecs, gpuArgs),
                          std::string(label) + ": ReadbackSelection failed");

                const DAGCutCPUEvalResult cpu = EvaluateClusterDAGCutCPU(cpuArenaMirror, cpuInstances, inputs, c);
                DAG_CHECK(gpuTel == cpu.Telemetry,
                          std::string(label) + ": GPU Telemetry != CPU Oracle (gpuEmitted=" +
                          std::to_string(gpuTel.EmittedDrawCount) + " vs cpuEmitted=" +
                          std::to_string(cpu.Telemetry.EmittedDrawCount) + ")");
                DAG_CHECK(gpuTel.InvalidHierarchyFallbackCount >= expectInvalidMin,
                          std::string(label) + ": Expected invalid hierarchy fallback");
                DAG_CHECK(gpuTel.TraversalBoundHitCount >= expectTravHitMin,
                          std::string(label) + ": Expected traversal bound hit");
                DAG_CHECK(gpuTel.OutputBudgetClampedCount >= expectOutClampMin,
                          std::string(label) + ": Expected output budget clamp");

                // Sort by (InstanceIndex, ClusterIndex, BaseIndex) so concurrent multi-instance slots match cleanly
                auto sortKey = [](const GPUSelectedCluster& a, const GPUSelectedCluster& b) {
                    return std::tie(a.InstanceIndex, a.ClusterIndex, a.FirstIndex) <
                           std::tie(b.InstanceIndex, b.ClusterIndex, b.FirstIndex);
                };
                auto gC = gpuClusters;
                auto cC = cpu.SelectedClusters;
                std::sort(gC.begin(), gC.end(), sortKey);
                std::sort(cC.begin(), cC.end(), sortKey);
                DAG_CHECK(gC.size() == cC.size(), std::string(label) + ": cluster count mismatch");
                for (size_t i = 0u; i < gC.size(); ++i) {
                    DAG_CHECK(std::memcmp(&gC[i], &cC[i], sizeof(GPUSelectedCluster)) == 0,
                              std::string(label) + ": GPUSelectedCluster mismatch at " + std::to_string(i));
                }

                // Verify IndirectArgs baseInstance matches corresponding VisDrawRecord index cleanly
                for (size_t i = 0u; i < gpuArgs.size(); ++i) {
                    DAG_CHECK(gpuArgs[i].baseInstance == i &&
                              gpuArgs[i].indexNum == gpuClusters[i].IndexCount &&
                              gpuArgs[i].baseIndex == gpuClusters[i].FirstIndex &&
                              gpuArgs[i].baseVertex == gpuClusters[i].BaseVertex &&
                              gpuVisRecs[i].InstanceIndex == gpuClusters[i].InstanceIndex &&
                              gpuVisRecs[i].ClusterIndex == gpuClusters[i].ClusterIndex &&
                              gpuVisRecs[i].GeometryGeneration == gpuClusters[i].GeometryGeneration,
                              std::string(label) + ": IndirectArg/VisDrawRecord parity mismatch");
                }

                if (assertMixedLevels) {
                    bool hasL0 = false, hasHigher = false;
                    for (const auto& sc : gpuClusters) {
                        if (sc.ClusterIndex != kClusterDAGInvalidIndex && sc.ClusterIndex < cdag.Nodes.size()) {
                            const uint32_t lv = cdag.Nodes[sc.ClusterIndex].Level;
                            if (lv == 0u) hasL0 = true;
                            if (lv >= 1u) hasHigher = true;
                        }
                    }
                    DAG_CHECK(hasL0 && hasHigher, std::string(label) + ": Expected mixed-level DAG cut");
                }
                return true;
            };

            const DAGInstanceInput singleValid[1] = { { 0u, matHandle.Index, kVisMaterialFlagBuiltInOpaque, 1u, 0u, 0u, 0u, 0u } };
            const DAGInstanceInput validAndCorrupt[2] = {
                { 0u, matHandle.Index, kVisMaterialFlagBuiltInOpaque, 1u, 0u, 0u, 0u, 0u },
                { 1u, matHandle.Index, kVisMaterialFlagBuiltInOpaque, 100u, 0u, 0u, 0u, 0u }
            };
            const uint32_t rootCount = static_cast<uint32_t>(cdag.RootNodeIndices.size());

            // Compute a mid threshold that splits levels on camera distance (3, 10, 0) (corner closer than opposite corner!)
            float minGroupErr = 1e30f, maxGroupErr = 0.0f;
            for (const auto& g : cdag.Groups) {
                minGroupErr = std::min(minGroupErr, g.Error);
                maxGroupErr = std::max(maxGroupErr, g.Error);
            }
            // Pick camera slightly off-center (3.0, 9.0, 3.0) so near clusters refine to L0 and far stay coarser
            const glm::vec3 mixedCam(3.5f, 8.0f, 3.5f);
            std::vector<float> grpProjErrs;
            for (const auto& g : cdag.Groups) {
                if (g.ChildLevel == 0u) {
                    grpProjErrs.push_back(ComputeDAGProjectedErrorCPU(
                        glm::vec4(g.BoundsSphereCenter, g.BoundsSphereRadius), g.Error, cpuInstances[0],
                        DAGCutConstants{ glm::vec4(mixedCam, 0.1f), { projScale, 1.0f, 512.0f, 1.0f }, {}, {} }));
                }
            }
            std::sort(grpProjErrs.begin(), grpProjErrs.end());
            const float mixedThresh = grpProjErrs.size() >= 2u
                ? 0.5f * (grpProjErrs[0] + grpProjErrs.back())
                : 0.5f;

            DAG_CHECK(verifyCase("Near_L0", { 0.0f, 2.0f, 0.0f }, 0.01f, 512u, 256u, singleValid), "Near_L0 failed");
            DAG_CHECK(verifyCase("Mid_Mixed", mixedCam, mixedThresh, 512u, 256u, singleValid, true), "Mid_Mixed failed");
            DAG_CHECK(verifyCase("Far_Root", { 0.0f, 400.0f, 0.0f }, 5.0f, 512u, 256u, singleValid), "Far_Root failed");
            DAG_CHECK(verifyCase("TravBound", { 0.0f, 2.0f, 0.0f }, 0.01f, 1u, 256u, singleValid, false, 0u, 1u, 0u),
                      "TravBound failed");
            const DAGInstanceInput clampedInput[1] = {
                { 0u, matHandle.Index, kVisMaterialFlagBuiltInOpaque, 1u, 0u, rootCount + 1u, 0u, 0u }
            };
            DAG_CHECK(verifyCase("LocalCap", { 0.0f, 2.0f, 0.0f }, 0.01f, 512u, 256u, clampedInput, false, 0u, 0u, 1u),
                      "LocalCap failed");
            DAG_CHECK(verifyCase("CorruptAndGlobalCap", { 0.0f, 2.0f, 0.0f }, 0.01f, 512u, rootCount + 1u, validAndCorrupt, false, 1u, 0u, 1u),
                      "CorruptAndGlobalCap failed");

            selector.Shutdown();
            return true;
        };

        if (device.GetCapabilities().SupportsDrawIndirectCount) {
            DAG_CHECK(runParitySuite(RHIIndirectCountMode::HardwareCountBuffer), "HardwareCountBuffer parity suite failed");
        }
        DAG_CHECK(runParitySuite(RHIIndirectCountMode::FixedCount), "FixedCount parity suite failed");

        // =====================================================================
        // Test 3 & Test 4: Zero-Readback Indirect Visibility Raster + Moving-Camera Coverage
        //                  + C23-15.3 Temporal History Validity on Actual DAG Cut Change
        // =====================================================================
        {
            constexpr uint32_t kW = 128u;
            constexpr uint32_t kH = 128u;

            RHITexture visTex, depthTex, hdrTex, recNormal, recMat, recMotVal, corrTex[2];
            RHITextureDesc visD = RHITextureDesc::RenderTarget2D(kW, kH, kVisBufferFormat, "DAGVis");
            visD.Usage = RHITextureUsage::ColorAttachment | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
            RHITextureDesc depthD = RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "DAGDepth");
            depthD.Usage = RHITextureUsage::DepthStencil | RHITextureUsage::ShaderResource;
            RHITextureDesc hdrD = RHITextureDesc::StorageTexture2D(kW, kH, RHITextureFormat::RGBA16_FLOAT, "DAGHDR");
            hdrD.Usage = RHITextureUsage::Storage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
            RHITextureDesc recD = RHITextureDesc::StorageTexture2D(kW, kH, RHITextureFormat::RGBA16_FLOAT, "DAGRec");
            recD.Usage = RHITextureUsage::Storage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
            RHITextureDesc corD = RHITextureDesc::StorageTexture2D(kW, kH, RHITextureFormat::R32_UINT, "DAGCorr");
            corD.Usage = RHITextureUsage::Storage | RHITextureUsage::ShaderResource;
            DAG_CHECK(visTex.Init(visD) && depthTex.Init(depthD) && hdrTex.Init(hdrD) &&
                      recNormal.Init(recD) && recMat.Init(recD) && recMotVal.Init(recD) &&
                      corrTex[0].Init(corD) && corrTex[1].Init(corD),
                      "Failed creating raster/resolve targets");

            GPUClusterDAGSelector selector;
            DAG_CHECK(selector.Init({ 16u, 256u, RHIIndirectCountMode::Auto, 3u, "DAGTestSel" }),
                      "Selector init failed");
            VisibilityBufferPass visPass;
            DAG_CHECK(visPass.Init({ 3u, 256u, "DAGTestVisPass" }), "VisPass init failed");

            RHIBuffer sceneCB;
            RHIMultiLightBuffer lightBuf;
            DAG_CHECK(sceneCB.Init(RHIBufferDesc::Constant(sizeof(RHISceneConstants), RHIMemoryLocation::HostUpload, "DAGSceneCB")) &&
                      lightBuf.Init(device), "DAG scene/light CB init failed");
            RHIMultiLightBufferData ld{};
            ld.SunLight.DirectionAndIlluminance = { 0.0f, -1.0f, 0.0f, 80000.0f };
            ld.SunLight.ColorAndAmbient = { 1.0f, 0.98f, 0.95f, 0.25f };
            ld.SunLight.AmbientColor = { 0.25f, 0.25f, 0.30f, 0.1f };
            ld.LightCounts = { 0u, 0u, 1u, 0u };
            ld.CameraPosAndExposure = { 0.0f, 10.0f, 0.0f, 1.0f };
            ld.ReservedHeader[0] = { 1.0f, 0.35f, 0.0f, 0.0f };
            DAG_CHECK(lightBuf.Update(ld), "DAG light update failed");

            const glm::mat4 worldA = glm::translate(glm::mat4(1.0f), glm::vec3(-6.0f, 0.0f, 0.0f));
            const glm::mat4 worldB = glm::translate(glm::mat4(1.0f), glm::vec3( 6.0f, 0.0f, 0.0f));
            std::vector<GPUInstanceData> instances = {
                MakeTestInstance(101u, worldA, geoHandle, gridSrc.HalfExtent * -1.0f, gridSrc.HalfExtent),
                MakeTestInstance(102u, worldB, geoHandle, gridSrc.HalfExtent * -1.0f, gridSrc.HalfExtent)
            };
            RHIBuffer instBuf;
            DAG_CHECK(instBuf.Init(RHIBufferDesc::Structured(
                2u, sizeof(GPUInstanceData), false, RHIMemoryLocation::HostUpload, "DAGSceneInst"), instances.data()),
                "Scene instances buffer init failed");

            // Test 3: Single center instance swept from far root -> mid mixed -> close L0 (ZERO readback before raster!)
            const DAGInstanceInput singleInput[1] = {
                { 0u, matHandle.Index, kVisMaterialFlagBuiltInOpaque, 1u, 0u, 0u, 0u, 0u }
            };
            const glm::mat4 proj = glm::perspectiveZO(glm::radians(55.0f), 1.0f, 0.1f, 300.0f);
            const float projScale = ComputeDAGProjectionScalePixels(proj, kH);

            // Compute threshold giving mixed level at intermediate camera
            float midErrThresh = 0.05f;
            {
                std::vector<float> errs;
                for (const auto& g : cdag.Groups) {
                    if (g.ChildLevel == 0u) {
                        errs.push_back(ComputeDAGProjectedErrorCPU(
                            glm::vec4(g.BoundsSphereCenter, g.BoundsSphereRadius), g.Error, instances[0],
                            DAGCutConstants{ glm::vec4(-6.0f + 2.5f, 7.0f, 2.5f, 0.1f), { projScale, 1.0f, float(kH), 1.0f }, {}, {} }));
                    }
                }
                std::sort(errs.begin(), errs.end());
                if (errs.size() >= 2u) midErrThresh = 0.5f * (errs[0] + errs.back());
            }

            const std::array<glm::vec3, 3> sweepCamPos = {
                glm::vec3(-6.0f, 16.0f, 0.0f),
                glm::vec3(-6.0f + 2.5f, 7.0f, 2.5f),
                glm::vec3(-6.0f, 4.0f, 0.0f)
            };
            std::vector<glm::vec4> hdrMidFrame;
            std::vector<glm::vec4> hdrRefClose;
            for (size_t f = 0u; f < sweepCamPos.size(); ++f) {
                const glm::vec3 eye = sweepCamPos[f];
                const glm::mat4 view = glm::lookAt(eye, glm::vec3(-6.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
                const glm::mat4 vp = proj * view;

                DAGCutConstants cutC{};
                cutC.CameraPosAndNear = glm::vec4(eye, 0.1f);
                cutC.ProjectionParams = { projScale, midErrThresh, float(kH), 1.0f };
                cutC.Budgets = { 1u, 256u, 512u, kClusterDAGMaxGPUNodesPerMesh };
                cutC.FlagsAndArena = { 0u, static_cast<uint32_t>(arenaBytesTotal), static_cast<uint32_t>(f + 1u), 0u };
                DAG_CHECK(selector.Prepare(cutC, singleInput, *arena.GetBuffer(), instBuf), "Sweep Prepare failed");

                const auto* gpuDrawRecs = selector.GetVisDrawRecordsBuffer();
                DAG_CHECK(visPass.PrepareIndirectDrawData(vp, eye, &instBuf, gpuDrawRecs), "PrepareIndirectDrawData failed");

                VisResolveDispatchInputs rIn{};
                rIn.ResolveConstants.ViewProjection = vp;
                rIn.ResolveConstants.PrevViewProjection = vp;
                rIn.ResolveConstants.Projection = proj;
                rIn.ResolveConstants.CameraPosAndHDR = glm::vec4(eye, 1.0f);
                rIn.ResolveConstants.ViewportParams = { float(kW), float(kH), 1.0f / float(kW), 1.0f / float(kH) };
                rIn.ResolveConstants.ConfigParams = { selector.GetMaxOutputClusters(), kVisResolveFlagWriteReceiverOutputs, static_cast<uint32_t>(f + 1u), 1u };
                rIn.VisBuffer = &visTex;
                rIn.SceneDepth = &depthTex;
                rIn.GeometryArena = arena.GetBuffer();
                rIn.Instances = &instBuf;
                rIn.DrawRecords = gpuDrawRecs;
                rIn.OutHDRColor = &hdrTex;
                rIn.OutReceiverNormal = &recNormal;
                rIn.OutReceiverMaterial = &recMat;
                rIn.OutReceiverMotionValidity = &recMotVal;
                rIn.OutCorrespondenceID = &corrTex[0];
                rIn.SceneCBV = sceneCB.GetCBV();
                rIn.MultiLightCBV = lightBuf.GetCBV();
                RHISceneConstants sc{};
                sc.ViewProjection = vp;
                sc.View = view;
                sc.Projection = proj;
                sc.CameraPosition = glm::vec4(eye, 1.0f);
                sc.AmbientLight = { 0.25f, 0.25f, 0.30f, 1.0f };
                sc.SunDirection = { 0.0f, -1.0f, 0.0f, 2.0f };
                sc.SunColor = { 1.0f, 0.98f, 0.95f, 1.0f };
                DAG_CHECK(sceneCB.UpdateData(&sc, sizeof(RHISceneConstants)), "Sweep sceneCB update failed");
                rIn.SceneCBV = sceneCB.GetCBV();
                rIn.MultiLightCBV = lightBuf.GetCBV();

                RenderGraph graph;
                DAG_CHECK(selector.DeclareSelectPass(graph, "ClusterDAGSelect", *arena.GetBuffer(), instBuf), "DeclareSelectPass failed");
                DAG_CHECK(visPass.DeclareIndirectRasterPass(graph, "VisBufferRaster", visTex, depthTex,
                                                              *arena.GetBuffer(), instBuf, *gpuDrawRecs,
                                                              selector.GetIndirectBatch(), selector.GetActiveSlotIndex(), true),
                          "DeclareIndirectRasterPass failed");
                DAG_CHECK(visPass.DeclareResolvePass(graph, "VisBufferResolve", rIn), "DeclareResolvePass failed");
                DAG_CHECK(graph.Compile(true), "Sweep graph compile failed: " + graph.GetError());

                RHICommandBuffer cmd;
                DAG_CHECK(cmd.Init() && cmd.Begin(), "Sweep cmd begin failed");
                DAG_CHECK(graph.BeginPass("ClusterDAGSelect", cmd) && selector.RecordSelect(cmd), "Sweep ClusterDAGSelect failed");
                DAG_CHECK(graph.BeginPass("VisBufferRaster", cmd), "Sweep VisBufferRaster BeginPass failed: " + graph.GetError());
                {
                    nri::AttachmentDesc visCol{};
                    visCol.descriptor = visTex.GetRTV();
                    visCol.loadOp = nri::LoadOp::CLEAR;
                    visCol.storeOp = nri::StoreOp::STORE;
                    visCol.clearValue.color.ui = { 0u, 0u, 0u, 0u };
                    nri::AttachmentDesc visDep{};
                    visDep.descriptor = depthTex.GetDSV();
                    visDep.loadOp = nri::LoadOp::CLEAR;
                    visDep.storeOp = nri::StoreOp::STORE;
                    visDep.clearValue.depthStencil.depth = 1.0f;
                    nri::RenderingDesc visRD{};
                    visRD.colors = &visCol;
                    visRD.colorNum = 1u;
                    visRD.depth = visDep;
                    cmd.BeginRendering(visRD);
                    DAG_CHECK(arena.BindVertexAndIndexBuffers(cmd) &&
                              visPass.RecordIndirectRaster(cmd, nri::Format::D32_SFLOAT,
                                                           selector.GetIndirectBatch(), selector.GetActiveSlotIndex(),
                                                           kW, kH, CullMode::Back, false),
                              "Sweep RecordIndirectRaster failed");
                    cmd.EndRendering();
                }
                DAG_CHECK(graph.BeginPass("VisBufferResolve", cmd) &&
                          visPass.RecordResolve(cmd, rIn, RHIBindlessRegistry::Get()),
                          "Sweep VisBufferResolve failed: " + graph.GetError());
                graph.EndRecording();
                DAG_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Sweep submit failed");
                selector.StampCompletion(device.GetLastSubmittedToken());
                visPass.StampCompletion(device.GetLastSubmittedToken());

                const auto visPixels = ReadbackRG32UInt(visTex, RHIResourceLayout::ShaderResource);
                DAG_CHECK(visPixels.size() == kW * kH, "VisBuffer readback size mismatch");
                // Center 32x32 ROI sits solidly inside the grid mesh footprint at all 3 distances -> 100% coverage (0 cracks!)
                uint32_t centerHits = 0u;
                for (uint32_t y = kH / 2u - 16u; y < kH / 2u + 16u; ++y) {
                    for (uint32_t x = kW / 2u - 16u; x < kW / 2u + 16u; ++x) {
                        if (visPixels[y * kW + x].x != kVisBufferClearDrawID) ++centerHits;
                    }
                }
                DAG_CHECK(centerHits == 32u * 32u,
                          "Crack/hole detected in indirect DAG VisBuffer center coverage at frame " +
                          std::to_string(f) + " (" + std::to_string(centerHits) + "/1024)");
                if (f == 1u) {
                    hdrMidFrame = ReadbackRGBA16F(hdrTex, RHIResourceLayout::ShaderResourceStorage);
                }
            }

            // Render same Frame-1 mid view via discrete LOD reference and verify bounded HDR parity
            {
                const glm::vec3 eye = sweepCamPos[1];
                const glm::mat4 view = glm::lookAt(eye, glm::vec3(-6.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
                const glm::mat4 vp = proj * view;
                const DAGInstanceInput discreteInput[1] = {
                    { 0u, matHandle.Index, kVisMaterialFlagBuiltInOpaque, 1u, 1u /*ForceDiscreteLOD*/, 0u, 0u, 0u }
                };
                DAGCutConstants cutC{};
                cutC.CameraPosAndNear = glm::vec4(eye, 0.1f);
                cutC.ProjectionParams = { projScale, midErrThresh, float(kH), 1.0f };
                cutC.Budgets = { 1u, 256u, 512u, kClusterDAGMaxGPUNodesPerMesh };
                cutC.FlagsAndArena = { 0u, static_cast<uint32_t>(arenaBytesTotal), 99u, 0u };
                DAG_CHECK(selector.Prepare(cutC, discreteInput, *arena.GetBuffer(), instBuf), "Discrete ref Prepare failed");
                const auto* gpuDrawRecs = selector.GetVisDrawRecordsBuffer();
                DAG_CHECK(visPass.PrepareIndirectDrawData(vp, eye, &instBuf, gpuDrawRecs), "Discrete PrepareIndirect failed");

                VisResolveDispatchInputs rIn{};
                rIn.ResolveConstants.ViewProjection = vp;
                rIn.ResolveConstants.PrevViewProjection = vp;
                rIn.ResolveConstants.Projection = proj;
                rIn.ResolveConstants.CameraPosAndHDR = glm::vec4(eye, 1.0f);
                rIn.ResolveConstants.ViewportParams = { float(kW), float(kH), 1.0f / float(kW), 1.0f / float(kH) };
                rIn.ResolveConstants.ConfigParams = { selector.GetMaxOutputClusters(), kVisResolveFlagWriteReceiverOutputs, 99u, 1u };
                rIn.VisBuffer = &visTex;
                rIn.SceneDepth = &depthTex;
                rIn.GeometryArena = arena.GetBuffer();
                rIn.Instances = &instBuf;
                rIn.DrawRecords = gpuDrawRecs;
                rIn.OutHDRColor = &hdrTex;
                rIn.OutReceiverNormal = &recNormal;
                rIn.OutReceiverMaterial = &recMat;
                rIn.OutReceiverMotionValidity = &recMotVal;
                rIn.OutCorrespondenceID = &corrTex[0];
                rIn.SceneCBV = sceneCB.GetCBV();
                rIn.MultiLightCBV = lightBuf.GetCBV();
                RHISceneConstants sc{};
                sc.ViewProjection = vp;
                sc.View = view;
                sc.Projection = proj;
                sc.CameraPosition = glm::vec4(eye, 1.0f);
                sc.AmbientLight = { 0.25f, 0.25f, 0.30f, 1.0f };
                sc.SunDirection = { 0.0f, -1.0f, 0.0f, 2.0f };
                sc.SunColor = { 1.0f, 0.98f, 0.95f, 1.0f };
                DAG_CHECK(sceneCB.UpdateData(&sc, sizeof(RHISceneConstants)), "Sweep sceneCB update failed");
                rIn.SceneCBV = sceneCB.GetCBV();
                rIn.MultiLightCBV = lightBuf.GetCBV();

                RenderGraph graph;
                DAG_CHECK(selector.DeclareSelectPass(graph, "ClusterDAGSelect", *arena.GetBuffer(), instBuf) &&
                          visPass.DeclareIndirectRasterPass(graph, "VisBufferRaster", visTex, depthTex,
                                                            *arena.GetBuffer(), instBuf, *gpuDrawRecs,
                                                            selector.GetIndirectBatch(), selector.GetActiveSlotIndex(), true) &&
                          visPass.DeclareResolvePass(graph, "VisBufferResolve", rIn) &&
                          graph.Compile(true), "Discrete ref graph failed");

                RHICommandBuffer cmd;
                DAG_CHECK(cmd.Init() && cmd.Begin(), "Discrete cmd begin failed");
                DAG_CHECK(graph.BeginPass("ClusterDAGSelect", cmd) && selector.RecordSelect(cmd), "Discrete Select failed");
                DAG_CHECK(graph.BeginPass("VisBufferRaster", cmd), "Discrete Raster BeginPass failed");
                {
                    nri::AttachmentDesc visCol{};
                    visCol.descriptor = visTex.GetRTV();
                    visCol.loadOp = nri::LoadOp::CLEAR;
                    visCol.storeOp = nri::StoreOp::STORE;
                    visCol.clearValue.color.ui = { 0u, 0u, 0u, 0u };
                    nri::AttachmentDesc visDep{};
                    visDep.descriptor = depthTex.GetDSV();
                    visDep.loadOp = nri::LoadOp::CLEAR;
                    visDep.storeOp = nri::StoreOp::STORE;
                    visDep.clearValue.depthStencil.depth = 1.0f;
                    nri::RenderingDesc visRD{};
                    visRD.colors = &visCol;
                    visRD.colorNum = 1u;
                    visRD.depth = visDep;
                    cmd.BeginRendering(visRD);
                    DAG_CHECK(arena.BindVertexAndIndexBuffers(cmd) &&
                              visPass.RecordIndirectRaster(cmd, nri::Format::D32_SFLOAT,
                                                           selector.GetIndirectBatch(), selector.GetActiveSlotIndex(),
                                                           kW, kH, CullMode::Back, false),
                              "Discrete RecordIndirectRaster failed");
                    cmd.EndRendering();
                }
                DAG_CHECK(graph.BeginPass("VisBufferResolve", cmd) &&
                          visPass.RecordResolve(cmd, rIn, RHIBindlessRegistry::Get()),
                          "Discrete Resolve failed");
                graph.EndRecording();
                DAG_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Discrete submit failed");
                selector.StampCompletion(device.GetLastSubmittedToken());
                visPass.StampCompletion(device.GetLastSubmittedToken());
                hdrRefClose = ReadbackRGBA16F(hdrTex, RHIResourceLayout::ShaderResourceStorage);

                double sumDiff = 0.0;
                double sumLuma = 0.0;
                uint32_t countPx = 0u;
                for (uint32_t y = kH / 2u - 16u; y < kH / 2u + 16u; ++y) {
                    for (uint32_t x = kW / 2u - 16u; x < kW / 2u + 16u; ++x) {
                        const auto& a = hdrMidFrame[y * kW + x];
                        const auto& b = hdrRefClose[y * kW + x];
                        sumDiff += (std::abs(a.r - b.r) + std::abs(a.g - b.g) + std::abs(a.b - b.b)) / 3.0;
                        sumLuma += (a.r + a.g + a.b) / 3.0;
                        ++countPx;
                    }
                }
                const double meanDiff = countPx > 0u ? (sumDiff / countPx) : 1.0;
                const double meanLuma = countPx > 0u ? (sumLuma / countPx) : 0.0;
                DAG_CHECK(meanLuma > 0.02, "Expected non-zero lit HDR resolve output, got meanLuma=" + std::to_string(meanLuma));
                DAG_CHECK(meanDiff < 0.08, "HDR difference between DAG mixed cut and discrete ref exceeded tolerance: " + std::to_string(meanDiff));
            }

            // =====================================================================
            // Test 4: C23-15.3 Per-sample temporal history validity on actual DAG cut transition
            //         Instance A (left, MaxLocal=256) refines Root -> L0 between Frame 0 and Frame 1;
            //         Instance B (right, MaxLocal=rootCount) stays at exact same Root cut!
            // =====================================================================
            const uint32_t rootCount = static_cast<uint32_t>(cdag.RootNodeIndices.size());
            const DAGInstanceInput twoInstInputs[2] = {
                { 0u, matHandle.Index, kVisMaterialFlagBuiltInOpaque, 1u,   0u, 0u /*unbounded -> refines!*/, 0u, 0u },
                { 1u, matHandle.Index, kVisMaterialFlagBuiltInOpaque, 500u, 0u, rootCount /*stays at root*/,   0u, 0u }
            };
            const glm::mat4 wideProj = glm::perspectiveZO(glm::radians(65.0f), 1.0f, 0.1f, 300.0f);
            const float wideProjScale = ComputeDAGProjectionScalePixels(wideProj, kH);

            // Frame 0: far enough that BOTH A and B are at root cut!
            const glm::vec3 cam0(0.0f, 34.0f, 0.0f);
            const glm::mat4 view0 = glm::lookAt(cam0, glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
            const glm::mat4 vp0 = wideProj * view0;

            // Frame 1: closer so Instance A transitions Root -> Finer DAG cut while Instance B remains Root!
            const glm::vec3 cam1(0.0f, 20.0f, 0.0f);
            const glm::mat4 view1 = glm::lookAt(cam1, glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
            const glm::mat4 vp1 = wideProj * view1;

            float transitionThresh = 1.0f;
            {
                float maxTopErr0 = 0.0f;
                float minTopErr1 = 1e30f;
                for (const auto& g : cdag.Groups) {
                    const float e0 = ComputeDAGProjectedErrorCPU(
                        glm::vec4(g.BoundsSphereCenter, g.BoundsSphereRadius), g.Error, instances[0],
                        DAGCutConstants{ glm::vec4(cam0, 0.1f), { wideProjScale, 1.0f, float(kH), 1.0f }, {}, {} });
                    const float e1 = ComputeDAGProjectedErrorCPU(
                        glm::vec4(g.BoundsSphereCenter, g.BoundsSphereRadius), g.Error, instances[0],
                        DAGCutConstants{ glm::vec4(cam1, 0.1f), { wideProjScale, 1.0f, float(kH), 1.0f }, {}, {} });
                    if (g.ChildLevel + 2u == cdag.LevelCount) {
                        maxTopErr0 = std::max(maxTopErr0, e0);
                        minTopErr1 = std::min(minTopErr1, e1);
                    }
                }
                transitionThresh = (minTopErr1 > maxTopErr0) ? (0.5f * (maxTopErr0 + minTopErr1)) : (0.5f * (maxTopErr0 + maxTopErr0 * 1.6f));
            }

            auto runTemporalFrame = [&](uint32_t fIdx,
                                        const glm::vec3& eye,
                                        const glm::mat4& currVP,
                                        const glm::mat4& prevVP,
                                        bool hasPrev) -> bool {
                const uint32_t currCorrSlot = fIdx & 1u;
                const uint32_t prevCorrSlot = currCorrSlot ^ 1u;

                DAGCutConstants cutC{};
                cutC.CameraPosAndNear = glm::vec4(eye, 0.1f);
                cutC.ProjectionParams = { wideProjScale, transitionThresh, float(kH), 1.0f };
                cutC.Budgets = { 2u, 256u, 512u, kClusterDAGMaxGPUNodesPerMesh };
                cutC.FlagsAndArena = { 0u, static_cast<uint32_t>(arenaBytesTotal), fIdx + 10u, 0u };
                DAG_CHECK(selector.Prepare(cutC, twoInstInputs, *arena.GetBuffer(), instBuf), "Temporal Prepare failed");
                const auto* gpuDrawRecs = selector.GetVisDrawRecordsBuffer();
                DAG_CHECK(visPass.PrepareIndirectDrawData(currVP, eye, &instBuf, gpuDrawRecs), "Temporal PrepareIndirect failed");

                VisResolveDispatchInputs rIn{};
                rIn.ResolveConstants.ViewProjection = currVP;
                rIn.ResolveConstants.PrevViewProjection = prevVP;
                rIn.ResolveConstants.Projection = wideProj;
                rIn.ResolveConstants.CameraPosAndHDR = glm::vec4(eye, 1.0f);
                rIn.ResolveConstants.ViewportParams = { float(kW), float(kH), 1.0f / float(kW), 1.0f / float(kH) };
                rIn.ResolveConstants.ConfigParams = {
                    selector.GetMaxOutputClusters(),
                    kVisResolveFlagWriteReceiverOutputs | (hasPrev ? kVisResolveFlagHasPrevCorrespondence : 0u),
                    fIdx + 10u,
                    1u
                };
                rIn.VisBuffer = &visTex;
                rIn.SceneDepth = &depthTex;
                rIn.PrevCorrespondence = hasPrev ? &corrTex[prevCorrSlot] : nullptr;
                rIn.GeometryArena = arena.GetBuffer();
                rIn.Instances = &instBuf;
                rIn.DrawRecords = gpuDrawRecs;
                rIn.OutHDRColor = &hdrTex;
                rIn.OutReceiverNormal = &recNormal;
                rIn.OutReceiverMaterial = &recMat;
                rIn.OutReceiverMotionValidity = &recMotVal;
                rIn.OutCorrespondenceID = &corrTex[currCorrSlot];

                RenderGraph graph;
                DAG_CHECK(selector.DeclareSelectPass(graph, "ClusterDAGSelect", *arena.GetBuffer(), instBuf) &&
                          visPass.DeclareIndirectRasterPass(graph, "VisBufferRaster", visTex, depthTex,
                                                            *arena.GetBuffer(), instBuf, *gpuDrawRecs,
                                                            selector.GetIndirectBatch(), selector.GetActiveSlotIndex(), true) &&
                          visPass.DeclareResolvePass(graph, "VisBufferResolve", rIn) &&
                          graph.Compile(true), "Temporal graph compile failed");

                RHICommandBuffer cmd;
                DAG_CHECK(cmd.Init() && cmd.Begin(), "Temporal cmd begin failed");
                DAG_CHECK(graph.BeginPass("ClusterDAGSelect", cmd) && selector.RecordSelect(cmd), "Temporal Select failed");
                DAG_CHECK(graph.BeginPass("VisBufferRaster", cmd), "Temporal Raster BeginPass failed");
                {
                    nri::AttachmentDesc visCol{};
                    visCol.descriptor = visTex.GetRTV();
                    visCol.loadOp = nri::LoadOp::CLEAR;
                    visCol.storeOp = nri::StoreOp::STORE;
                    visCol.clearValue.color.ui = { 0u, 0u, 0u, 0u };
                    nri::AttachmentDesc visDep{};
                    visDep.descriptor = depthTex.GetDSV();
                    visDep.loadOp = nri::LoadOp::CLEAR;
                    visDep.storeOp = nri::StoreOp::STORE;
                    visDep.clearValue.depthStencil.depth = 1.0f;
                    nri::RenderingDesc visRD{};
                    visRD.colors = &visCol;
                    visRD.colorNum = 1u;
                    visRD.depth = visDep;
                    cmd.BeginRendering(visRD);
                    DAG_CHECK(arena.BindVertexAndIndexBuffers(cmd) &&
                              visPass.RecordIndirectRaster(cmd, nri::Format::D32_SFLOAT,
                                                           selector.GetIndirectBatch(), selector.GetActiveSlotIndex(),
                                                           kW, kH, CullMode::Back, false),
                              "Temporal RecordIndirectRaster failed");
                    cmd.EndRendering();
                }
                DAG_CHECK(graph.BeginPass("VisBufferResolve", cmd) &&
                          visPass.RecordResolve(cmd, rIn, RHIBindlessRegistry::Get()),
                          "Temporal Resolve failed");
                graph.EndRecording();
                DAG_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Temporal submit failed");
                selector.StampCompletion(device.GetLastSubmittedToken());
                visPass.StampCompletion(device.GetLastSubmittedToken());
                return true;
            };

            DAG_CHECK(runTemporalFrame(0u, cam0, vp0, vp0, false), "Temporal frame 0 failed");
            std::vector<GPUSelectedCluster> f0Clusters;
            std::vector<VisDrawRecord> f0Recs;
            std::vector<nri::DrawIndexedDesc> f0Args;
            DAGCutTelemetry f0Tel{};
            DAG_CHECK(selector.ReadbackSelection(f0Tel, f0Clusters, f0Recs, f0Args), "Temporal frame 0 readback failed");

            DAG_CHECK(runTemporalFrame(1u, cam1, vp1, vp0, true), "Temporal frame 1 failed");
            std::vector<GPUSelectedCluster> f1Clusters;
            std::vector<VisDrawRecord> f1Recs;
            std::vector<nri::DrawIndexedDesc> f1Args;
            DAGCutTelemetry f1Tel{};
            DAG_CHECK(selector.ReadbackSelection(f1Tel, f1Clusters, f1Recs, f1Args), "Temporal frame 1 readback failed");

            // Assert Instance 0 changed GeometryGeneration across cut change and Instance 1 kept identical GeometryGeneration!
            std::set<uint32_t> gensA0, gensA1, gensB0, gensB1;
            for (const auto& sc : f0Clusters) (sc.InstanceIndex == 0u ? gensA0 : gensB0).insert(sc.GeometryGeneration);
            for (const auto& sc : f1Clusters) (sc.InstanceIndex == 0u ? gensA1 : gensB1).insert(sc.GeometryGeneration);
            DAG_CHECK(!gensA0.empty() && !gensA1.empty() && gensA0 != gensA1,
                      "Instance A did not undergo an actual DAG cut transition between Frame 0 and Frame 1");
            DAG_CHECK(!gensB0.empty() && gensB0 == gensB1,
                      "Instance B unexpectedly changed DAG cut between Frame 0 and Frame 1");

            const auto visPx = ReadbackRG32UInt(visTex, RHIResourceLayout::ShaderResource);
            const auto motValPx = ReadbackRGBA16F(recMotVal, RHIResourceLayout::ShaderResourceStorage);
            DAG_CHECK(visPx.size() == kW * kH && motValPx.size() == kW * kH, "Temporal readback mismatch");

            uint32_t countA = 0u, validZeroA = 0u;
            uint32_t countB = 0u, validOneB = 0u;
            for (size_t i = 0u; i < visPx.size(); ++i) {
                if (visPx[i].x == kVisBufferClearDrawID) continue;
                const uint32_t drawIdx = visPx[i].x - 1u;
                if (drawIdx >= f1Recs.size()) continue;
                const uint32_t instIdx = f1Recs[drawIdx].InstanceIndex;
                const float validity = motValPx[i].z;
                if (instIdx == 0u) {
                    ++countA;
                    if (validity < 0.05f) ++validZeroA;
                } else if (instIdx == 1u) {
                    ++countB;
                    if (validity > 0.95f) ++validOneB;
                }
            }
            DAG_CHECK(countA > 100u && countB > 100u,
                      "Insufficient covered pixels on side-by-side instances (A=" +
                      std::to_string(countA) + ", B=" + std::to_string(countB) + ")");
            DAG_CHECK(validZeroA == countA,
                      "Instance A DAG cut change failed to suppress temporal history at affected pixels (" +
                      std::to_string(validZeroA) + "/" + std::to_string(countA) + ")");
            DAG_CHECK(validOneB * 100u >= countB * 95u,
                      "Instance B unchanged DAG cut failed to preserve temporal history at unaffected pixels (" +
                      std::to_string(validOneB) + "/" + std::to_string(countB) + ")");

            visPass.Shutdown();
            selector.Shutdown();
        }

        const uint32_t finalErrCount = GetRHIValidationErrorCount();
        DAG_CHECK(finalErrCount == initialErrCount,
                  "RHI validation errors detected during ClusterDAG GPU suite: " +
                  std::to_string(finalErrCount - initialErrCount));

        arena.Shutdown();
        std::cout << "[ClusterDAG] GPU tests PASSED on backend "
                  << (backend == RHIType::Direct3D12 ? "dx12" : "vulkan")
                  << " (RHI validation errors: " << (finalErrCount - initialErrCount) << ")\n";
        return true;
    }
} // namespace

int main(int argc, char** argv) {
    const std::string mode = (argc > 1) ? argv[1] : "cpu";
    if (mode == "cpu") {
        return RunCPUTests() ? 0 : 1;
    }
    if (mode == "dx12") {
        return RunGPUTests(RHI::RHIType::Direct3D12) ? 0 : 1;
    }
    if (mode == "vulkan") {
        return RunGPUTests(RHI::RHIType::Vulkan) ? 0 : 1;
    }
    std::cerr << "Unknown mode '" << mode << "'. Expected cpu, dx12, or vulkan.\n";
    return 1;
}
