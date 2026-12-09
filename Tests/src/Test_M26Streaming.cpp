#include <Kite/AssetSerializer.hpp>
#include <Kite/Compression.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/DerivedCacheStore.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/FixedSlotPagePool.hpp>
#include <Kite/GeometryCooker.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Package.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/VirtualGeometryPage.hpp>
#include <Kite/VirtualGeometryStreamer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numeric>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace {

    using namespace Kite;

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
            return false;
        }
        return true;
    }

    struct ScopedMountAndJobGuard {
        bool ShutdownJobs = false;
        ~ScopedMountAndJobGuard() {
            FileSystem::SetStrictPackageMode(false);
            FileSystem::UnmountPackage();
            if (ShutdownJobs && JobSystem::IsInitialized()) {
                JobSystem::Shutdown();
            }
        }
    };

    KiteMeshSource MakeDenseWaveGridMesh(uint32_t gridN) {
        KiteMeshSource src{};
        src.Name = "M26StreamingWaveGrid_" + std::to_string(gridN);
        const uint32_t stride = gridN + 1u;
        const size_t vCount = static_cast<size_t>(stride) * stride;
        src.Vertices.resize(vCount);
        src.Normals.resize(vCount);
        src.UVs.resize(vCount);

        constexpr float kExtent = 12.0f;
        for (uint32_t z = 0u; z <= gridN; ++z) {
            const float v = static_cast<float>(z) / static_cast<float>(gridN);
            const float wz = (v - 0.5f) * kExtent;
            for (uint32_t x = 0u; x <= gridN; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(gridN);
                const float wx = (u - 0.5f) * kExtent;
                const float wy = 0.55f * std::sin(wx * 1.15f) * std::cos(wz * 1.05f);
                const float dYdx = 0.55f * 1.15f * std::cos(wx * 1.15f) * std::cos(wz * 1.05f);
                const float dYdz = -0.55f * 1.05f * std::sin(wx * 1.15f) * std::sin(wz * 1.05f);
                const glm::vec3 n = glm::normalize(glm::vec3(-dYdx, 1.0f, -dYdz));

                const size_t idx = static_cast<size_t>(z) * stride + x;
                src.Vertices[idx] = glm::vec3(wx, wy, wz);
                src.Normals[idx] = n;
                src.UVs[idx] = glm::vec2(u * 6.0f, v * 6.0f);
            }
        }

        src.Indices.reserve(static_cast<size_t>(gridN) * gridN * 6ull);
        for (uint32_t z = 0u; z < gridN; ++z) {
            for (uint32_t x = 0u; x < gridN; ++x) {
                const uint32_t i00 = z * stride + x;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + stride;
                const uint32_t i11 = i01 + 1u;
                src.Indices.push_back(i00);
                src.Indices.push_back(i01);
                src.Indices.push_back(i10);
                src.Indices.push_back(i10);
                src.Indices.push_back(i01);
                src.Indices.push_back(i11);
            }
        }
        return src;
    }

    KiteMeshSource MakeCubeMesh() {
        KiteMeshSource src{};
        src.Name = "M26SmallCube";
        src.Vertices = {
            {-0.5f, -0.5f,  0.5f}, { 0.5f, -0.5f,  0.5f}, { 0.5f,  0.5f,  0.5f}, {-0.5f,  0.5f,  0.5f},
            {-0.5f, -0.5f, -0.5f}, { 0.5f, -0.5f, -0.5f}, { 0.5f,  0.5f, -0.5f}, {-0.5f,  0.5f, -0.5f}
        };
        src.Normals.resize(8, { 0.0f, 1.0f, 0.0f });
        src.UVs.resize(8, { 0.5f, 0.5f });
        src.Indices = {
            0,1,2, 0,2,3, 1,5,6, 1,6,2, 5,4,7, 5,7,6,
            4,0,3, 4,3,7, 3,2,6, 3,6,7, 4,5,1, 4,1,0
        };
        return src;
    }

    bool TestSubtest1_CoreLZ4Helpers() {
        bool ok = true;
        std::string err;

        std::vector<uint8_t> emptyOut;
        ok &= Check(CompressLZ4(std::span<const uint8_t>{}, emptyOut, false, 9, &err) && emptyOut.empty(),
                    "CompressLZ4 must succeed cleanly on empty input");
        ok &= Check(DecompressLZ4(std::span<const uint8_t>{}, 0ull, emptyOut, &err) && emptyOut.empty(),
                    "DecompressLZ4 must succeed cleanly on empty input");

        std::vector<uint8_t> payload(64ull * 1024ull);
        for (size_t i = 0u; i < payload.size(); ++i) {
            payload[i] = static_cast<uint8_t>((i / 17u) ^ (i & 0x7u));
        }

        std::vector<uint8_t> compFast, compHC, decomp;
        ok &= Check(ComputeLZ4CompressBound(payload.size()) >= payload.size(),
                    "ComputeLZ4CompressBound must return valid bound");
        ok &= Check(CompressLZ4(payload, compFast, false, 9, &err) && !compFast.empty() && compFast.size() < payload.size(),
                    "CompressLZ4 fast mode must shrink repetitive payload");
        ok &= Check(CompressLZ4(payload, compHC, true, 9, &err) && !compHC.empty() && compHC.size() <= compFast.size(),
                    "CompressLZ4 HC mode must succeed cleanly");
        ok &= Check(DecompressLZ4(compFast, payload.size(), decomp, &err) && decomp == payload,
                    "DecompressLZ4 must round-trip fast payload identically");
        ok &= Check(DecompressLZ4(compHC, payload.size(), decomp, &err) && decomp == payload,
                    "DecompressLZ4 must round-trip HC payload identically");

        // Incompressible pseudo-random payload
        std::vector<uint8_t> randomPayload(8192u);
        uint32_t rng = 0x12345678u;
        for (size_t i = 0u; i < randomPayload.size(); ++i) {
            rng = rng * 1664525u + 1013904223u;
            randomPayload[i] = static_cast<uint8_t>(rng >> 24u);
        }
        std::vector<uint8_t> compRand;
        ok &= Check(CompressLZ4(randomPayload, compRand, false, 9, &err) && !compRand.empty(),
                    "CompressLZ4 must handle incompressible payloads");
        ok &= Check(DecompressLZ4(compRand, randomPayload.size(), decomp, &err) && decomp == randomPayload,
                    "DecompressLZ4 must round-trip incompressible payloads");

        // Corruption / truncated / wrong size rejections
        std::vector<uint8_t> truncated = compFast;
        truncated.resize(truncated.size() / 2u);
        ok &= Check(!DecompressLZ4(truncated, payload.size(), decomp, &err) && decomp.empty(),
                    "Truncated LZ4 stream must be rejected");
        ok &= Check(!DecompressLZ4(compFast, payload.size() + 17ull, decomp, &err) && decomp.empty(),
                    "Wrong expected uncompressed size must be rejected");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " Sub-test 1: Core LZ4 helpers\n";
        return ok;
    }

    bool TestSubtest2_DeterministicVPAGAndTopology() {
        bool ok = true;
        std::string err;

        // 1. Small root-only mesh (12-triangle cube)
        {
            const KiteMeshSource cube = MakeCubeMesh();
            const StaticClusterDAGBuildResult dagRes = StaticClusterDAGBuilder::Build(cube);
            ok &= Check(dagRes.Success, "Cube CDAG build must succeed: " + dagRes.ErrorMessage);
            const VirtualGeometryPageBuildResult vpagRes = VirtualGeometryPageBuilder::Build(dagRes.Data);
            ok &= Check(vpagRes.Success, "Cube VPAG build must succeed: " + vpagRes.ErrorMessage);
            ok &= Check(vpagRes.Data.Directory.RootPageCount == 1u &&
                        vpagRes.Data.Directory.StreamingPageCount == 0u,
                        "Small 12-tri cube must produce 1 Root Page and 0 Streaming Pages");
        }

        // 2. Multi-material 8,192-triangle dense grid with small test budget to exercise multi-level streaming pages
        const KiteMeshSource src = MakeDenseWaveGridMesh(64u);
        const uint32_t halfIndices = static_cast<uint32_t>(src.Indices.size() / 2u);
        std::vector<StaticMeshMaterialRange> ranges = {
            { 0u, 0u, halfIndices },
            { 1u, halfIndices, static_cast<uint32_t>(src.Indices.size()) - halfIndices }
        };
        const StaticClusterDAGBuildResult dagRes = StaticClusterDAGBuilder::Build(src, {}, ranges);
        ok &= Check(dagRes.Success, "8k multi-material CDAG build must succeed: " + dagRes.ErrorMessage);

        VirtualGeometryPageProfile smallProf{};
        smallProf.AllowSmallTestPageBudget = true;
        smallProf.TargetPageBytes = 16u * 1024u;
        smallProf.MaxPageBytes = 32u * 1024u;
        smallProf.CompressStreamingPages = true;

        const VirtualGeometryPageBuildResult buildA = VirtualGeometryPageBuilder::Build(dagRes.Data, smallProf);
        const VirtualGeometryPageBuildResult buildB = VirtualGeometryPageBuilder::Build(dagRes.Data, smallProf);
        ok &= Check(buildA.Success && buildB.Success, "8k VPAG builds must succeed: " + buildA.ErrorMessage);
        ok &= Check(buildA.Data == buildB.Data, "VPAG partitioning must be 100% deterministic / bit-identical");

        std::vector<uint8_t> secBytesA, secBytesB;
        ok &= Check(VirtualGeometryPageBuilder::SerializeVPAGSection(buildA.Data, secBytesA, &err) &&
                    VirtualGeometryPageBuilder::SerializeVPAGSection(buildB.Data, secBytesB, &err) &&
                    secBytesA == secBytesB,
                    "Serialized VPAG section must be bit-identical across runs");

        const auto& dir = buildA.Data.Directory;
        ok &= Check(dir.RootPageCount == 1u && dir.StreamingPageCount >= 4u,
                    "Small-budget 8k mesh must yield Root Page + >=4 Streaming Pages (got " +
                    std::to_string(dir.StreamingPageCount) + ")");

        // Check topological ordering & single coverage
        std::vector<uint8_t> clusterSeen(dagRes.Data.Nodes.size(), 0u);
        for (uint32_t p = 0u; p < dir.PageCount(); ++p) {
            const auto& desc = dir.PageDescs[p];
            for (uint32_t d = 0u; d < desc.DependencyCount; ++d) {
                const uint16_t dep = dir.DependencyPageIndices[desc.FirstDependencyIndex + d];
                ok &= Check(dep < p, "Page dependency must strictly satisfy dep < pageIndex");
            }
            for (uint32_t f = 0u; f < desc.FixupCount; ++f) {
                const auto& fix = dir.FixupEntries[desc.FirstFixupIndex + f];
                ok &= Check(fix.ParentPageIndex <= fix.ChildPageIndex && fix.ChildPageIndex == p,
                            "Fixup parent page must precede or equal child page");
            }
            std::vector<uint8_t> decoded;
            ok &= Check(VirtualGeometryPageBuilder::DecodePagePayload(dir, p, buildA.Data.PagePayloads[p], decoded, &err),
                        "DecodePagePayload must succeed for page " + std::to_string(p));

            for (uint32_t lc = 0u; lc < desc.ClusterCount; ++lc) {
                GPUQuantizedClusterHeader qh{};
                std::vector<QuantizedClusterVertex> qv;
                std::vector<uint8_t> qt;
                uint32_t dagNodeIdx = UINT32_MAX;
                ok &= Check(VirtualGeometryPageBuilder::InspectPageCluster(
                                decoded, static_cast<uint16_t>(lc), qh, qv, qt, dagNodeIdx, &err),
                            "InspectPageCluster must succeed");
                ok &= Check(dagNodeIdx < dagRes.Data.Nodes.size() && clusterSeen[dagNodeIdx] == 0u,
                            "Each DAG cluster must appear in exactly one VPAG page");
                if (dagNodeIdx < dagRes.Data.Nodes.size()) {
                    clusterSeen[dagNodeIdx] = 1u;
                    const auto& n = dagRes.Data.Nodes[dagNodeIdx];
                    ok &= Check(qh.OriginX == n.QuantizedOrigin[0] &&
                                qh.OriginY == n.QuantizedOrigin[1] &&
                                qh.OriginZ == n.QuantizedOrigin[2] &&
                                qh.VertexCount == n.VertexCount &&
                                qh.TriangleCount == n.TriangleCount,
                                "Page cluster header must match source CDAG v2 node");
                    for (uint32_t vi = 0u; vi < n.VertexCount; ++vi) {
                        ok &= Check(qv[vi] == dagRes.Data.QuantizedClusterVertices[n.VertexOffset + vi],
                                    "Page cluster quantized vertices must match CDAG v2 bit-identically");
                    }
                    ok &= Check(std::memcmp(qt.data(), dagRes.Data.ClusterTriangles.data() + n.TriangleOffset, qt.size()) == 0,
                                "Page cluster triangles must match CDAG v2 bit-identically");
                }
            }
        }
        for (uint32_t ni = 0u; ni < static_cast<uint32_t>(dagRes.Data.Nodes.size()); ++ni) {
            ok &= Check(clusterSeen[ni] == 1u, "VPAG missing DAG node " + std::to_string(ni));
        }

        // Verify DeserializeVPAGSection round-trip
        VirtualGeometryPageData roundTrip{};
        ok &= Check(VirtualGeometryPageBuilder::DeserializeVPAGSection(secBytesA, roundTrip, &err),
                    "DeserializeVPAGSection must succeed: " + err);
        ok &= Check(roundTrip == buildA.Data, "VPAG deserialize round-trip must match bit-identically");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " Sub-test 2: Deterministic VPAG + topology ("
                  << dir.PageCount() << " pages, " << dir.FixupEntries.size() << " fixups)\n";
        return ok;
    }

    bool TestSubtest3_OneMillionTrianglePageScale() {
        bool ok = true;
        std::string err;

        const auto t0 = std::chrono::steady_clock::now();
        const KiteMeshSource src1M = MakeDenseWaveGridMesh(724u); // 724*724*2 = 1,048,352 triangles
        ok &= Check(src1M.Indices.size() / 3u >= 1'000'000u, "Test mesh must have >= 1M triangles");

        const StaticClusterDAGBuildResult dagRes = StaticClusterDAGBuilder::Build(src1M);
        ok &= Check(dagRes.Success, "1M+ CDAG v2 build must succeed: " + dagRes.ErrorMessage);

        VirtualGeometryPageProfile prodProf{}; // Default 96 KB target, 64-128 KB window, LZ4 enabled
        const VirtualGeometryPageBuildResult vpagRes = VirtualGeometryPageBuilder::Build(dagRes.Data, prodProf);
        const auto t1 = std::chrono::steady_clock::now();
        const double buildMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

        ok &= Check(vpagRes.Success, "1M+ VPAG build must succeed: " + vpagRes.ErrorMessage);
        const auto& dir = vpagRes.Data.Directory;
        ok &= Check(dir.StreamingPageCount >= 50u,
                    "1M+ mesh must yield >= 50 streaming pages in 64-128 KB budget (got " +
                    std::to_string(dir.StreamingPageCount) + ")");

        uint64_t totalUncompStream = 0ull;
        uint64_t totalCompStream = 0ull;
        uint32_t minNonTailSize = UINT32_MAX;
        uint32_t maxPageSize = 0u;
        for (uint32_t p = dir.RootPageCount; p < dir.PageCount(); ++p) {
            const auto& desc = dir.PageDescs[p];
            totalUncompStream += desc.UncompressedSize;
            totalCompStream += desc.CompressedSize;
            maxPageSize = (std::max)(maxPageSize, desc.UncompressedSize);
            ok &= Check(desc.UncompressedSize <= kVirtualGeometryPhysicalSlotBytes,
                        "Every streaming page must fit <= 128 KB physical slot");
            if (p + 1u < dir.PageCount()) {
                minNonTailSize = (std::min)(minNonTailSize, desc.UncompressedSize);
                ok &= Check(desc.UncompressedSize >= kVirtualGeometryMinTargetPageBytes,
                            "Every non-tail streaming page must be >= 64 KB (got " +
                            std::to_string(desc.UncompressedSize) + " on page " + std::to_string(p) + ")");
            }
        }
        ok &= Check(totalCompStream < totalUncompStream,
                    "LZ4 streaming pages must compress below uncompressed total");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " Sub-test 3: 1M+ tris VPAG ("
                  << (src1M.Indices.size() / 3u) << " tris, " << dagRes.Data.Nodes.size() << " nodes, "
                  << dir.PageCount() << " pages, nonTailMin=" << (minNonTailSize / 1024u)
                  << " KB, max=" << (maxPageSize / 1024u) << " KB, LZ4="
                  << (totalCompStream / 1024ull) << "/" << (totalUncompStream / 1024ull)
                  << " KB in " << static_cast<uint64_t>(buildMs) << " ms)\n";
        return ok;
    }

    bool TestSubtest4_DerivedCacheAndCorruptionFallback(const std::filesystem::path& workDir,
                                                        const KiteMeshSource& src,
                                                        std::vector<uint8_t>& outCookedKitebin) {
        bool ok = true;
        std::string err;

        const std::filesystem::path cacheRoot = workDir / "DerivedCache";
        DerivedCacheStore cache(cacheRoot);

        const SHA256Digest srcHash = SHA256Hasher::ComputeString("wavegrid_8k_v1");
        ProjectCookProfileConfig cookCfg{};
        const SHA256Digest profileHash = DerivedCacheStore::ComputeCookProfileHash(cookCfg);
        GeometryCookRequest req{};
        req.VPAGProfile.AllowSmallTestPageBudget = true;
        req.VPAGProfile.TargetPageBytes = 16u * 1024u;
        req.VPAGProfile.MaxPageBytes = 32u * 1024u;

        const SHA256Digest key1 = GeometryCooker::ComputeStaticMeshProductKey(
            1001ull, "meshes/wavegrid8k.kiteasset", srcHash, profileHash,
            req.LODProfile, true, req.MeshletProfile, true, req.ClusterDAGProfile, true, req.VPAGProfile, true);

        VirtualGeometryPageProfile altVpag = req.VPAGProfile;
        altVpag.TargetPageBytes = 20u * 1024u;
        const SHA256Digest key2 = GeometryCooker::ComputeStaticMeshProductKey(
            1001ull, "meshes/wavegrid8k.kiteasset", srcHash, profileHash,
            req.LODProfile, true, req.MeshletProfile, true, req.ClusterDAGProfile, true, altVpag, true);
        ok &= Check(key1 != key2, "Changing VPAG profile must invalidate DerivedCache ProductKey");

        auto produce = [&](std::vector<uint8_t>& bytes, std::string& outE) -> bool {
            return GeometryCooker::CookStaticMeshBinary(
                src, key1, req, true, bytes, outE, nullptr, true, nullptr, true, nullptr, true, nullptr);
        };

        bool fromCache = true;
        ok &= Check(cache.GetOrBuild(key1, "MESH", produce, outCookedKitebin, &fromCache, &err) && !fromCache,
                    "Initial DerivedCache GetOrBuild must miss and produce KTDC+VPAG: " + err);
        std::vector<uint8_t> cachedBytes;
        ok &= Check(cache.GetOrBuild(key1, "MESH", produce, cachedBytes, &fromCache, &err) && fromCache,
                    "Second DerivedCache GetOrBuild must hit");
        ok &= Check(cachedBytes == outCookedKitebin, "DerivedCache hit bytes must be identical");

        // Deserialize diagnostics check
        KiteMeshSource loaded{};
        KiteBinaryLoadDiagnostics diag{};
        ok &= Check(AssetSerializer::DeserializeKiteBinaryFromMemory(outCookedKitebin, loaded, &diag),
                    "DeserializeKiteBinaryFromMemory must load VPAG .kitebin");
        ok &= Check(diag.HasDerivedClusterDAG && diag.HasDerivedVirtualGeometryPages &&
                    !diag.VirtualGeometryFallbackToNonStreaming &&
                    diag.DerivedVPAGPageCount >= 5u,
                    "Load diagnostics must report valid VPAG directory");

        // Corrupt VPAG section CRC fallback check (without breaking BASE or CDAG)
        std::vector<uint8_t> corruptKtdc = outCookedKitebin;
        SectionedBinaryReader ktdcReader;
        ok &= Check(ktdcReader.Parse(corruptKtdc, "MESH", &err), "Parse KTDC for VPAG corruption test");
        const KTDCSectionEntry* vpagSec = ktdcReader.FindSection("VPAG");
        ok &= Check(vpagSec != nullptr && vpagSec->Size64 > 0u, "KTDC must contain VPAG section");
        if (vpagSec && vpagSec->Size64 > 0u) {
            corruptKtdc[static_cast<size_t>(vpagSec->Offset64 + vpagSec->Size64 - 1ull)] ^= 0x5Au;
        }
        KiteMeshSource fallbackMesh{};
        KiteBinaryLoadDiagnostics fallbackDiag{};
        ok &= Check(AssetSerializer::DeserializeKiteBinaryFromMemory(corruptKtdc, fallbackMesh, &fallbackDiag),
                    "KTDC with corrupt optional VPAG must still load BASE+CDAG");
        ok &= Check(!fallbackDiag.HasDerivedVirtualGeometryPages && fallbackDiag.VirtualGeometryFallbackToNonStreaming,
                    "Corrupt VPAG section must trigger non-streaming fallback diagnostic");

        // Verify DecodePagePayload rejects single-bit flip in stored page BEFORE LZ4 decode
        if (vpagSec) {
            VirtualGeometryPageData parsedVpag{};
            ok &= Check(VirtualGeometryPageBuilder::DeserializeVPAGSection(
                            std::span<const uint8_t>(outCookedKitebin.data() + vpagSec->Offset64, static_cast<size_t>(vpagSec->Size64)),
                            parsedVpag, &err),
                        "DeserializeVPAGSection from KTDC must succeed");
            if (parsedVpag.Directory.StreamingPageCount > 0u) {
                const uint32_t targetPage = parsedVpag.Directory.RootPageCount;
                std::vector<uint8_t> corruptedStored = parsedVpag.PagePayloads[targetPage];
                corruptedStored[corruptedStored.size() / 2u] ^= 0x01u;
                std::vector<uint8_t> badOut;
                ok &= Check(!VirtualGeometryPageBuilder::DecodePagePayload(
                                parsedVpag.Directory, targetPage, corruptedStored, badOut, &err),
                            "DecodePagePayload must reject corrupted page CRC before LZ4 decode");
            }
        }

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " Sub-test 4: DerivedCache + KTDC VPAG + corruption fallback\n";
        return ok;
    }

    bool TestSubtest5_StoreOnlyKTPKv2AndTryReadEntryRange(const std::filesystem::path& workDir,
                                                           const std::vector<uint8_t>& vpagKitebinBytes,
                                                           const std::filesystem::path& outPackagePath,
                                                           std::string& outVpagVirtPath) {
        bool ok = true;
        std::string err;

        outVpagVirtPath = "meshes/.cache/wavegrid8k.kitebin";
        const std::string textVirtPath = "notes/readme.txt";
        std::string compressibleText(4096u, 'A');
        compressibleText += "_M26_KTPK_LZ4_CHECK_END";

        PackageWriter writer;
        writer.SetCompressionEnabled(true);
        ok &= Check(writer.Begin(outPackagePath), "PackageWriter::Begin must succeed");
        ok &= Check(writer.AddData(textVirtPath, compressibleText.data(), compressibleText.size(), UUID(2001ull), 1u),
                    "AddData text asset must succeed");
        // Rely on both explicit !hasVPAG and PackageWriter::Finish VPAG auto-detection -> verify none codec!
        ok &= Check(writer.AddData(outVpagVirtPath, vpagKitebinBytes.data(), vpagKitebinBytes.size(), UUID(2002ull), 2u, false),
                    "AddData VPAG kitebin (allowCompression=false) must succeed");

        // Also add a second copy with allowCompression=true to verify Finish() auto-detects KTDC+VPAG too!
        const std::string autoVpagVirtPath = "meshes/.cache/wavegrid8k_auto.kitebin";
        ok &= Check(writer.AddData(autoVpagVirtPath, vpagKitebinBytes.data(), vpagKitebinBytes.size(), UUID(2003ull), 2u, true),
                    "AddData VPAG kitebin (auto-detect) must succeed");
        ok &= Check(writer.Finish(), "PackageWriter::Finish must succeed: " + writer.GetLastError());

        Package pkg;
        ok &= Check(pkg.Open(outPackagePath, &err), "Package::Open must succeed: " + err);
        ok &= Check(pkg.VerifyIntegrity(&err), "Package::VerifyIntegrity must pass: " + err);

        const PackageEntry* txtEntry = pkg.GetEntry(textVirtPath);
        const PackageEntry* vpagEntry = pkg.GetEntry(outVpagVirtPath);
        const PackageEntry* autoVpagEntry = pkg.GetEntry(autoVpagVirtPath);
        ok &= Check(txtEntry && vpagEntry && autoVpagEntry, "All test entries must exist in KTPK v2 TOC");
        if (txtEntry && vpagEntry && autoVpagEntry) {
            ok &= Check(txtEntry->Compression == static_cast<uint32_t>(PackageCompressionCodec::LZ4_HC),
                        "Regular compressible entry must remain LZ4_HC compressed in KTPK v2");
            ok &= Check(vpagEntry->Compression == static_cast<uint32_t>(PackageCompressionCodec::None) &&
                        vpagEntry->CompressedSize == vpagEntry->Size,
                        "VPAG entry with allowCompression=false must be stored uncompressed (PackageCompressionCodec::None)");
            ok &= Check(autoVpagEntry->Compression == static_cast<uint32_t>(PackageCompressionCodec::None) &&
                        autoVpagEntry->CompressedSize == autoVpagEntry->Size,
                        "VPAG entry auto-detected by Finish() must also be stored uncompressed (no double-LZ4)");

            // Compressed entry MUST reject TryReadEntryRange
            std::vector<uint8_t> tmp;
            ok &= Check(!pkg.TryReadEntryRange(textVirtPath, 0ull, 16ull, tmp, &err),
                        "TryReadEntryRange must reject LZ4_HC compressed entries cleanly");

            // Store-only VPAG entry range reads by path, UUID, and bounds checks
            ok &= Check(pkg.TryReadEntryRange(outVpagVirtPath, 128ull, 512ull, tmp, &err),
                        "TryReadEntryRange by path must succeed: " + err);
            ok &= Check(tmp.size() == 512u &&
                        std::memcmp(tmp.data(), vpagKitebinBytes.data() + 128ull, 512u) == 0,
                        "TryReadEntryRange by path must return exact byte slice");

            ok &= Check(pkg.TryReadEntryRange(UUID(2002ull), vpagKitebinBytes.size() - 64ull, 64ull, tmp, &err),
                        "TryReadEntryRange by UUID must succeed: " + err);
            ok &= Check(tmp.size() == 64u &&
                        std::memcmp(tmp.data(), vpagKitebinBytes.data() + (vpagKitebinBytes.size() - 64ull), 64u) == 0,
                        "TryReadEntryRange by UUID tail slice must match identically");

            ok &= Check(!pkg.TryReadEntryRange(outVpagVirtPath, vpagEntry->Size, 1ull, tmp, &err),
                        "TryReadEntryRange past EOF must fail");
            ok &= Check(!pkg.TryReadEntryRange(outVpagVirtPath, 16ull, UINT64_MAX - 8ull, tmp, &err),
                        "TryReadEntryRange integer overflow must fail safely");
        }

        pkg.Close();
        std::cout << (ok ? "[PASS]" : "[FAIL]") << " Sub-test 5: Store-only KTPK v2 & Package::TryReadEntryRange\n";
        return ok;
    }

    bool TestSubtest6_O1StreamingOpenAndDecode(const std::filesystem::path& workDir,
                                               const std::filesystem::path& packagePath,
                                               const std::string& vpagVirtPath,
                                               const std::vector<uint8_t>& vpagKitebinBytes) {
        bool ok = true;
        std::string err;

        // Parse ground-truth VPAG directly in memory to compare page-by-page
        SectionedBinaryReader ktdcMem;
        ok &= Check(ktdcMem.Parse(vpagKitebinBytes, "MESH", &err), "KTDC memory parse must succeed");
        const KTDCSectionEntry* memVpagSec = ktdcMem.FindSection("VPAG");
        ok &= Check(memVpagSec != nullptr, "Memory KTDC must contain VPAG");
        VirtualGeometryPageData refVpag{};
        ok &= Check(VirtualGeometryPageBuilder::DeserializeVPAGSection(
                        std::span<const uint8_t>(vpagKitebinBytes.data() + memVpagSec->Offset64, static_cast<size_t>(memVpagSec->Size64)),
                        refVpag, &err),
                    "Memory DeserializeVPAGSection must succeed");

        // 1. Loose `.kitebin` on disk
        const std::filesystem::path loosePath = workDir / "loose_wavegrid8k.kitebin";
        ok &= Check(FileSystem::WriteBinaryFileAtomically(loosePath, vpagKitebinBytes.data(), vpagKitebinBytes.size(), &err),
                    "Write loose .kitebin to disk must succeed: " + err);

        VirtualGeometryOpenedStream looseStream{};
        ok &= Check(VirtualGeometryPageBuilder::OpenStreamFromFile(loosePath, looseStream, &err),
                    "OpenStreamFromFile on loose .kitebin must succeed: " + err);
        ok &= Check(looseStream.BytesReadFromStorage < vpagKitebinBytes.size() / 2ull,
                    "OpenStreamFromFile must read <50% of file (streaming pages untouched; read " +
                    std::to_string(looseStream.BytesReadFromStorage) + " / " + std::to_string(vpagKitebinBytes.size()) + ")");
        ok &= Check(looseStream.Directory == refVpag.Directory,
                    "Opened loose stream directory must match full KTDC VPAG directory");

        for (uint32_t p = 0u; p < refVpag.Directory.PageCount(); ++p) {
            std::vector<uint8_t> refDecoded, streamedDecoded;
            ok &= Check(VirtualGeometryPageBuilder::DecodePagePayload(
                            refVpag.Directory, p, refVpag.PagePayloads[p], refDecoded, &err),
                        "Decode reference page must succeed");
            ok &= Check(VirtualGeometryPageBuilder::ReadAndDecodePageFromFile(
                            loosePath, looseStream, p, streamedDecoded, &err),
                        "ReadAndDecodePageFromFile must succeed for page " + std::to_string(p) + ": " + err);
            ok &= Check(streamedDecoded == refDecoded, "Loose streamed page must match reference bit-identically");
        }

        // 2. Mounted KTPK v2 with StrictPackageMode(true)
        ScopedMountAndJobGuard guard;
        ok &= Check(FileSystem::MountPackage(packagePath), "FileSystem::MountPackage must succeed");
        FileSystem::SetStrictPackageMode(true);

        VirtualGeometryOpenedStream pkgStream{};
        ok &= Check(VirtualGeometryPageBuilder::OpenStreamFromFile(vpagVirtPath, pkgStream, &err),
                    "OpenStreamFromFile under mounted KTPK v2 StrictMode must succeed: " + err);
        ok &= Check(pkgStream.Directory == refVpag.Directory,
                    "Opened KTPK stream directory must match reference directory");

        for (uint32_t p = 0u; p < refVpag.Directory.PageCount(); ++p) {
            std::vector<uint8_t> refDecoded, fsStreamed, pkgDirect;
            ok &= Check(VirtualGeometryPageBuilder::DecodePagePayload(
                            refVpag.Directory, p, refVpag.PagePayloads[p], refDecoded, &err),
                        "Decode reference page must succeed");
            ok &= Check(VirtualGeometryPageBuilder::ReadAndDecodePageFromFile(
                            vpagVirtPath, pkgStream, p, fsStreamed, &err),
                        "FileSystem::ReadFileRange-backed stream decode must succeed in KTPK v2: " + err);
            ok &= Check(VirtualGeometryPageBuilder::ReadAndDecodePageFromPackage(
                            *FileSystem::GetMountedPackage(), vpagVirtPath, pkgStream, p, pkgDirect, &err),
                        "ReadAndDecodePageFromPackage must succeed: " + err);
            ok &= Check(fsStreamed == refDecoded && pkgDirect == refDecoded,
                        "KTPK v2 O(1) streamed page must match reference bit-identically");
        }

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " Sub-test 6: O(1) OpenStream & Page Decode (loose + KTPK v2, openRead="
                  << looseStream.BytesReadFromStorage << "/" << vpagKitebinBytes.size() << " B)\n";
        return ok;
    }

    bool TestSubtest7_ConcurrentJobSystemRangeStreaming(const std::filesystem::path& workDir,
                                                        const std::filesystem::path& packagePath,
                                                        const std::string& vpagVirtPath,
                                                        const std::vector<uint8_t>& vpagKitebinBytes) {
        bool ok = true;
        std::string err;

        const std::filesystem::path loosePath = workDir / "loose_wavegrid8k.kitebin";
        SectionedBinaryReader ktdcMem;
        ok &= Check(ktdcMem.Parse(vpagKitebinBytes, "MESH", &err), "Parse KTDC memory");
        const KTDCSectionEntry* memVpagSec = ktdcMem.FindSection("VPAG");
        VirtualGeometryPageData refVpag{};
        ok &= Check(memVpagSec && VirtualGeometryPageBuilder::DeserializeVPAGSection(
                        std::span<const uint8_t>(vpagKitebinBytes.data() + memVpagSec->Offset64, static_cast<size_t>(memVpagSec->Size64)),
                        refVpag, &err),
                    "Deserialize reference VPAG");

        std::vector<std::vector<uint8_t>> expectedPages(refVpag.Directory.PageCount());
        for (uint32_t p = 0u; p < refVpag.Directory.PageCount(); ++p) {
            ok &= Check(VirtualGeometryPageBuilder::DecodePagePayload(
                            refVpag.Directory, p, refVpag.PagePayloads[p], expectedPages[p], &err),
                        "Pre-decode reference page");
        }

        ScopedMountAndJobGuard guard;
        ok &= Check(FileSystem::MountPackage(packagePath), "Mount KTPK for concurrent JobSystem stress");
        FileSystem::SetStrictPackageMode(false); // Allow reading both mounted KTPK and loose disk file concurrently

        VirtualGeometryOpenedStream looseStream{};
        VirtualGeometryOpenedStream pkgStream{};
        ok &= Check(VirtualGeometryPageBuilder::OpenStreamFromFile(loosePath, looseStream, &err) &&
                    VirtualGeometryPageBuilder::OpenStreamFromFile(vpagVirtPath, pkgStream, &err),
                    "Open both loose and packaged streams");

        if (!JobSystem::IsInitialized()) {
            JobSystem::Init(8u);
            guard.ShutdownJobs = true;
        }

        constexpr uint32_t kTaskCount = 256u;
        constexpr uint32_t kWorkerBatches = 8u;
        constexpr uint32_t kTasksPerBatch = kTaskCount / kWorkerBatches;
        std::atomic<uint32_t> failureCount{ 0u };
        const uint32_t pageCount = refVpag.Directory.PageCount();

        std::vector<JobHandle> handles;
        handles.reserve(kWorkerBatches);
        for (uint32_t batch = 0u; batch < kWorkerBatches; ++batch) {
            handles.push_back(JobSystem::Dispatch([&, batch]() {
                const uint32_t start = batch * kTasksPerBatch;
                const uint32_t end = start + kTasksPerBatch;
                for (uint32_t idx = start; idx < end; ++idx) {
                    const uint32_t p = (idx * 7u + 3u) % pageCount;
                    std::vector<uint8_t> decoded;
                    std::string localErr;
                    bool taskOk = false;
                    if ((idx & 1u) == 0u) {
                        taskOk = VirtualGeometryPageBuilder::ReadAndDecodePageFromFile(
                            vpagVirtPath, pkgStream, p, decoded, &localErr);
                    } else {
                        taskOk = VirtualGeometryPageBuilder::ReadAndDecodePageFromFile(
                            loosePath, looseStream, p, decoded, &localErr);
                    }
                    if (!taskOk || decoded != expectedPages[p]) {
                        failureCount.fetch_add(1u, std::memory_order_relaxed);
                    }
                }
            }));
        }
        for (auto& h : handles) {
            h.Wait();
        }

        ok &= Check(failureCount.load() == 0u,
                    "Concurrent JobSystem range reads/LZ4 decodes must suffer 0 errors (got " +
                    std::to_string(failureCount.load()) + ")");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " Sub-test 7: Concurrent JobSystem 256x range I/O & LZ4 decode\n";
        return ok;
    }

    bool TestSubtest8_FixedSlotPagePoolAndTelemetry(const char* backendName) {
        bool ok = true;
        auto& device = RHI::RHIDevice::Get();
        auto& telemetry = MemoryTelemetryRegistry::Get();

        const uint64_t rhiBufBefore = telemetry.GetDomainStats(MemoryDomain::RHI_Buffers).CurrentBytes;
        const uint64_t totalPhysBefore = telemetry.GetSnapshot().TotalPhysicalBytes;

        {
            FixedSlotPagePool pool;
            FixedSlotPagePoolDesc desc{};
            desc.PoolBudgetBytes = 4ull * 1024ull * 1024ull; // 4 MB = 32 x 128 KB slots
            desc.SlotSizeBytes = kVGPhysicalSlotBytes;
            desc.DebugName = "TestFixedSlotPool";
            ok &= Check(pool.Init(desc), std::string(backendName) + " Sub-test 8: FixedSlotPagePool::Init must succeed");
            if (!pool.IsValid()) {
                return false;
            }

            const auto initStats = pool.GetStats();
            ok &= Check(initStats.TotalSlotCount == 32u && initStats.FreeSlotCount == 32u &&
                        initStats.CapacityBytes == 4ull * 1024ull * 1024ull &&
                        initStats.ExternalFragmentationBytes == 0ull,
                        std::string(backendName) + " Sub-test 8: Pool slot/capacity mismatch");

            const uint64_t rhiBufAfterInit = telemetry.GetDomainStats(MemoryDomain::RHI_Buffers).CurrentBytes;
            ok &= Check(rhiBufAfterInit >= rhiBufBefore + 4ull * 1024ull * 1024ull,
                        std::string(backendName) + " Sub-test 8: RHI_Buffers PhysicalBacking must account pool VRAM");
            ok &= Check(telemetry.GetDomainStats(MemoryDomain::NaniteFixedSlotPagePool).CurrentBytes == 0ull,
                        std::string(backendName) + " Sub-test 8: LogicalBreakdown must start at 0 before slot allocations");

            // Allocate 10 slots and verify logical telemetry updates without double-counting TotalPhysicalBytes.
            const uint64_t physSnapAtInit = telemetry.GetSnapshot().TotalPhysicalBytes;
            std::vector<uint16_t> liveSlots;
            for (uint32_t i = 0u; i < 10u; ++i) {
                uint16_t s = 0u;
                ok &= Check(pool.AllocateSlot(s, i < 2u), "AllocateSlot must succeed");
                liveSlots.push_back(s);
            }
            const auto afterAllocSnap = telemetry.GetSnapshot();
            ok &= Check(telemetry.GetDomainStats(MemoryDomain::NaniteFixedSlotPagePool).CurrentBytes ==
                        10ull * kVGPhysicalSlotBytes,
                        std::string(backendName) + " Sub-test 8: LogicalBreakdown must equal 10 * 128 KB");
            ok &= Check(afterAllocSnap.TotalPhysicalBytes == physSnapAtInit &&
                        physSnapAtInit >= totalPhysBefore + 4ull * 1024ull * 1024ull,
                        std::string(backendName) + " Sub-test 8: LogicalBreakdown must never double-count TotalPhysicalBytes");

            // Retire half with a real GPU completion token and drain
            RHI::RHICommandBuffer cmd;
            ok &= Check(cmd.Init() && cmd.Begin() && cmd.End(), "Dummy fence cmd must record cleanly");
            ok &= Check(cmd.Submit(), "Fence submit must succeed");
            const RHI::RHICompletionToken fenceTok = device.GetLastSubmittedToken();
            for (size_t i = 0u; i < 5u; ++i) {
                ok &= Check(pool.RetireSlot(liveSlots.back(), fenceTok), "RetireSlot must succeed");
                liveSlots.pop_back();
            }
            device.WaitForCompletion(fenceTok, 5000u);
            pool.ReclaimCompletedSlots();
            for (uint16_t s : liveSlots) {
                ok &= Check(pool.RetireSlot(s, {}), "Immediate RetireSlot must succeed");
            }
            ok &= Check(pool.GetStats().AllocatedSlotCount == 0u && pool.GetStats().FreeSlotCount == 32u,
                        "All 32 slots must be free after retiring initial batch");

            // 500 random allocate/retire/reclaim churn steps -> zero external fragmentation
            uint32_t rng = 0x9E3779B9u;
            std::vector<uint16_t> active;
            for (uint32_t step = 0u; step < 500u; ++step) {
                rng = rng * 1664525u + 1013904223u;
                const bool doAlloc = active.empty() || (active.size() < 32u && ((rng & 3u) != 0u));
                if (doAlloc) {
                    uint16_t s = 0u;
                    ok &= Check(pool.AllocateSlot(s, false), "Churn AllocateSlot must succeed");
                    active.push_back(s);
                } else {
                    const size_t pick = static_cast<size_t>(rng >> 16u) % active.size();
                    const uint16_t s = active[pick];
                    active[pick] = active.back();
                    active.pop_back();
                    ok &= Check(pool.RetireSlot(s, {}), "Churn RetireSlot must succeed");
                }
            }
            for (uint16_t s : active) {
                pool.RetireSlot(s, {});
            }
            active.clear();

            // Prove zero external fragmentation: all 32 slots can be allocated contiguously after churn
            for (uint32_t i = 0u; i < 32u; ++i) {
                uint16_t s = 0u;
                ok &= Check(pool.AllocateSlot(s, false), "All 32 slots must allocate cleanly after churn");
                active.push_back(s);
            }
            ok &= Check(pool.GetStats().FreeSlotCount == 0u && pool.GetStats().ExternalFragmentationBytes == 0ull,
                        "Exhausted pool must report 0 free slots and 0 fragmentation");
            uint16_t dummyOverflow = 0u;
            ok &= Check(!pool.AllocateSlot(dummyOverflow, false), "Allocating 33rd slot must cleanly fail");
            for (uint16_t s : active) {
                pool.RetireSlot(s, {});
            }
        }

        device.WaitIdle();
        ok &= Check(telemetry.GetDomainStats(MemoryDomain::NaniteFixedSlotPagePool).CurrentBytes == 0ull,
                    std::string(backendName) + " Sub-test 8: NaniteFixedSlotPagePool telemetry must return to 0 on Shutdown");
        ok &= Check(telemetry.GetDomainStats(MemoryDomain::RHI_Buffers).CurrentBytes == rhiBufBefore,
                    std::string(backendName) + " Sub-test 8: RHI_Buffers must return to baseline on Shutdown");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " [" << backendName
                  << "] Sub-test 8: FixedSlotPagePool (0 fragmentation + M24 telemetry)\n";
        return ok;
    }

    bool TestSubtest9_GPUPageRequestRingDeduplication(const char* backendName) {
        bool ok = true;
        auto& device = RHI::RHIDevice::Get();

        // 1. Multi-frame colliding GPU requests -> deduplicated max priority, zero WaitIdle stalls
        {
            VirtualGeometryStreamer streamer;
            VirtualGeometryStreamerDesc sDesc{};
            sDesc.PoolDesc.PoolBudgetBytes = 4ull * 1024ull * 1024ull;
            sDesc.MaxPageRequestsPerFrame = 256u;
            sDesc.HashCapacity = 1024u;
            sDesc.ReadbackRingSlots = 3u;
            ok &= Check(streamer.Init(sDesc), std::string(backendName) + " Sub-test 9 Init: " + streamer.GetDiagnostic());
            if (!streamer.IsValid()) {
                return false;
            }

            std::vector<GPUPageRequestRecord> synthetic;
            synthetic.reserve(256u);
            // 64 unique (Asset, Page) keys each emitted 4 times with ascending PriorityScores
            for (uint32_t copy = 0u; copy < 4u; ++copy) {
                for (uint32_t k = 0u; k < 64u; ++k) {
                    GPUPageRequestRecord rec{};
                    rec.AssetRuntimeID = 1u + (k / 16u);
                    rec.PageIndex = 10u + (k % 16u);
                    rec.PriorityScore = 100u + k * 7u + copy * 500u; // Max occurs when copy == 3 (1600 + k*7)
                    rec.FrameStamp = 0u;
                    synthetic.push_back(rec);
                }
            }

            const uint64_t drainsBefore = device.GetQueueDrainCount();
            std::vector<GPUPageRequestRecord> collected;
            std::array<RHI::RHICompletionToken, 3> frameRingTokens{};
            uint32_t validatedFrames = 0u;
            for (uint32_t f = 0u; f < 6u; ++f) {
                if (frameRingTokens[f % 3u]) {
                    device.WaitForCompletion(frameRingTokens[f % 3u], 5000u);
                }
                streamer.PollAndDispatchPageLoads(&collected);
                if (!collected.empty()) {
                    ok &= Check(collected.size() == 64u,
                                std::string(backendName) + " Sub-test 9: Expected 64 deduplicated records, got " +
                                std::to_string(collected.size()));
                    for (const auto& r : collected) {
                        const uint32_t k = (r.AssetRuntimeID - 1u) * 16u + (r.PageIndex - 10u);
                        const uint32_t expectedPrio = 100u + k * 7u + 3u * 500u;
                        ok &= Check(r.PriorityScore == expectedPrio,
                                    "Deduplicated GPU request must preserve InterlockedMax priority score");
                    }
                    ++validatedFrames;
                }

                RHI::RHICommandBuffer cmd;
                ok &= Check(cmd.Init() && cmd.Begin(), "Sub-test 9 command begin");
                ok &= Check(streamer.RecordClearPageRequests(cmd, f), "RecordClearPageRequests");
                ok &= Check(streamer.RecordSyntheticPageRequestsForTest(cmd, synthetic, f),
                            "RecordSyntheticPageRequestsForTest");
                ok &= Check(streamer.RecordCompactAndReadbackPageRequests(cmd, f),
                            "RecordCompactAndReadbackPageRequests");
                ok &= Check(cmd.End(), "Sub-test 9 command end");
                ok &= Check(cmd.Submit(), "Sub-test 9 submit");
                const RHI::RHICompletionToken tok = device.GetLastSubmittedToken();
                streamer.StampFrameCompletion(tok);
                frameRingTokens[f % 3u] = tok;
            }

            const uint64_t drainsDuringLoop = device.GetQueueDrainCount();
            ok &= Check(drainsDuringLoop == drainsBefore,
                        std::string(backendName) + " Sub-test 9: Zero WaitIdle GPU drains permitted during streaming loop");

            device.WaitIdle();
            for (uint32_t drainTry = 0u; drainTry < 3u; ++drainTry) {
                streamer.PollAndDispatchPageLoads(&collected);
                if (!collected.empty()) {
                    ok &= Check(collected.size() == 64u, "Final drained readback must have 64 unique keys");
                    for (const auto& r : collected) {
                        const uint32_t k = (r.AssetRuntimeID - 1u) * 16u + (r.PageIndex - 10u);
                        const uint32_t expectedPrio = 100u + k * 7u + 3u * 500u;
                        ok &= Check(r.PriorityScore == expectedPrio,
                                    "Final drained GPU request must preserve InterlockedMax priority score");
                    }
                    ++validatedFrames;
                }
            }
            const auto ringStats = streamer.GetStats();
            ok &= Check(validatedFrames >= 1u && ringStats.TotalReadbackCompleted == 6ull,
                        std::string(backendName) + " Sub-test 9: Expected 6 readbacks completed and validated (validated=" +
                        std::to_string(validatedFrames) + ", completed=" +
                        std::to_string(ringStats.TotalReadbackCompleted) + ")");
            streamer.Shutdown();
        }

        // 2. Overflow clamping test: MaxPageRequestsPerFrame=64 fed with 96 unique requests -> 32 dropped cleanly
        {
            VirtualGeometryStreamer overflowStreamer;
            VirtualGeometryStreamerDesc oDesc{};
            oDesc.PoolDesc.PoolBudgetBytes = 1024ull * 1024ull;
            oDesc.MaxPageRequestsPerFrame = 64u;
            oDesc.HashCapacity = 512u;
            oDesc.ReadbackRingSlots = 2u;
            ok &= Check(overflowStreamer.Init(oDesc), "Overflow test Init");
            if (overflowStreamer.IsValid()) {
                std::vector<GPUPageRequestRecord> tooMany(96u);
                for (uint32_t i = 0u; i < 96u; ++i) {
                    tooMany[i] = { 1u, i + 1u, 1000u + i, 0u };
                }
                RHI::RHICommandBuffer cmd;
                ok &= Check(cmd.Init() && cmd.Begin(), "Overflow cmd begin");
                ok &= Check(overflowStreamer.RecordClearPageRequests(cmd, 0u), "Overflow clear");
                ok &= Check(overflowStreamer.RecordSyntheticPageRequestsForTest(cmd, tooMany, 0u),
                            "Overflow synthetic batch (96 unique requests)");
                ok &= Check(overflowStreamer.RecordCompactAndReadbackPageRequests(cmd, 0u), "Overflow compact");
                ok &= Check(cmd.End(), "Overflow cmd end");
                ok &= Check(cmd.Submit(), "Overflow submit");
                const RHI::RHICompletionToken tok = device.GetLastSubmittedToken();
                overflowStreamer.StampFrameCompletion(tok);
                device.WaitIdle();
                std::vector<GPUPageRequestRecord> outRecs;
                ok &= Check(overflowStreamer.PollAndDispatchPageLoads(&outRecs), "Overflow poll");
                const auto stats = overflowStreamer.GetStats();
                ok &= Check(outRecs.size() == 64u && stats.TotalOverflowDroppedRequests == 32ull,
                            std::string(backendName) + " Sub-test 9: Expected 64 readbacks and 32 dropped overflows (got " +
                            std::to_string(outRecs.size()) + " recs, " +
                            std::to_string(stats.TotalOverflowDroppedRequests) + " dropped)");
                overflowStreamer.Shutdown();
            }
        }

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " [" << backendName
                  << "] Sub-test 9: Bounded GPU PageRequest deduplication & async readback ring\n";
        return ok;
    }

    bool TestSubtest10_EndToEndAsyncStreamingLoop(const char* backendName,
                                                  const std::filesystem::path& loosePath,
                                                  const std::filesystem::path& pkgPath,
                                                  const std::string& vpagVirtPath,
                                                  const std::vector<uint8_t>& referenceKitebin) {
        bool ok = true;
        std::string err;
        auto& device = RHI::RHIDevice::Get();

        // Extract reference uncompressed page payloads
        SectionedBinaryReader ktdcMem;
        ok &= Check(ktdcMem.Parse(referenceKitebin, "MESH", &err), "Parse reference KTDC");
        const KTDCSectionEntry* vpagSec = ktdcMem.FindSection("VPAG");
        VirtualGeometryPageData refVpag{};
        ok &= Check(vpagSec && VirtualGeometryPageBuilder::DeserializeVPAGSection(
                        std::span<const uint8_t>(referenceKitebin.data() + vpagSec->Offset64, static_cast<size_t>(vpagSec->Size64)),
                        refVpag, &err),
                    "Deserialize reference VPAG");

        std::vector<std::vector<uint8_t>> expectedPages(refVpag.Directory.PageCount());
        for (uint32_t p = 0u; p < refVpag.Directory.PageCount(); ++p) {
            ok &= Check(VirtualGeometryPageBuilder::DecodePagePayload(
                            refVpag.Directory, p, refVpag.PagePayloads[p], expectedPages[p], &err),
                        "Decode reference VPAG page");
        }

        auto runMode = [&](bool usePackaged) -> bool {
            bool modeOk = true;
            ScopedMountAndJobGuard guard;
            if (!JobSystem::IsInitialized()) {
                JobSystem::Init(8u);
                guard.ShutdownJobs = true;
            }
            VirtualGeometryStreamer streamer;
            VirtualGeometryStreamerDesc sDesc{};
            sDesc.PoolDesc.PoolBudgetBytes = 8ull * 1024ull * 1024ull; // 64 slots of 128 KB
            sDesc.MaxPageRequestsPerFrame = 256u;
            sDesc.ReadbackRingSlots = 3u;
            sDesc.MaxInFlightIOJobs = 8u;
            sDesc.MaxPageUploadsPerFrame = 4u;
            const bool initOk = streamer.Init(sDesc);
            modeOk &= Check(initOk,
                            std::string(backendName) + " Sub-test 10 Init: " + streamer.GetDiagnostic());
            if (!initOk || !streamer.IsValid()) {
                return false;
            }

            if (usePackaged) {
                modeOk &= Check(FileSystem::MountPackage(pkgPath), "Mount KTPK v2 for streaming loop");
                FileSystem::SetStrictPackageMode(true);
            }

            const std::filesystem::path assetPath = usePackaged
                ? std::filesystem::path(vpagVirtPath)
                : loosePath;
            uint32_t assetID = 0u;
            modeOk &= Check(streamer.RegisterStreamingAsset(assetPath, assetID, &err) && assetID != 0u,
                            std::string(backendName) + " RegisterStreamingAsset failed: " + err);

#if KITE_ENABLE_PROFILER
            ProfilerSession::Get().ClearHistory();
            ProfilerSession::Get().SetEnabled(true);
#endif

            const uint32_t totalPages = refVpag.Directory.PageCount();
            const uint64_t drainsBefore = device.GetQueueDrainCount();
            std::array<RHI::RHICompletionToken, 3> frameRingTokens{};
            RHI::RHICompletionToken lastTok{};
            bool converged = false;

            for (uint32_t frame = 0u; frame < 64u; ++frame) {
                if (frameRingTokens[frame % 3u]) {
                    device.WaitForCompletion(frameRingTokens[frame % 3u], 5000u);
                }
                if (streamer.GetStats().InFlightIOJobCount > 0u) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
#if KITE_ENABLE_PROFILER
                KITE_PROFILE_FRAME(frame);
#endif
                modeOk &= Check(streamer.PollAndDispatchPageLoads(), "PollAndDispatchPageLoads");

                RHI::RHICommandBuffer cmd;
                modeOk &= Check(cmd.Init() && cmd.Begin(), "Frame command begin");
                modeOk &= Check(streamer.RecordClearPageRequests(cmd, frame), "ClearPageRequests");

                // Inject GPU requests for all streaming pages still missing in the first couple of frames
                std::vector<GPUPageRequestRecord> batchReq;
                for (uint32_t p = refVpag.Directory.RootPageCount; p < totalPages; ++p) {
                    if (!streamer.IsPageResident(assetID, p)) {
                        batchReq.push_back(GPUPageRequestRecord{
                            assetID, p, 1000u + (totalPages - p) * 10u, frame
                        });
                    }
                }
                if (!batchReq.empty()) {
                    modeOk &= Check(streamer.RecordSyntheticPageRequestsForTest(cmd, batchReq, frame),
                                    "RecordSyntheticPageRequestsForTest");
                }
                modeOk &= Check(streamer.RecordCompactAndReadbackPageRequests(cmd, frame),
                                "RecordCompactAndReadbackPageRequests");
                modeOk &= Check(streamer.RecordPendingPageUploads(cmd), "RecordPendingPageUploads");
                modeOk &= Check(cmd.End(), "Frame command end");

                modeOk &= Check(cmd.Submit(), "Frame command submit");
                lastTok = device.GetLastSubmittedToken();
                streamer.StampFrameCompletion(lastTok);
                frameRingTokens[frame % 3u] = lastTok;

#if KITE_ENABLE_PROFILER
                ProfilerSession::Get().EndFrame();
#endif

                if (streamer.GetResidentPageCount() == totalPages) {
                    converged = true;
                    break;
                }
            }

            const uint64_t drainsDuringActive = device.GetQueueDrainCount();
            modeOk &= Check(drainsDuringActive == drainsBefore,
                            std::string(backendName) + " Sub-test 10: Expected 0 WaitIdle GPU drains during active streaming (got +" +
                            std::to_string(drainsDuringActive - drainsBefore) + ")");
            modeOk &= Check(converged,
                            std::string(backendName) + " Sub-test 10: Streaming failed to converge all " +
                            std::to_string(totalPages) + " pages in <= 64 frames (resident=" +
                            std::to_string(streamer.GetResidentPageCount()) + ")");

            device.WaitIdle();
            modeOk &= Check(!device.GetFirstError().has_value(),
                            std::string(backendName) + " Sub-test 10 must record 0 RHI errors");

            // Bit-exact VRAM readback verification for every single uploaded Root + Streaming page!
            for (uint32_t p = 0u; p < totalPages; ++p) {
                const uint16_t physSlot = streamer.GetPhysicalSlot(assetID, p);
                modeOk &= Check(physSlot != kVGInvalidPhysicalSlot,
                                "Page " + std::to_string(p) + " must hold valid physical slot");
                if (physSlot != kVGInvalidPhysicalSlot) {
                    std::vector<uint8_t> gpuBytes;
                    modeOk &= Check(streamer.ReadbackSlotBytesForTest(
                                        physSlot, static_cast<uint32_t>(expectedPages[p].size()), gpuBytes),
                                    "ReadbackSlotBytesForTest must succeed for page " + std::to_string(p));
                    modeOk &= Check(gpuBytes == expectedPages[p],
                                    std::string(backendName) + " VRAM slot contents for page " + std::to_string(p) +
                                    " must match decoded VPAG payload bit-identically");
                }
            }

#if KITE_ENABLE_PROFILER
            const auto profFrames = ProfilerSession::Get().GetRecentFrames(32u);
            bool sawScope = false;
            for (const auto& pf : profFrames) {
                for (const auto& sc : pf.Scopes) {
                    if (sc.Name && std::string_view(sc.Name).find("VirtualGeometryStreamer") != std::string_view::npos) {
                        sawScope = true;
                        break;
                    }
                }
                if (sawScope) break;
            }
            modeOk &= Check(sawScope, "KITE_PROFILE_SCOPE must capture VirtualGeometryStreamer zones");
            ProfilerSession::Get().SetEnabled(false);
            ProfilerSession::Get().ClearHistory();
#endif

            const auto midStats = streamer.GetStats();
            modeOk &= Check(midStats.ResidentPageCount == totalPages &&
                            midStats.PoolStats.AllocatedSlotCount == totalPages &&
                            midStats.TotalPagesUploaded == totalPages &&
                            midStats.PoolStats.ExternalFragmentationBytes == 0ull,
                            std::string(backendName) + " Sub-test 10 stats mismatch");

            modeOk &= Check(streamer.UnregisterStreamingAsset(assetID, lastTok),
                            "UnregisterStreamingAsset must succeed");
            device.WaitIdle();
            streamer.GetPool().ReclaimCompletedSlots();
            modeOk &= Check(streamer.GetResidentPageCount() == 0u &&
                            streamer.GetPool().GetStats().AllocatedSlotCount == 0u &&
                            MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::NaniteFixedSlotPagePool).CurrentBytes == 0ull,
                            std::string(backendName) + " Sub-test 10 cleanup must release all pool slots and telemetry");

            streamer.Shutdown();
            return modeOk;
        };

        ok &= runMode(false); // Loose .kitebin
        ok &= runMode(true);  // Mounted store-only KTPK v2 (StrictPackageMode=true)

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " [" << backendName
                  << "] Sub-test 10: End-to-end JobSystem + NRIStreamer VPAG upload parity (loose + KTPK v2)\n";
        return ok;
    }

    bool VerifyDAGCutWatertightOracle(const StaticClusterDAGData& dag,
                                      const std::vector<GPUStreamingCutOutput>& gpuCut,
                                      std::string& outErr) {
        const uint32_t nodeCount = static_cast<uint32_t>(dag.Nodes.size());
        std::vector<uint8_t> isSelected(nodeCount, 0u);
        for (const auto& rec : gpuCut) {
            if (rec.DAGNodeIndex >= nodeCount) {
                outErr = "Cut output node index out of range";
                return false;
            }
            if (isSelected[rec.DAGNodeIndex] != 0u) {
                outErr = "Duplicate node emitted in GPU streaming cut: " + std::to_string(rec.DAGNodeIndex);
                return false;
            }
            if (rec.ResultCode != 1u && rec.ResultCode != 2u) {
                outErr = "Invalid ResultCode in GPU streaming cut";
                return false;
            }
            if (rec.PhysicalSlot == kVGInvalidPhysicalSlot) {
                outErr = "Invalid PhysicalSlot emitted for resident cut node";
                return false;
            }
            isSelected[rec.DAGNodeIndex] = 1u;
        }

        // O(V + E) exact path-coverage DP from coarsest roots down to finest Level-0 leaves.
        std::vector<uint32_t> order(nodeCount);
        std::iota(order.begin(), order.end(), 0u);
        std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            if (dag.Nodes[a].Level != dag.Nodes[b].Level) return dag.Nodes[a].Level > dag.Nodes[b].Level;
            return a < b;
        });

        constexpr uint32_t kInf = 0x3FFFFFFFu;
        std::vector<uint32_t> minHits(nodeCount, kInf);
        std::vector<uint32_t> maxHits(nodeCount, 0u);
        std::vector<uint8_t> reachable(nodeCount, 0u);

        for (const uint32_t r : dag.RootNodeIndices) {
            const uint32_t h = isSelected[r] ? 1u : 0u;
            minHits[r] = h;
            maxHits[r] = h;
            reachable[r] = 1u;
        }

        for (const uint32_t u : order) {
            if (!reachable[u]) continue;
            const auto& un = dag.Nodes[u];
            if (un.ChildGroupIndex == kStaticClusterDAGInvalidIndex ||
                un.ChildGroupIndex >= dag.Groups.size()) {
                continue;
            }
            const auto& g = dag.Groups[un.ChildGroupIndex];
            for (uint32_t c = 0u; c < g.ChildCount; ++c) {
                const uint32_t v = dag.GroupChildNodes[g.ChildOffset + c];
                const uint32_t add = isSelected[v] ? 1u : 0u;
                const uint32_t lo = minHits[u] + add;
                const uint32_t hi = maxHits[u] + add;
                if (!reachable[v]) {
                    reachable[v] = 1u;
                    minHits[v] = lo;
                    maxHits[v] = hi;
                } else {
                    minHits[v] = (std::min)(minHits[v], lo);
                    maxHits[v] = (std::max)(maxHits[v], hi);
                }
            }
        }

        uint32_t checkedLeaves = 0u;
        for (uint32_t ni = 0u; ni < nodeCount; ++ni) {
            if (dag.Nodes[ni].ChildGroupIndex != kStaticClusterDAGInvalidIndex) continue;
            if (!reachable[ni]) {
                outErr = "Unreachable DAG leaf node " + std::to_string(ni);
                return false;
            }
            if (minHits[ni] != 1u || maxHits[ni] != 1u) {
                outErr = "DAG leaf " + std::to_string(ni) +
                         " broken path coverage (minHits=" + std::to_string(minHits[ni]) +
                         ", maxHits=" + std::to_string(maxHits[ni]) + ")";
                return false;
            }
            ++checkedLeaves;
        }
        return checkedLeaves > 0u;
    }

    bool TestSubtest11_DependencyGateAndAtomicGPUFixup(const char* backendName,
                                                        const std::filesystem::path& multiPagePath,
                                                        const VirtualGeometryPageData& multiVPAG) {
        bool ok = true;
        auto& device = RHI::RHIDevice::Get();
        const auto& dir = multiVPAG.Directory;
        const uint32_t rootCount = dir.RootPageCount;
        const uint32_t totalPages = dir.PageCount();

        // Pick a fine streaming page pFine having at least one non-root ancestor dependency page.
        uint32_t pFine = UINT32_MAX;
        std::unordered_set<uint32_t> ancestorsOfFine;
        for (uint32_t p = rootCount; p < totalPages; ++p) {
            const auto& pDesc = dir.PageDescs[p];
            for (uint32_t di = 0u; di < pDesc.DependencyCount; ++di) {
                const uint16_t dep = dir.DependencyPageIndices[pDesc.FirstDependencyIndex + di];
                if (dep >= rootCount) {
                    pFine = p;
                    break;
                }
            }
            if (pFine != UINT32_MAX) break;
        }
        ok &= Check(pFine != UINT32_MAX,
                    std::string(backendName) + " Sub-test 11: Expected multi-hop dependency page in multi-page VPAG");
        if (pFine == UINT32_MAX) return false;

        std::vector<uint32_t> stack{ pFine };
        while (!stack.empty()) {
            const uint32_t cur = stack.back();
            stack.pop_back();
            const auto& pDesc = dir.PageDescs[cur];
            for (uint32_t di = 0u; di < pDesc.DependencyCount; ++di) {
                const uint16_t dep = dir.DependencyPageIndices[pDesc.FirstDependencyIndex + di];
                if (dep >= rootCount && ancestorsOfFine.insert(dep).second) {
                    stack.push_back(dep);
                }
            }
        }
        ok &= Check(!ancestorsOfFine.empty(), "Sub-test 11: pFine must have >= 1 non-root ancestor");

        ScopedMountAndJobGuard guard;
        if (!JobSystem::IsInitialized()) {
            JobSystem::Init(8u);
            guard.ShutdownJobs = true;
        }

        VirtualGeometryStreamer streamer;
        VirtualGeometryStreamerDesc sDesc{};
        sDesc.PoolDesc.PoolBudgetBytes = 8ull * 1024ull * 1024ull;
        sDesc.MaxPageRequestsPerFrame = 256u;
        sDesc.ReadbackRingSlots = 3u;
        sDesc.MaxPageUploadsPerFrame = 8u;
        sDesc.EnableAutoDependencyRequests = false;
        std::string err;
        ok &= Check(streamer.Init(sDesc), std::string(backendName) + " Sub-test 11 Init: " + streamer.GetDiagnostic());
        if (!streamer.IsValid()) return false;

        uint32_t assetID = 0u;
        ok &= Check(streamer.RegisterStreamingAsset(multiPagePath, assetID, &err),
                    std::string(backendName) + " Sub-test 11 Register failed: " + err);

        std::array<RHI::RHICompletionToken, 3> frameTokens{};
        auto pumpOneFrame = [&](uint32_t frameIdx) -> bool {
            if (frameTokens[frameIdx % 3u]) {
                device.WaitForCompletion(frameTokens[frameIdx % 3u], 5000u);
            }
            if (streamer.GetStats().InFlightIOJobCount > 0u) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (!streamer.PollAndDispatchPageLoads()) return false;
            RHI::RHICommandBuffer cmd;
            if (!cmd.Init() || !cmd.Begin()) return false;
            if (!streamer.RecordClearPageRequests(cmd, frameIdx) ||
                !streamer.RecordCompactAndReadbackPageRequests(cmd, frameIdx) ||
                !streamer.RecordPendingPageUploads(cmd) ||
                !cmd.End() || !cmd.Submit()) {
                return false;
            }
            const RHI::RHICompletionToken tok = device.GetLastSubmittedToken();
            streamer.StampFrameCompletion(tok);
            frameTokens[frameIdx % 3u] = tok;
            return true;
        };

        // Step A: request ONLY pFine while its non-root ancestors are missing -> must upload then HOLD!
        GPUPageRequestRecord fineReq{ assetID, pFine, 1000u, 0u };
        streamer.SubmitManualPageRequests({ &fineReq, 1u });

        uint32_t frame = 0u;
        bool sawHolding = false;
        for (; frame < 24u; ++frame) {
            ok &= Check(pumpOneFrame(frame), "Sub-test 11 Step A frame failed");
            if (streamer.IsPageWaitingDependencies(assetID, pFine)) {
                sawHolding = true;
                break;
            }
        }
        // Pump 1 extra frame so TotalDependencyHolds records at least 1 hold cycle and GPU tables are patched cleanly.
        ok &= Check(pumpOneFrame(++frame), "Sub-test 11 hold verification frame failed");

        const auto holdStats = streamer.GetStats();
        ok &= Check(sawHolding, std::string(backendName) + " Sub-test 11: pFine must enter UploadedWaitingDeps");
        ok &= Check(!streamer.IsPageResident(assetID, pFine),
                    std::string(backendName) + " Sub-test 11: pFine must NOT become Resident before ancestors");
        ok &= Check(holdStats.TotalDependencyHolds > 0ull,
                    std::string(backendName) + " Sub-test 11: TotalDependencyHolds must increment");

        std::vector<GPUPageTableEntry> gpuPT;
        std::vector<uint32_t> gpuGM;
        const uint32_t groupBitBase = streamer.GetAssetGroupBitBase(assetID);
        const uint32_t wordStart = groupBitBase / 32u;
        auto checkGroupBit = [&](uint32_t localGroup) -> bool {
            const uint32_t globalBit = groupBitBase + localGroup;
            const uint32_t wIdx = (globalBit / 32u) - wordStart;
            const uint32_t bit = globalBit & 31u;
            return wIdx < gpuGM.size() && ((gpuGM[wIdx] & (1u << bit)) != 0u);
        };

        ok &= Check(streamer.ReadbackPageTableAndGroupMaskForTest(assetID, gpuPT, gpuGM),
                    "Sub-test 11 GPU PageTable readback failed (hold phase)");
        ok &= Check((gpuPT[pFine].PhysicalSlotAndFlags & kVGPageTableFlagResident) == 0u,
                    std::string(backendName) + " Sub-test 11 GPU PageTable[pFine] must NOT be resident while waiting deps");
        for (uint32_t gi = 0u; gi < dir.GroupPageMap.size(); ++gi) {
            if (dir.GroupPageMap[gi].ChildPageIndex == pFine) {
                ok &= Check(!checkGroupBit(gi),
                            std::string(backendName) + " Sub-test 11 GPU GroupResidencyMask must NOT enable pFine group yet");
            }
        }

        // Step B: supply missing ancestors -> pFine must activate cleanly and patch GPU PageTable + GroupResidencyMask!
        std::vector<GPUPageRequestRecord> ancReqs;
        for (const uint32_t ap : ancestorsOfFine) {
            ancReqs.push_back(GPUPageRequestRecord{ assetID, ap, 2000u, frame });
        }
        streamer.SubmitManualPageRequests(ancReqs);

        bool fineActivated = false;
        for (uint32_t step = 0u; step < 32u; ++step) {
            ok &= Check(pumpOneFrame(++frame), "Sub-test 11 Step B frame failed");
            if (streamer.IsPageResident(assetID, pFine)) {
                fineActivated = true;
                break;
            }
        }
        ok &= Check(pumpOneFrame(++frame), "Sub-test 11 flush fixup frame failed");
        ok &= Check(fineActivated, std::string(backendName) + " Sub-test 11: pFine must activate once ancestors are Resident");
        for (const uint32_t ap : ancestorsOfFine) {
            ok &= Check(streamer.IsPageResident(assetID, ap), "Ancestor page must be Resident");
        }

        ok &= Check(streamer.ReadbackPageTableAndGroupMaskForTest(assetID, gpuPT, gpuGM),
                    "Sub-test 11 GPU PageTable readback failed (active phase)");
        for (uint32_t p = 0u; p < totalPages; ++p) {
            const bool cpuRes = streamer.IsPageResident(assetID, p);
            const bool gpuRes = (gpuPT[p].PhysicalSlotAndFlags & kVGPageTableFlagResident) != 0u;
            ok &= Check(cpuRes == gpuRes, "GPU PageTable residency mismatch for page " + std::to_string(p));
            if (cpuRes) {
                const uint16_t slot = streamer.GetPhysicalSlot(assetID, p);
                ok &= Check((gpuPT[p].PhysicalSlotAndFlags & kVGPageTableSlotMask) == slot &&
                            gpuPT[p].PageByteOffset == static_cast<uint32_t>(slot) * kVGPhysicalSlotBytes &&
                            gpuPT[p].AssetRuntimeID == assetID &&
                            gpuPT[p].Generation >= 1u,
                            "GPU PageTable slot/offset/ID/generation mismatch");
            }
        }
        for (uint32_t gi = 0u; gi < dir.GroupPageMap.size(); ++gi) {
            const bool expectBit = streamer.IsPageResident(assetID, dir.GroupPageMap[gi].ChildPageIndex);
            ok &= Check(checkGroupBit(gi) == expectBit,
                        "GPU GroupResidencyMask bit mismatch for group " + std::to_string(gi));
        }

        device.WaitIdle();
        streamer.Shutdown();
        std::cout << (ok ? "[PASS]" : "[FAIL]") << " [" << backendName
                  << "] Sub-test 11: Dependency gate + atomic GPU PageTable/GroupMask fixup (holds="
                  << holdStats.TotalDependencyHolds << ")\n";
        return ok;
    }

    bool TestSubtest12_WeightedLRUEvictionAndTopologyClosure(const char* backendName,
                                                             const std::filesystem::path& multiPagePath,
                                                             const VirtualGeometryPageData& multiVPAG) {
        bool ok = true;
        auto& device = RHI::RHIDevice::Get();
        const auto& dir = multiVPAG.Directory;
        const uint32_t rootCount = dir.RootPageCount;
        const uint32_t totalPages = dir.PageCount();
        const uint32_t tightSlots = rootCount + 4u;
        ok &= Check(totalPages >= tightSlots + 4u, "Sub-test 12 requires multi-page asset > tightSlots + 3");

        // Find one direct child of Root(s) so it needs no non-root dependency slots to stay hot in 1 slot.
        uint32_t hotDirectChild = UINT32_MAX;
        std::vector<uint32_t> directChildrenOfRoot;
        for (uint32_t p = rootCount; p < totalPages; ++p) {
            const auto& pDesc = dir.PageDescs[p];
            bool onlyRootDeps = true;
            for (uint32_t di = 0u; di < pDesc.DependencyCount; ++di) {
                if (dir.DependencyPageIndices[pDesc.FirstDependencyIndex + di] >= rootCount) {
                    onlyRootDeps = false;
                    break;
                }
            }
            if (onlyRootDeps) {
                directChildrenOfRoot.push_back(p);
                if (hotDirectChild == UINT32_MAX) hotDirectChild = p;
            }
        }
        ok &= Check(hotDirectChild != UINT32_MAX, "Expected direct child page of Root");

        ScopedMountAndJobGuard guard;
        if (!JobSystem::IsInitialized()) {
            JobSystem::Init(8u);
            guard.ShutdownJobs = true;
        }

        VirtualGeometryStreamer streamer;
        VirtualGeometryStreamerDesc sDesc{};
        sDesc.PoolDesc.PoolBudgetBytes = static_cast<uint64_t>(tightSlots) * kVGPhysicalSlotBytes;
        sDesc.MaxPageRequestsPerFrame = 256u;
        sDesc.ReadbackRingSlots = 3u;
        sDesc.MaxPageUploadsPerFrame = 2u;
        sDesc.EnableAutoDependencyRequests = true;
        std::string err;
        ok &= Check(streamer.Init(sDesc), std::string(backendName) + " Sub-test 12 Init: " + streamer.GetDiagnostic());
        if (!streamer.IsValid()) return false;

        uint32_t assetID = 0u;
        ok &= Check(streamer.RegisterStreamingAsset(multiPagePath, assetID, &err), "Sub-test 12 Register failed");

        const uint64_t drainsBefore = device.GetQueueDrainCount();
        std::array<RHI::RHICompletionToken, 3> frameTokens{};
        bool hotLoaded = false;

        for (uint32_t frame = 0u; frame < 48u; ++frame) {
            if (frameTokens[frame % 3u]) {
                device.WaitForCompletion(frameTokens[frame % 3u], 5000u);
            }
            if (streamer.GetStats().InFlightIOJobCount > 0u) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            ok &= Check(streamer.PollAndDispatchPageLoads(), "Sub-test 12 poll");

            // Keep hotDirectChild pinned warm with high weight, while rotating requests across other pages.
            if (frame < 12u) {
                GPUPageRequestRecord reqHot{ assetID, hotDirectChild, 50000u, frame };
                streamer.SubmitManualPageRequests({ &reqHot, 1u });
            } else {
                streamer.TouchPageForTest(assetID, hotDirectChild, 50000u, frame);
                const uint32_t rotPage = rootCount + ((frame - 12u) % (totalPages - rootCount));
                if (rotPage != hotDirectChild) {
                    GPUPageRequestRecord reqRot{ assetID, rotPage, 200u + frame, frame };
                    streamer.SubmitManualPageRequests({ &reqRot, 1u });
                }
            }

            RHI::RHICommandBuffer cmd;
            ok &= Check(cmd.Init() && cmd.Begin() &&
                        streamer.RecordClearPageRequests(cmd, frame) &&
                        streamer.RecordCompactAndReadbackPageRequests(cmd, frame) &&
                        streamer.RecordPendingPageUploads(cmd) &&
                        cmd.End() && cmd.Submit(),
                        "Sub-test 12 frame recording/submit");
            const RHI::RHICompletionToken tok = device.GetLastSubmittedToken();
            streamer.StampFrameCompletion(tok);
            frameTokens[frame % 3u] = tok;

            if (streamer.IsPageResident(assetID, hotDirectChild)) {
                hotLoaded = true;
            }

            // Verify pool cap, 0 fragmentation, Root residency, and topological closure on EVERY frame!
            const auto st = streamer.GetStats();
            ok &= Check(st.PoolStats.AllocatedSlotCount <= tightSlots &&
                        st.PoolStats.ExternalFragmentationBytes == 0ull,
                        std::string(backendName) + " Sub-test 12 pool cap/fragmentation invariant violated");
            if (frame >= 4u) {
                for (uint32_t r = 0u; r < rootCount; ++r) {
                    ok &= Check(streamer.IsPageResident(assetID, r),
                                std::string(backendName) + " Sub-test 12 Root page must NEVER be evicted");
                }
            }
            for (uint32_t p = 0u; p < totalPages; ++p) {
                if (!streamer.IsPageResident(assetID, p)) continue;
                const auto& pDesc = dir.PageDescs[p];
                for (uint32_t di = 0u; di < pDesc.DependencyCount; ++di) {
                    const uint16_t dep = dir.DependencyPageIndices[pDesc.FirstDependencyIndex + di];
                    ok &= Check(streamer.IsPageResident(assetID, dep),
                                std::string(backendName) + " Sub-test 12 Topological closure violated: resident " +
                                std::to_string(p) + " has non-resident dep " + std::to_string(dep));
                }
            }
        }

        const uint64_t drainsDuringActive = device.GetQueueDrainCount();
        ok &= Check(drainsDuringActive == drainsBefore,
                    std::string(backendName) + " Sub-test 12: Expected 0 WaitIdle GPU drains during LRU eviction");

        const auto endStats = streamer.GetStats();
        ok &= Check(endStats.TotalPagesEvicted > 0ull,
                    std::string(backendName) + " Sub-test 12: Expected TotalPagesEvicted > 0 under tight budget (slots=" +
                    std::to_string(endStats.PoolStats.AllocatedSlotCount) + "/" + std::to_string(endStats.PoolStats.TotalSlotCount) +
                    ", res=" + std::to_string(endStats.ResidentPageCount) +
                    ", waitDeps=" + std::to_string(endStats.WaitingDependencyPageCount) +
                    ", req=" + std::to_string(endStats.TotalPagesRequested) +
                    ", dec=" + std::to_string(endStats.TotalPagesDecoded) +
                    ", up=" + std::to_string(endStats.TotalPagesUploaded) + ")");
        ok &= Check(hotLoaded && streamer.IsPageResident(assetID, hotDirectChild),
                    std::string(backendName) + " Sub-test 12: Hot high-priority page must survive weighted LRU eviction");

        device.WaitIdle();
        std::vector<GPUPageTableEntry> gpuPT;
        std::vector<uint32_t> gpuGM;
        ok &= Check(streamer.ReadbackPageTableAndGroupMaskForTest(assetID, gpuPT, gpuGM),
                    "Sub-test 12 final GPU readback");
        const uint32_t groupBitBase = streamer.GetAssetGroupBitBase(assetID);
        const uint32_t wordStart = groupBitBase / 32u;
        for (uint32_t p = 0u; p < totalPages; ++p) {
            const bool cpuRes = streamer.IsPageResident(assetID, p);
            const bool gpuRes = (gpuPT[p].PhysicalSlotAndFlags & kVGPageTableFlagResident) != 0u;
            ok &= Check(cpuRes == gpuRes,
                        std::string(backendName) + " Sub-test 12 GPU PageTable residency mismatch after LRU eviction");
        }
        for (uint32_t gi = 0u; gi < dir.GroupPageMap.size(); ++gi) {
            const bool expectBit = streamer.IsPageResident(assetID, dir.GroupPageMap[gi].ChildPageIndex);
            const uint32_t globalBit = groupBitBase + gi;
            const bool gpuBit = ((gpuGM[(globalBit / 32u) - wordStart] & (1u << (globalBit & 31u))) != 0u);
            ok &= Check(gpuBit == expectBit,
                        std::string(backendName) + " Sub-test 12 GPU GroupMask stale/missing bit for group " + std::to_string(gi));
        }

        streamer.Shutdown();
        std::cout << (ok ? "[PASS]" : "[FAIL]") << " [" << backendName
                  << "] Sub-test 12: Weighted LRU eviction + topological closure (evicted="
                  << endStats.TotalPagesEvicted << ")\n";
        return ok;
    }

    bool TestSubtest13_GPUWatertightCutAndAncestorFallback(const char* backendName,
                                                            const std::filesystem::path& multiPagePath,
                                                            const StaticClusterDAGData& multiDAG,
                                                            const VirtualGeometryPageData& multiVPAG) {
        bool ok = true;
        auto& device = RHI::RHIDevice::Get();
        const auto& dir = multiVPAG.Directory;
        const uint32_t rootCount = dir.RootPageCount;
        const uint32_t totalPages = dir.PageCount();

        ScopedMountAndJobGuard guard;
        if (!JobSystem::IsInitialized()) {
            JobSystem::Init(8u);
            guard.ShutdownJobs = true;
        }

        auto buildGPUNodes = [&](uint32_t assetID, uint32_t groupBitBase) {
            std::vector<GPUStreamingNodeDesc> nodes(multiDAG.Nodes.size());
            for (size_t ni = 0u; ni < multiDAG.Nodes.size(); ++ni) {
                const auto& n = multiDAG.Nodes[ni];
                GPUStreamingNodeDesc d{};
                d.ParentGroupIndex = (n.ParentGroupIndex == kStaticClusterDAGInvalidIndex) ? 0xFFFFFFFFu : n.ParentGroupIndex;
                d.ChildGroupIndex = (n.ChildGroupIndex == kStaticClusterDAGInvalidIndex) ? 0xFFFFFFFFu : n.ChildGroupIndex;
                d.OwnPageIndex = dir.ClusterPageMap[ni].PageIndex;
                d.ChildPageIndex = (n.ChildGroupIndex != kStaticClusterDAGInvalidIndex &&
                                    n.ChildGroupIndex < dir.GroupPageMap.size())
                    ? dir.GroupPageMap[n.ChildGroupIndex].ChildPageIndex
                    : 0xFFFFu;
                d.LevelAndFlags = (n.Level & 0xFFFFu) | ((d.OwnPageIndex < rootCount) ? (1u << 16u) : 0u);
                d.SelfError = n.SelfError;
                d.ParentError = n.ParentError;
                d.AssetRuntimeID = assetID;
                d.GroupBitBase = groupBitBase;
                nodes[ni] = d;
            }
            return nodes;
        };

        auto runBudgetPhase = [&](bool tightBudgetPhase) -> bool {
            bool phaseOk = true;
            const uint32_t poolSlots = tightBudgetPhase ? (rootCount + 6u) : 64u;
            VirtualGeometryStreamer streamer;
            VirtualGeometryStreamerDesc sDesc{};
            sDesc.PoolDesc.PoolBudgetBytes = static_cast<uint64_t>(poolSlots) * kVGPhysicalSlotBytes;
            sDesc.MaxPageRequestsPerFrame = 256u;
            sDesc.ReadbackRingSlots = 3u;
            sDesc.MaxPageUploadsPerFrame = tightBudgetPhase ? 2u : 4u;
            sDesc.EnableAutoDependencyRequests = true;
            phaseOk &= Check(streamer.Init(sDesc), std::string(backendName) + " Sub-test 13 Init");
            if (!streamer.IsValid()) return false;

            std::string err;
            uint32_t assetID = 0u;
            phaseOk &= Check(streamer.RegisterStreamingAsset(multiPagePath, assetID, &err),
                             "Sub-test 13 Register failed: " + err);
            const std::vector<GPUStreamingNodeDesc> gpuNodes =
                buildGPUNodes(assetID, streamer.GetAssetGroupBitBase(assetID));

            // Upload Root Page(s) into VRAM cleanly over initial bootstrap frames.
            const uint64_t drainsBefore = device.GetQueueDrainCount();
            std::array<RHI::RHICompletionToken, 3> frameTokens{};
            uint32_t frame = 0u;
            for (; frame < 8u; ++frame) {
                if (frameTokens[frame % 3u]) {
                    device.WaitForCompletion(frameTokens[frame % 3u], 5000u);
                }
                phaseOk &= Check(streamer.PollAndDispatchPageLoads(), "Sub-test 13 boot poll");
                RHI::RHICommandBuffer cmd;
                phaseOk &= Check(cmd.Init() && cmd.Begin() &&
                                 streamer.RecordClearPageRequests(cmd, frame) &&
                                 streamer.RecordCompactAndReadbackPageRequests(cmd, frame) &&
                                 streamer.RecordPendingPageUploads(cmd) &&
                                 cmd.End() && cmd.Submit(),
                                 "Sub-test 13 boot frame");
                const RHI::RHICompletionToken tok = device.GetLastSubmittedToken();
                streamer.StampFrameCompletion(tok);
                frameTokens[frame % 3u] = tok;
                if (streamer.GetResidentPageCount() >= rootCount) {
                    // Pump one more frame for CSApplyPageFixups when Root just finished uploading.
                    const uint32_t fNext = ++frame;
                    if (frameTokens[fNext % 3u]) {
                        device.WaitForCompletion(frameTokens[fNext % 3u], 5000u);
                    }
                    RHI::RHICommandBuffer fxCmd;
                    phaseOk &= Check(fxCmd.Init() && fxCmd.Begin() &&
                                     streamer.RecordApplyPageFixups(fxCmd) &&
                                     fxCmd.End() && fxCmd.Submit(),
                                     "Sub-test 13 root fixup flush");
                    const RHI::RHICompletionToken fxTok = device.GetLastSubmittedToken();
                    streamer.StampFrameCompletion(fxTok);
                    frameTokens[fNext % 3u] = fxTok;
                    device.WaitForCompletion(fxTok, 5000u);
                    break;
                }
            }
            phaseOk &= Check(streamer.GetResidentPageCount() >= rootCount,
                             "Sub-test 13 Root Page(s) must become resident cleanly");

            bool sawFallback = false;
            bool sawConvergedExact = false;
            const uint32_t simFrames = tightBudgetPhase ? 28u : 48u;
            const float rootMaxSelfError = multiDAG.Nodes[multiDAG.RootNodeIndices.front()].SelfError;

            for (uint32_t s = 0u; s < simFrames; ++s) {
                const uint32_t curFrame = ++frame;
                if (frameTokens[curFrame % 3u]) {
                    device.WaitForCompletion(frameTokens[curFrame % 3u], 5000u);
                }
                if (streamer.GetStats().InFlightIOJobCount > 0u) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                phaseOk &= Check(streamer.PollAndDispatchPageLoads(), "Sub-test 13 loop poll");

                // On tight budget, sweep errorThreshold from coarse to fine and add extra requests to force LRU rotation.
                float errorThreshold = 0.0f;
                if (tightBudgetPhase && s >= 10u && s < 20u) {
                    errorThreshold = rootMaxSelfError * 0.25f;
                }

                RHI::RHICommandBuffer cmd;
                phaseOk &= Check(cmd.Init() && cmd.Begin() &&
                                 streamer.RecordClearPageRequests(cmd, curFrame) &&
                                 streamer.RecordEvaluateStreamingCutForTest(cmd, assetID, gpuNodes, errorThreshold, curFrame) &&
                                 streamer.RecordCompactAndReadbackPageRequests(cmd, curFrame) &&
                                 streamer.RecordPendingPageUploads(cmd) &&
                                 cmd.End() && cmd.Submit(),
                                 "Sub-test 13 loop frame");
                const RHI::RHICompletionToken tok = device.GetLastSubmittedToken();
                streamer.StampFrameCompletion(tok);
                frameTokens[curFrame % 3u] = tok;

                // Wait for just this frame's completion token (still 0 WaitIdle() calls!) and verify the GPU cut oracle.
                device.WaitForCompletion(tok, 5000u);
                std::vector<GPUStreamingCutOutput> cutOut;
                std::array<uint32_t, 4> cutCnt{};
                phaseOk &= Check(streamer.ReadbackStreamingCutOutputsForTest(cutOut, cutCnt),
                                 "ReadbackStreamingCutOutputsForTest");

                if (cutCnt[2] > 0u) sawFallback = true;
                if (cutCnt[1] > 0u && cutCnt[2] == 0u && streamer.GetResidentPageCount() == totalPages) {
                    sawConvergedExact = true;
                }

                phaseOk &= Check(cutCnt[0] > 0u && cutCnt[0] == (cutCnt[1] + cutCnt[2]) && cutCnt[3] == 0u,
                                 std::string(backendName) + " Sub-test 13 cut output counter invariant failed");

                std::string oracleErr;
                phaseOk &= Check(VerifyDAGCutWatertightOracle(multiDAG, cutOut, oracleErr),
                                 std::string(backendName) + " Sub-test 13 (" +
                                 (tightBudgetPhase ? "tight" : "generous") + ") frame " + std::to_string(s) +
                                 " Oracle FAILED: " + oracleErr);

                if (tightBudgetPhase) {
                    const auto st = streamer.GetStats();
                    phaseOk &= Check(st.PoolStats.AllocatedSlotCount <= poolSlots,
                                     "Tight phase must never exceed poolSlots");
                }

                if (!tightBudgetPhase && sawConvergedExact) {
                    break;
                }
            }

            const uint64_t drainsAfter = device.GetQueueDrainCount();
            phaseOk &= Check(drainsAfter == drainsBefore,
                             std::string(backendName) + " Sub-test 13: Zero WaitIdle GPU drains allowed");
            phaseOk &= Check(sawFallback,
                             std::string(backendName) + " Sub-test 13: Expected FallbackCount > 0 while streaming/evicting");
            if (!tightBudgetPhase) {
                phaseOk &= Check(sawConvergedExact,
                                 std::string(backendName) + " Sub-test 13: Generous budget failed to converge to Exact cut");
            } else {
                const auto st = streamer.GetStats();
                phaseOk &= Check(st.TotalPagesEvicted > 0ull,
                                 std::string(backendName) + " Sub-test 13: Tight phase expected LRU evictions > 0 (slots=" +
                                 std::to_string(st.PoolStats.AllocatedSlotCount) + "/" + std::to_string(st.PoolStats.TotalSlotCount) +
                                 ", res=" + std::to_string(st.ResidentPageCount) +
                                 ", waitDeps=" + std::to_string(st.WaitingDependencyPageCount) +
                                 ", req=" + std::to_string(st.TotalPagesRequested) +
                                 ", dec=" + std::to_string(st.TotalPagesDecoded) +
                                 ", up=" + std::to_string(st.TotalPagesUploaded) + ")");
            }

            device.WaitIdle();
            streamer.Shutdown();
            return phaseOk;
        };

        ok &= runBudgetPhase(false); // Generous budget: Root -> fallback -> full exact convergence
        ok &= runBudgetPhase(true);  // Tight LRU budget: continuous eviction & watertight coarse fallback

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " [" << backendName
                  << "] Sub-test 13: GPU DAG cut watertight oracle + ancestor fallback (generous + tight LRU)\n";
        return ok;
    }

    bool TestSubtest14_PoolCapsAndFlyThroughStress(const char* backendName,
                                                   const std::filesystem::path& workDir,
                                                   const std::filesystem::path& stressPkgPath,
                                                   const std::filesystem::path& flyLoose0,
                                                   const std::filesystem::path& flyLoose1,
                                                   const StaticClusterDAGData& multiDAG,
                                                   const VirtualGeometryPageData& multiVPAG) {
        (void)workDir;
        bool ok = true;
        auto& device = RHI::RHIDevice::Get();
        auto& telemetry = MemoryTelemetryRegistry::Get();
        const auto& dir = multiVPAG.Directory;
        const uint32_t rootCount = dir.RootPageCount;
        const uint32_t totalPages = dir.PageCount();

        ScopedMountAndJobGuard guard;
        if (!JobSystem::IsInitialized()) {
            JobSystem::Init(8u);
            guard.ShutdownJobs = true;
        }

        // Part A: Verify exact 32 MB (256 slots) & 64 MB (512 slots) pool caps + strict KTPK v2 convergence under 32 MB.
        {
            for (const uint64_t capMB : { 32ull, 64ull }) {
                FixedSlotPagePool capPool;
                FixedSlotPagePoolDesc capDesc{};
                capDesc.PoolBudgetBytes = capMB * 1024ull * 1024ull;
                capDesc.SlotSizeBytes = kVGPhysicalSlotBytes;
                capDesc.DebugName = "CapPool_" + std::to_string(capMB) + "MB";
                ok &= Check(capPool.Init(capDesc),
                            std::string(backendName) + " Sub-test 14A: FixedSlotPagePool " + std::to_string(capMB) + "MB init");
                const auto capStats = capPool.GetStats();
                const uint32_t expectedSlots = static_cast<uint32_t>((capMB * 1024ull * 1024ull) / kVGPhysicalSlotBytes);
                ok &= Check(capStats.TotalSlotCount == expectedSlots &&
                            capStats.CapacityBytes == capMB * 1024ull * 1024ull &&
                            capStats.ExternalFragmentationBytes == 0ull,
                            std::string(backendName) + " Sub-test 14A: Cap pool slot/fragmentation invariant");

                std::vector<uint16_t> slots;
                for (uint32_t i = 0u; i < 8u; ++i) {
                    uint16_t s = 0u;
                    ok &= Check(capPool.AllocateSlot(s, i == 0u), "Sub-test 14A AllocateSlot");
                    slots.push_back(s);
                }
                const auto activeStats = capPool.GetStats();
                ok &= Check(activeStats.UsedBytes <= activeStats.CapacityBytes &&
                            telemetry.GetDomainStats(MemoryDomain::NaniteFixedSlotPagePool).CurrentBytes == activeStats.UsedBytes,
                            std::string(backendName) + " Sub-test 14A: M24 telemetry parity");
                for (uint16_t s : slots) {
                    capPool.RetireSlot(s, {});
                }
                capPool.Shutdown();
                device.WaitIdle();
                ok &= Check(telemetry.GetDomainStats(MemoryDomain::NaniteFixedSlotPagePool).CurrentBytes == 0ull,
                            std::string(backendName) + " Sub-test 14A: telemetry must return to 0 after cap pool shutdown");
            }

            // 32 MB streamer convergence test under strict KTPK v2 mode
            VirtualGeometryStreamer capStreamer;
            VirtualGeometryStreamerDesc sDesc{};
            sDesc.PoolDesc.PoolBudgetBytes = 32ull * 1024ull * 1024ull;
            sDesc.MaxPageRequestsPerFrame = 256u;
            sDesc.ReadbackRingSlots = 3u;
            sDesc.MaxPageUploadsPerFrame = 4u;
            sDesc.MaxInFlightIOJobs = 8u;
            ok &= Check(capStreamer.Init(sDesc), std::string(backendName) + " Sub-test 14A 32MB streamer Init");
            if (capStreamer.IsValid()) {
                ok &= Check(FileSystem::MountPackage(stressPkgPath), "Sub-test 14A mount KTPK");
                FileSystem::SetStrictPackageMode(true);

                std::string err;
                uint32_t ktpkAsset = 0u;
                ok &= Check(capStreamer.RegisterStreamingAsset("assets/meshes/fly_ktpk_0.kitebin", ktpkAsset, &err),
                            "Sub-test 14A strict KTPK register: " + err);

                const uint64_t drainsBefore = device.GetQueueDrainCount();
                std::array<RHI::RHICompletionToken, 3> frameTokens{};
                bool converged = false;
                for (uint32_t frame = 0u; frame < 48u; ++frame) {
                    if (frameTokens[frame % 3u]) {
                        device.WaitForCompletion(frameTokens[frame % 3u], 5000u);
                    }
                    if (capStreamer.GetStats().InFlightIOJobCount > 0u) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    ok &= Check(capStreamer.PollAndDispatchPageLoads(), "Sub-test 14A poll");

                    std::vector<GPUPageRequestRecord> batchReq;
                    for (uint32_t p = rootCount; p < totalPages; ++p) {
                        if (!capStreamer.IsPageResident(ktpkAsset, p)) {
                            batchReq.push_back({ ktpkAsset, p, 2000u + (totalPages - p), frame });
                        }
                    }
                    RHI::RHICommandBuffer cmd;
                    ok &= Check(cmd.Init() && cmd.Begin() &&
                                capStreamer.RecordClearPageRequests(cmd, frame),
                                "Sub-test 14A cmd begin/clear");
                    if (!batchReq.empty()) {
                        ok &= Check(capStreamer.RecordSyntheticPageRequestsForTest(cmd, batchReq, frame),
                                    "Sub-test 14A synth req");
                    }
                    ok &= Check(capStreamer.RecordCompactAndReadbackPageRequests(cmd, frame) &&
                                capStreamer.RecordPendingPageUploads(cmd) &&
                                cmd.End() && cmd.Submit(),
                                "Sub-test 14A submit");
                    const RHI::RHICompletionToken tok = device.GetLastSubmittedToken();
                    capStreamer.StampFrameCompletion(tok);
                    frameTokens[frame % 3u] = tok;

                    const auto st = capStreamer.GetStats();
                    ok &= Check(st.PoolStats.UsedBytes <= 32ull * 1024ull * 1024ull,
                                "Sub-test 14A 32MB streamer pool cap violated");
                    if (capStreamer.GetResidentPageCount() == totalPages) {
                        converged = true;
                        break;
                    }
                }
                ok &= Check(converged, std::string(backendName) + " Sub-test 14A: 32MB strict KTPK failed to converge in <= 48 frames");
                ok &= Check(device.GetQueueDrainCount() == drainsBefore,
                            std::string(backendName) + " Sub-test 14A: expected 0 WaitIdle drains");

                device.WaitIdle();
                capStreamer.Shutdown();
                FileSystem::SetStrictPackageMode(false);
                FileSystem::UnmountPackage();
            }
        }

        // Part B: 4-asset rapid camera fly-through under tight overcommitted budget (Loose + KTPK v2 concurrently)
        {
            ok &= Check(FileSystem::MountPackage(stressPkgPath), "Sub-test 14B mount KTPK");
            FileSystem::SetStrictPackageMode(false);

            const uint32_t poolSlots = 4u * rootCount + (totalPages - rootCount) + 4u; // ~30% of combined 4-asset pages
            VirtualGeometryStreamer streamer;
            VirtualGeometryStreamerDesc sDesc{};
            sDesc.PoolDesc.PoolBudgetBytes = static_cast<uint64_t>(poolSlots) * kVGPhysicalSlotBytes;
            sDesc.MaxPageRequestsPerFrame = 512u;
            sDesc.ReadbackRingSlots = 3u;
            sDesc.MaxPageUploadsPerFrame = 8u;
            sDesc.MaxInFlightIOJobs = 16u;
            sDesc.EnableAutoDependencyRequests = true;
            ok &= Check(streamer.Init(sDesc), std::string(backendName) + " Sub-test 14B Init: " + streamer.GetDiagnostic());
            if (!streamer.IsValid()) return false;

            const std::array<std::filesystem::path, 4> assetPaths = {
                flyLoose0,
                flyLoose1,
                std::filesystem::path("assets/meshes/fly_ktpk_0.kitebin"),
                std::filesystem::path("assets/meshes/fly_ktpk_1.kitebin")
            };
            std::array<uint32_t, 4> assetIDs{};
            std::array<std::vector<GPUStreamingNodeDesc>, 4> assetNodes;
            for (uint32_t a = 0u; a < 4u; ++a) {
                std::string err;
                ok &= Check(streamer.RegisterStreamingAsset(assetPaths[a], assetIDs[a], &err) && assetIDs[a] != 0u,
                            "Sub-test 14B register asset " + std::to_string(a) + ": " + err);
                const uint32_t gBase = streamer.GetAssetGroupBitBase(assetIDs[a]);
                assetNodes[a].resize(multiDAG.Nodes.size());
                for (size_t ni = 0u; ni < multiDAG.Nodes.size(); ++ni) {
                    const auto& n = multiDAG.Nodes[ni];
                    GPUStreamingNodeDesc d{};
                    d.ParentGroupIndex = (n.ParentGroupIndex == kStaticClusterDAGInvalidIndex) ? 0xFFFFFFFFu : n.ParentGroupIndex;
                    d.ChildGroupIndex = (n.ChildGroupIndex == kStaticClusterDAGInvalidIndex) ? 0xFFFFFFFFu : n.ChildGroupIndex;
                    d.OwnPageIndex = dir.ClusterPageMap[ni].PageIndex;
                    d.ChildPageIndex = (n.ChildGroupIndex != kStaticClusterDAGInvalidIndex &&
                                        n.ChildGroupIndex < dir.GroupPageMap.size())
                        ? dir.GroupPageMap[n.ChildGroupIndex].ChildPageIndex
                        : 0xFFFFu;
                    d.LevelAndFlags = (n.Level & 0xFFFFu) | ((d.OwnPageIndex < rootCount) ? (1u << 16u) : 0u);
                    d.SelfError = n.SelfError;
                    d.ParentError = n.ParentError;
                    d.AssetRuntimeID = assetIDs[a];
                    d.GroupBitBase = gBase;
                    assetNodes[a][ni] = d;
                }
            }

            const uint64_t drainsBefore = device.GetQueueDrainCount();
            std::array<RHI::RHICompletionToken, 3> frameTokens{};
            uint32_t frame = 0u;

            // Bootstrap all 4 pinned Root Page(s) into VRAM cleanly.
            for (; frame < 12u; ++frame) {
                if (frameTokens[frame % 3u]) {
                    device.WaitForCompletion(frameTokens[frame % 3u], 5000u);
                }
                ok &= Check(streamer.PollAndDispatchPageLoads(), "Sub-test 14B boot poll");
                RHI::RHICommandBuffer cmd;
                ok &= Check(cmd.Init() && cmd.Begin() &&
                            streamer.RecordClearPageRequests(cmd, frame) &&
                            streamer.RecordCompactAndReadbackPageRequests(cmd, frame) &&
                            streamer.RecordPendingPageUploads(cmd) &&
                            cmd.End() && cmd.Submit(),
                            "Sub-test 14B boot frame");
                const RHI::RHICompletionToken tok = device.GetLastSubmittedToken();
                streamer.StampFrameCompletion(tok);
                frameTokens[frame % 3u] = tok;
                if (streamer.GetResidentPageCount() >= 4u * rootCount) {
                    const uint32_t fNext = ++frame;
                    if (frameTokens[fNext % 3u]) {
                        device.WaitForCompletion(frameTokens[fNext % 3u], 5000u);
                    }
                    RHI::RHICommandBuffer fxCmd;
                    ok &= Check(fxCmd.Init() && fxCmd.Begin() &&
                                streamer.RecordApplyPageFixups(fxCmd) &&
                                fxCmd.End() && fxCmd.Submit(),
                                "Sub-test 14B root fixup flush");
                    const RHI::RHICompletionToken fxTok = device.GetLastSubmittedToken();
                    streamer.StampFrameCompletion(fxTok);
                    frameTokens[fNext % 3u] = fxTok;
                    device.WaitForCompletion(fxTok, 5000u);
                    break;
                }
            }
            for (uint32_t a = 0u; a < 4u; ++a) {
                for (uint32_t r = 0u; r < rootCount; ++r) {
                    ok &= Check(streamer.IsPageResident(assetIDs[a], r),
                                std::string(backendName) + " Sub-test 14B boot Root must be resident");
                }
            }

            const float rootMaxSelfError = multiDAG.Nodes[multiDAG.RootNodeIndices.front()].SelfError;
            uint32_t station3SettleExactFrame = UINT32_MAX;
            uint32_t lastStation3Fallback = UINT32_MAX;

            // 136-frame 4-station fly-through: 24 frames each on stations 0..2, 64 frames settle window on station 3.
            for (uint32_t f = 0u; f < 136u; ++f) {
                const uint32_t curFrame = ++frame;
                const uint32_t station = (f < 72u) ? (f / 24u) : 3u;
                const uint32_t localStep = (station < 3u) ? (f % 24u) : (f - 72u);
                const bool testDistantAsset = (station < 3u) && ((localStep & 3u) == 3u);
                const uint32_t evalAssetSlot = testDistantAsset ? ((station + 1u + (localStep / 4u)) % 4u) : station;
                const float evalThreshold = (evalAssetSlot == station) ? 0.0f : (rootMaxSelfError * 0.45f);

                if (frameTokens[curFrame % 3u]) {
                    device.WaitForCompletion(frameTokens[curFrame % 3u], 5000u);
                }
                if (streamer.GetStats().InFlightIOJobCount > 0u) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                ok &= Check(streamer.PollAndDispatchPageLoads(), "Sub-test 14B fly-through poll");

                RHI::RHICommandBuffer cmd;
                ok &= Check(cmd.Init() && cmd.Begin() &&
                            streamer.RecordClearPageRequests(cmd, curFrame) &&
                            streamer.RecordEvaluateStreamingCutForTest(
                                cmd, assetIDs[evalAssetSlot], assetNodes[evalAssetSlot], evalThreshold, curFrame) &&
                            streamer.RecordCompactAndReadbackPageRequests(cmd, curFrame) &&
                            streamer.RecordPendingPageUploads(cmd) &&
                            cmd.End() && cmd.Submit(),
                            "Sub-test 14B fly-through frame");
                const RHI::RHICompletionToken tok = device.GetLastSubmittedToken();
                streamer.StampFrameCompletion(tok);
                frameTokens[curFrame % 3u] = tok;
                device.WaitForCompletion(tok, 5000u);

                std::vector<GPUStreamingCutOutput> cutOut;
                std::array<uint32_t, 4> cutCnt{};
                ok &= Check(streamer.ReadbackStreamingCutOutputsForTest(cutOut, cutCnt),
                            "Sub-test 14B ReadbackStreamingCutOutputsForTest");
                ok &= Check(cutCnt[0] > 0u && cutCnt[0] == (cutCnt[1] + cutCnt[2]) && cutCnt[3] == 0u,
                            std::string(backendName) + " Sub-test 14B cut counter invariant failed");

                std::string oracleErr;
                ok &= Check(VerifyDAGCutWatertightOracle(multiDAG, cutOut, oracleErr),
                            std::string(backendName) + " Sub-test 14B frame " + std::to_string(f) +
                            " asset " + std::to_string(evalAssetSlot) + " Oracle FAILED: " + oracleErr);

                if (station == 3u) {
                    lastStation3Fallback = cutCnt[2];
                    if (cutCnt[2] == 0u && station3SettleExactFrame == UINT32_MAX) {
                        station3SettleExactFrame = localStep;
                    }
                }

                // Invariants checked every single frame across all 4 concurrent assets
                const auto st = streamer.GetStats();
                ok &= Check(st.PoolStats.AllocatedSlotCount <= poolSlots &&
                            st.PoolStats.UsedBytes <= st.PoolStats.CapacityBytes &&
                            st.PoolStats.ExternalFragmentationBytes == 0ull,
                            std::string(backendName) + " Sub-test 14B pool cap/fragmentation violated");
                ok &= Check(telemetry.GetDomainStats(MemoryDomain::NaniteFixedSlotPagePool).CurrentBytes == st.PoolStats.UsedBytes,
                            std::string(backendName) + " Sub-test 14B telemetry parity failed");
                for (uint32_t a = 0u; a < 4u; ++a) {
                    for (uint32_t r = 0u; r < rootCount; ++r) {
                        ok &= Check(streamer.IsPageResident(assetIDs[a], r),
                                    std::string(backendName) + " Sub-test 14B Root page must stay pinned");
                    }
                    for (uint32_t p = 0u; p < totalPages; ++p) {
                        if (!streamer.IsPageResident(assetIDs[a], p)) continue;
                        const auto& pDesc = dir.PageDescs[p];
                        for (uint32_t di = 0u; di < pDesc.DependencyCount; ++di) {
                            const uint16_t dep = dir.DependencyPageIndices[pDesc.FirstDependencyIndex + di];
                            ok &= Check(streamer.IsPageResident(assetIDs[a], dep),
                                        std::string(backendName) + " Sub-test 14B topological closure violated");
                        }
                    }
                }
            }

            const uint64_t drainsAfter = device.GetQueueDrainCount();
            ok &= Check(drainsAfter == drainsBefore,
                        std::string(backendName) + " Sub-test 14B: Expected 0 WaitIdle drains during 136-frame fly-through");
            const auto endStats = streamer.GetStats();
            uint32_t asset3Res = 0u;
            std::string asset3MissingPages;
            for (uint32_t p = 0u; p < totalPages; ++p) {
                if (streamer.IsPageResident(assetIDs[3], p)) {
                    ++asset3Res;
                } else {
                    asset3MissingPages += std::to_string(p) +
                        (streamer.IsPageWaitingDependencies(assetIDs[3], p) ? "W," : "N,");
                }
            }
            uint32_t totReq = static_cast<uint32_t>(endStats.TotalPagesRequested);
            ok &= Check(endStats.TotalPagesEvicted > 0ull,
                        std::string(backendName) + " Sub-test 14B: Expected LRU evictions across 4x->30% page overcommit");
            ok &= Check(station3SettleExactFrame != UINT32_MAX,
                        std::string(backendName) + " Sub-test 14B: Station 3 focus asset (KTPK v2) failed to converge within settle window (usedSlots=" +
                        std::to_string(endStats.PoolStats.AllocatedSlotCount) + "/" + std::to_string(endStats.PoolStats.TotalSlotCount) +
                        ", totRes=" + std::to_string(endStats.ResidentPageCount) + ", asset3Res=" + std::to_string(asset3Res) + "/" +
                        std::to_string(totalPages) + ", missing=[" + asset3MissingPages + "], req=" + std::to_string(totReq) +
                        ", dec=" + std::to_string(endStats.TotalPagesDecoded) + ", up=" + std::to_string(endStats.TotalPagesUploaded) +
                        ", lastFallback=" + std::to_string(lastStation3Fallback) +
                        ", waiting=" + std::to_string(endStats.WaitingDependencyPageCount) +
                        ", inFlightIO=" + std::to_string(endStats.InFlightIOJobCount) + ", inFlightGPU=" + std::to_string(endStats.InFlightGPUUploadCount) + ")");

            device.WaitIdle();
            streamer.Shutdown();
            ok &= Check(telemetry.GetDomainStats(MemoryDomain::NaniteFixedSlotPagePool).CurrentBytes == 0ull,
                        std::string(backendName) + " Sub-test 14B telemetry must return to 0 on Shutdown");

            std::cout << (ok ? "[PASS]" : "[FAIL]") << " [" << backendName
                      << "] Sub-test 14: 32/64MB caps + 136-frame 4-asset fly-through (evicted="
                      << endStats.TotalPagesEvicted << ", settleFrame=" << station3SettleExactFrame << ")\n";
        }
        return ok;
    }

    bool TestSubtest15_MidStreamUnloadAndReregisterStress(const char* backendName,
                                                          const std::filesystem::path& stressPkgPath,
                                                          const std::filesystem::path& loosePath,
                                                          const VirtualGeometryPageData& multiVPAG) {
        bool ok = true;
        auto& device = RHI::RHIDevice::Get();
        auto& telemetry = MemoryTelemetryRegistry::Get();
        const auto& dir = multiVPAG.Directory;
        const uint32_t totalPages = dir.PageCount();
        const uint32_t groupCount = dir.TotalGroupCount;

        ScopedMountAndJobGuard guard;
        if (!JobSystem::IsInitialized()) {
            JobSystem::Init(8u);
            guard.ShutdownJobs = true;
        }
        ok &= Check(FileSystem::MountPackage(stressPkgPath), "Sub-test 15 mount KTPK");
        FileSystem::SetStrictPackageMode(false);

        VirtualGeometryStreamer streamer;
        VirtualGeometryStreamerDesc sDesc{};
        sDesc.PoolDesc.PoolBudgetBytes = 32ull * kVGPhysicalSlotBytes;
        sDesc.MaxPageRequestsPerFrame = 256u;
        sDesc.ReadbackRingSlots = 3u;
        sDesc.MaxPageUploadsPerFrame = 4u;
        sDesc.MaxInFlightIOJobs = 16u;
        ok &= Check(streamer.Init(sDesc), std::string(backendName) + " Sub-test 15 Init: " + streamer.GetDiagnostic());
        if (!streamer.IsValid()) return false;

        std::array<RHI::RHICompletionToken, 3> frameTokens{};
        RHI::RHICompletionToken lastTok{};
        uint32_t frame = 0u;
        const uint64_t drainsBefore = device.GetQueueDrainCount();

        for (uint32_t cycle = 0u; cycle < 4u; ++cycle) {
            std::string err;
            uint32_t looseID = 0u;
            uint32_t ktpkID = 0u;
            ok &= Check(streamer.RegisterStreamingAsset(loosePath, looseID, &err) &&
                        streamer.RegisterStreamingAsset("assets/meshes/fly_ktpk_0.kitebin", ktpkID, &err),
                        "Sub-test 15 cycle register: " + err);
            const uint32_t maxPtEnd = (std::max)(
                streamer.GetAssetPageTableBase(looseID) + totalPages,
                streamer.GetAssetPageTableBase(ktpkID) + totalPages);
            const uint32_t maxGmEnd = (std::max)(
                streamer.GetAssetGroupBitBase(looseID) + groupCount,
                streamer.GetAssetGroupBitBase(ktpkID) + groupCount);

            // Pump a few frames with active IO workers and NRIStreamer uploads in flight, then unload mid-stream!
            for (uint32_t step = 0u; step < 5u; ++step) {
                ++frame;
                if (frameTokens[frame % 3u]) {
                    device.WaitForCompletion(frameTokens[frame % 3u], 5000u);
                }
                ok &= Check(streamer.PollAndDispatchPageLoads(), "Sub-test 15 active poll");

                std::vector<GPUPageRequestRecord> batchReq;
                for (uint32_t p = dir.RootPageCount; p < totalPages; ++p) {
                    if (step < 4u) {
                        batchReq.push_back({ looseID, p, 4000u + p, frame });
                    }
                    batchReq.push_back({ ktpkID, p, 3000u + p, frame });
                }

                RHI::RHICommandBuffer cmd;
                ok &= Check(cmd.Init() && cmd.Begin() &&
                            streamer.RecordClearPageRequests(cmd, frame) &&
                            streamer.RecordSyntheticPageRequestsForTest(cmd, batchReq, frame) &&
                            streamer.RecordCompactAndReadbackPageRequests(cmd, frame) &&
                            streamer.RecordPendingPageUploads(cmd) &&
                            cmd.End() && cmd.Submit(),
                            "Sub-test 15 active frame");
                lastTok = device.GetLastSubmittedToken();
                streamer.StampFrameCompletion(lastTok);
                frameTokens[frame % 3u] = lastTok;

                if (step == 3u) {
                    ok &= Check(streamer.UnregisterStreamingAsset(looseID, lastTok),
                                "Sub-test 15 mid-stream Unregister looseAsset");
                }
            }

            ok &= Check(streamer.UnregisterStreamingAsset(ktpkID, lastTok),
                        "Sub-test 15 mid-stream Unregister ktpkAsset");

            // Drain completed uploads, uninstall fixups, and retired slots cleanly with WaitForCompletion (0 WaitIdle).
            for (uint32_t drain = 0u; drain < 5u; ++drain) {
                ++frame;
                if (frameTokens[frame % 3u]) {
                    device.WaitForCompletion(frameTokens[frame % 3u], 5000u);
                }
                if (streamer.GetStats().InFlightIOJobCount > 0u) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
                ok &= Check(streamer.PollAndDispatchPageLoads(), "Sub-test 15 drain poll");

                RHI::RHICommandBuffer cmd;
                ok &= Check(cmd.Init() && cmd.Begin() &&
                            streamer.RecordClearPageRequests(cmd, frame) &&
                            streamer.RecordCompactAndReadbackPageRequests(cmd, frame) &&
                            streamer.RecordPendingPageUploads(cmd) &&
                            cmd.End() && cmd.Submit(),
                            "Sub-test 15 drain frame");
                lastTok = device.GetLastSubmittedToken();
                streamer.StampFrameCompletion(lastTok);
                frameTokens[frame % 3u] = lastTok;
            }
            device.WaitForCompletion(lastTok, 5000u);
            if (streamer.GetStats().InFlightIOJobCount > 0u) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            ok &= Check(streamer.PollAndDispatchPageLoads(), "Sub-test 15 final drain poll");
            streamer.GetPool().ReclaimCompletedSlots();

            const auto cStats = streamer.GetStats();
            ok &= Check(cStats.RegisteredAssetCount == 0u &&
                        cStats.ResidentPageCount == 0u &&
                        cStats.WaitingDependencyPageCount == 0u &&
                        cStats.InFlightGPUUploadCount == 0u &&
                        cStats.PoolStats.AllocatedSlotCount == 0u &&
                        cStats.PoolStats.PinnedSlotCount == 0u &&
                        cStats.PoolStats.RetiredPendingSlotCount == 0u &&
                        cStats.PoolStats.FreeSlotCount == cStats.PoolStats.TotalSlotCount &&
                        telemetry.GetDomainStats(MemoryDomain::NaniteFixedSlotPagePool).CurrentBytes == 0ull,
                        std::string(backendName) + " Sub-test 15 cycle " + std::to_string(cycle) +
                        " leaked slots or pages (alloc=" + std::to_string(cStats.PoolStats.AllocatedSlotCount) +
                        ", retired=" + std::to_string(cStats.PoolStats.RetiredPendingSlotCount) +
                        ", res=" + std::to_string(cStats.ResidentPageCount) + ")");

            std::vector<GPUPageTableEntry> scrubbedPT;
            std::vector<uint32_t> scrubbedGM;
            ok &= Check(streamer.ReadbackPageTableRangeForTest(0u, maxPtEnd, 0u, maxGmEnd, scrubbedPT, scrubbedGM),
                        "Sub-test 15 ReadbackPageTableRangeForTest");
            for (size_t i = 0u; i < scrubbedPT.size(); ++i) {
                ok &= Check((scrubbedPT[i].PhysicalSlotAndFlags & kVGPageTableFlagResident) == 0u,
                            std::string(backendName) + " Sub-test 15 GPU PageTable entry not scrubbed after unload");
            }
            for (size_t wi = 0u; wi < scrubbedGM.size(); ++wi) {
                ok &= Check(scrubbedGM[wi] == 0u,
                            std::string(backendName) + " Sub-test 15 GPU GroupMask word not zeroed after unload");
            }
        }

        ok &= Check(device.GetQueueDrainCount() == drainsBefore,
                    std::string(backendName) + " Sub-test 15: Expected 0 WaitIdle drains during mid-stream unload cycles");

        // Re-register fresh asset and verify PageTable/GroupMask free-range coalescing returned cleanly to base 0.
        uint32_t verifyID = 0u;
        std::string err;
        ok &= Check(streamer.RegisterStreamingAsset(loosePath, verifyID, &err) &&
                    streamer.GetAssetPageTableBase(verifyID) == 0u &&
                    streamer.GetAssetGroupBitBase(verifyID) == 0u,
                    std::string(backendName) + " Sub-test 15: Free-range table leak detected after unload cycles");

        device.WaitIdle();
        streamer.Shutdown();
        ok &= Check(telemetry.GetDomainStats(MemoryDomain::NaniteFixedSlotPagePool).CurrentBytes == 0ull,
                    std::string(backendName) + " Sub-test 15 telemetry leak on Shutdown");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " [" << backendName
                  << "] Sub-test 15: Mid-stream unload & re-registration stress (4 cycles, 0 slot/table leaks)\n";
        return ok;
    }

    bool TestSubtest16_SimulatedDeviceResetRecovery(const char* backendName,
                                                   RHI::RHIType backend,
                                                   const std::filesystem::path& stressPkgPath,
                                                   const std::filesystem::path& loosePath,
                                                   const StaticClusterDAGData& multiDAG,
                                                   const VirtualGeometryPageData& multiVPAG) {
        bool ok = true;
        auto& device = RHI::RHIDevice::Get();
        auto& telemetry = MemoryTelemetryRegistry::Get();
        const auto& dir = multiVPAG.Directory;
        const uint32_t totalPages = dir.PageCount();
        const uint32_t rootCount = dir.RootPageCount;

        ScopedMountAndJobGuard guard;
        if (!JobSystem::IsInitialized()) {
            JobSystem::Init(8u);
            guard.ShutdownJobs = true;
        }
        ok &= Check(FileSystem::MountPackage(stressPkgPath), "Sub-test 16 mount KTPK");
        FileSystem::SetStrictPackageMode(false);

        VirtualGeometryStreamer streamer;
        VirtualGeometryStreamerDesc sDesc{};
        sDesc.PoolDesc.PoolBudgetBytes = static_cast<uint64_t>(2u * totalPages + 16u) * kVGPhysicalSlotBytes;
        sDesc.MaxPageRequestsPerFrame = 256u;
        sDesc.ReadbackRingSlots = 3u;
        sDesc.MaxPageUploadsPerFrame = 12u;
        sDesc.MaxInFlightIOJobs = 16u;
        sDesc.EnableAutoDependencyRequests = true;
        ok &= Check(streamer.Init(sDesc), std::string(backendName) + " Sub-test 16 Init: " + streamer.GetDiagnostic());
        if (!streamer.IsValid()) return false;

        std::string err;
        uint32_t looseID = 0u;
        uint32_t ktpkID = 0u;
        ok &= Check(streamer.RegisterStreamingAsset(loosePath, looseID, &err) &&
                    streamer.RegisterStreamingAsset("assets/meshes/fly_ktpk_0.kitebin", ktpkID, &err),
                    "Sub-test 16 register assets: " + err);

        const uint32_t preLoosePTBase = streamer.GetAssetPageTableBase(looseID);
        const uint32_t preKtpkPTBase = streamer.GetAssetPageTableBase(ktpkID);
        const uint32_t preLooseGMBase = streamer.GetAssetGroupBitBase(looseID);
        const uint32_t preKtpkGMBase = streamer.GetAssetGroupBitBase(ktpkID);

        auto buildGPUNodes = [&](uint32_t assetID, uint32_t groupBitBase) {
            std::vector<GPUStreamingNodeDesc> nodes(multiDAG.Nodes.size());
            for (size_t ni = 0u; ni < multiDAG.Nodes.size(); ++ni) {
                const auto& n = multiDAG.Nodes[ni];
                GPUStreamingNodeDesc d{};
                d.ParentGroupIndex = (n.ParentGroupIndex == kStaticClusterDAGInvalidIndex) ? 0xFFFFFFFFu : n.ParentGroupIndex;
                d.ChildGroupIndex = (n.ChildGroupIndex == kStaticClusterDAGInvalidIndex) ? 0xFFFFFFFFu : n.ChildGroupIndex;
                d.OwnPageIndex = dir.ClusterPageMap[ni].PageIndex;
                d.ChildPageIndex = (n.ChildGroupIndex != kStaticClusterDAGInvalidIndex &&
                                    n.ChildGroupIndex < dir.GroupPageMap.size())
                    ? dir.GroupPageMap[n.ChildGroupIndex].ChildPageIndex
                    : 0xFFFFu;
                d.LevelAndFlags = (n.Level & 0xFFFFu) | ((d.OwnPageIndex < rootCount) ? (1u << 16u) : 0u);
                d.SelfError = n.SelfError;
                d.ParentError = n.ParentError;
                d.AssetRuntimeID = assetID;
                d.GroupBitBase = groupBitBase;
                nodes[ni] = d;
            }
            return nodes;
        };

        // 1. Pre-reset convergence so both assets have all Root + streaming pages resident in VRAM.
        std::array<RHI::RHICompletionToken, 3> frameTokens{};
        uint32_t frame = 0u;
        bool preConverged = false;
        for (; frame < 64u; ++frame) {
            if (frameTokens[frame % 3u]) {
                device.WaitForCompletion(frameTokens[frame % 3u], 5000u);
            }
            if (streamer.GetStats().InFlightIOJobCount > 0u) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            ok &= Check(streamer.PollAndDispatchPageLoads(), "Sub-test 16 pre-reset poll");

            std::vector<GPUPageRequestRecord> reqs;
            for (uint32_t p = rootCount; p < totalPages; ++p) {
                if (!streamer.IsPageResident(looseID, p)) reqs.push_back({ looseID, p, 2000u + p, frame });
                if (!streamer.IsPageResident(ktpkID, p)) reqs.push_back({ ktpkID, p, 2000u + p, frame });
            }
            RHI::RHICommandBuffer cmd;
            ok &= Check(cmd.Init() && cmd.Begin() &&
                        streamer.RecordClearPageRequests(cmd, frame),
                        "Sub-test 16 pre-reset cmd");
            if (!reqs.empty()) {
                ok &= Check(streamer.RecordSyntheticPageRequestsForTest(cmd, reqs, frame),
                            "Sub-test 16 pre-reset synth req");
            }
            ok &= Check(streamer.RecordCompactAndReadbackPageRequests(cmd, frame) &&
                        streamer.RecordPendingPageUploads(cmd) &&
                        cmd.End() && cmd.Submit(),
                        "Sub-test 16 pre-reset submit");
            const RHI::RHICompletionToken tok = device.GetLastSubmittedToken();
            streamer.StampFrameCompletion(tok);
            frameTokens[frame % 3u] = tok;

            if (streamer.GetResidentPageCount() == 2u * totalPages) {
                preConverged = true;
                break;
            }
        }
        ok &= Check(preConverged, std::string(backendName) + " Sub-test 16 pre-reset convergence failed");
        device.WaitIdle();

        // Snapshot pre-reset VRAM payloads for Root page (0) and first streaming page (1).
        std::vector<uint8_t> preLooseP0, preLooseP1, preKtpkP0, preKtpkP1;
        const uint16_t preSlotLP0 = streamer.GetPhysicalSlot(looseID, 0u);
        const uint16_t preSlotLP1 = streamer.GetPhysicalSlot(looseID, 1u);
        const uint16_t preSlotKP0 = streamer.GetPhysicalSlot(ktpkID, 0u);
        const uint16_t preSlotKP1 = streamer.GetPhysicalSlot(ktpkID, 1u);
        const bool rbLP0 = streamer.ReadbackSlotBytesForTest(preSlotLP0, 4096u, preLooseP0);
        const bool rbLP1 = streamer.ReadbackSlotBytesForTest(preSlotLP1, 4096u, preLooseP1);
        const bool rbKP0 = streamer.ReadbackSlotBytesForTest(preSlotKP0, 4096u, preKtpkP0);
        const bool rbKP1 = streamer.ReadbackSlotBytesForTest(preSlotKP1, 4096u, preKtpkP1);
        ok &= Check(rbLP0 && rbLP1 && rbKP0 && rbKP1,
                    "Sub-test 16 pre-reset VRAM payload readback (rb=" +
                    std::to_string(rbLP0) + std::to_string(rbLP1) + std::to_string(rbKP0) + std::to_string(rbKP1) +
                    ", slots=" + std::to_string(preSlotLP0) + "," + std::to_string(preSlotLP1) + "," +
                    std::to_string(preSlotKP0) + "," + std::to_string(preSlotKP1) +
                    ", devErr=" + (device.GetFirstError().has_value() ? device.GetFirstError()->Operation : "none") + ")");

        const uint64_t oldEpoch = device.GetEpoch();

        // 2. Simulate GPU Device Reset (Shutdown -> Init bumping Device Epoch) WITHOUT shutting down streamer!
        RHI::RHIPipelineCache::Get().Clear();
        ok &= Check(device.Shutdown(), std::string(backendName) + " Sub-test 16 simulated RHIDevice::Shutdown");

        RHI::RHIDeviceDesc resetDesc{};
        resetDesc.PreferredBackend = backend;
        resetDesc.AllowFallback = false;
        resetDesc.Headless = true;
        resetDesc.EnableValidation = true;
        ok &= Check(device.Init(resetDesc), std::string(backendName) + " Sub-test 16 simulated RHIDevice::Init");
        if (!device.IsNativeReady()) return false;

        ok &= Check(device.GetEpoch() > oldEpoch && !streamer.IsValid(),
                    std::string(backendName) + " Sub-test 16 epoch must advance and invalidate old streamer leases");

        const uint64_t rhiBufBaselineAfterReset = telemetry.GetDomainStats(MemoryDomain::RHI_Buffers).CurrentBytes;

        // Recover under strict KTPK mode briefly to prove cached shader bytecode avoids loose shader disk I/O!
        FileSystem::SetStrictPackageMode(true);
        const bool recoveredOk = streamer.EnsureDeviceEpoch();
        FileSystem::SetStrictPackageMode(false);
        ok &= Check(recoveredOk && streamer.IsValid(),
                    std::string(backendName) + " Sub-test 16 EnsureDeviceEpoch recovery failed: " + streamer.GetDiagnostic());

        const auto recStats = streamer.GetStats();
        ok &= Check(recStats.DeviceEpoch == device.GetEpoch() &&
                    recStats.DeviceResetCount == 1u &&
                    recStats.PoolStats.DeviceResetCount == 1u &&
                    recStats.RegisteredAssetCount == 2u &&
                    recStats.ResidentPageCount == 0u &&
                    streamer.GetAssetPageTableBase(looseID) == preLoosePTBase &&
                    streamer.GetAssetPageTableBase(ktpkID) == preKtpkPTBase &&
                    streamer.GetAssetGroupBitBase(looseID) == preLooseGMBase &&
                    streamer.GetAssetGroupBitBase(ktpkID) == preKtpkGMBase,
                    std::string(backendName) + " Sub-test 16 post-reset asset/epoch metadata mismatch");

        // 3. Resume active streaming loop: bootstrap auto-requeued Root pages, then full re-convergence with 0 WaitIdle drains.
        const std::vector<GPUStreamingNodeDesc> looseNodes = buildGPUNodes(looseID, preLooseGMBase);
        const std::vector<GPUStreamingNodeDesc> ktpkNodes = buildGPUNodes(ktpkID, preKtpkGMBase);
        frameTokens = {};
        const uint64_t drainsBeforePostReset = device.GetQueueDrainCount();
        bool sawRootsRestored = false;
        bool postConverged = false;

        for (uint32_t bootStep = 0u; bootStep < 8u; ++bootStep) {
            const uint32_t curFrame = ++frame;
            if (frameTokens[curFrame % 3u]) {
                device.WaitForCompletion(frameTokens[curFrame % 3u], 5000u);
            }
            ok &= Check(streamer.PollAndDispatchPageLoads(), "Sub-test 16 post-reset boot poll");
            RHI::RHICommandBuffer cmd;
            ok &= Check(cmd.Init() && cmd.Begin() &&
                        streamer.RecordClearPageRequests(cmd, curFrame) &&
                        streamer.RecordCompactAndReadbackPageRequests(cmd, curFrame) &&
                        streamer.RecordPendingPageUploads(cmd) &&
                        cmd.End() && cmd.Submit(),
                        "Sub-test 16 post-reset boot frame");
            const RHI::RHICompletionToken tok = device.GetLastSubmittedToken();
            streamer.StampFrameCompletion(tok);
            frameTokens[curFrame % 3u] = tok;
            if (streamer.IsPageResident(looseID, 0u) && streamer.IsPageResident(ktpkID, 0u)) {
                const uint32_t fxFrame = ++frame;
                if (frameTokens[fxFrame % 3u]) {
                    device.WaitForCompletion(frameTokens[fxFrame % 3u], 5000u);
                }
                RHI::RHICommandBuffer fxCmd;
                ok &= Check(fxCmd.Init() && fxCmd.Begin() &&
                            streamer.RecordApplyPageFixups(fxCmd) &&
                            fxCmd.End() && fxCmd.Submit(),
                            "Sub-test 16 post-reset root fixup flush");
                const RHI::RHICompletionToken fxTok = device.GetLastSubmittedToken();
                streamer.StampFrameCompletion(fxTok);
                frameTokens[fxFrame % 3u] = fxTok;
                device.WaitForCompletion(fxTok, 5000u);
                sawRootsRestored = true;
                break;
            }
        }
        ok &= Check(sawRootsRestored, std::string(backendName) + " Sub-test 16 post-reset pinned Root pages must restore automatically");

        for (uint32_t postStep = 0u; postStep < 64u; ++postStep) {
            const uint32_t curFrame = ++frame;
            if (frameTokens[curFrame % 3u]) {
                device.WaitForCompletion(frameTokens[curFrame % 3u], 5000u);
            }
            if (streamer.GetStats().InFlightIOJobCount > 0u) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            ok &= Check(streamer.PollAndDispatchPageLoads(), "Sub-test 16 post-reset poll");

            const bool evalKtpk = (postStep & 1u) != 0u;
            const uint32_t evalID = evalKtpk ? ktpkID : looseID;
            const auto& evalNodes = evalKtpk ? ktpkNodes : looseNodes;

            RHI::RHICommandBuffer cmd;
            ok &= Check(cmd.Init() && cmd.Begin() &&
                        streamer.RecordClearPageRequests(cmd, curFrame) &&
                        streamer.RecordEvaluateStreamingCutForTest(cmd, evalID, evalNodes, 0.0f, curFrame) &&
                        streamer.RecordCompactAndReadbackPageRequests(cmd, curFrame) &&
                        streamer.RecordPendingPageUploads(cmd) &&
                        cmd.End() && cmd.Submit(),
                        "Sub-test 16 post-reset frame");
            const RHI::RHICompletionToken tok = device.GetLastSubmittedToken();
            streamer.StampFrameCompletion(tok);
            frameTokens[curFrame % 3u] = tok;
            device.WaitForCompletion(tok, 5000u);

            std::vector<GPUStreamingCutOutput> cutOut;
            std::array<uint32_t, 4> cutCnt{};
            ok &= Check(streamer.ReadbackStreamingCutOutputsForTest(cutOut, cutCnt),
                        "Sub-test 16 post-reset cut readback");
            std::string oracleErr;
            ok &= Check(VerifyDAGCutWatertightOracle(multiDAG, cutOut, oracleErr),
                        std::string(backendName) + " Sub-test 16 post-reset frame " + std::to_string(postStep) +
                        " Oracle FAILED: " + oracleErr);

            if (streamer.IsPageResident(looseID, 0u) && streamer.IsPageResident(ktpkID, 0u)) {
                sawRootsRestored = true;
            }
            if (streamer.GetResidentPageCount() == 2u * totalPages) {
                // Ensure final GPU PageTable fixup flush ran if the last pages just activated.
                const uint32_t fxFrame = ++frame;
                if (frameTokens[fxFrame % 3u]) {
                    device.WaitForCompletion(frameTokens[fxFrame % 3u], 5000u);
                }
                RHI::RHICommandBuffer fxCmd;
                ok &= Check(fxCmd.Init() && fxCmd.Begin() &&
                            streamer.RecordApplyPageFixups(fxCmd) &&
                            fxCmd.End() && fxCmd.Submit(),
                            "Sub-test 16 final fixup flush");
                const RHI::RHICompletionToken fxTok = device.GetLastSubmittedToken();
                streamer.StampFrameCompletion(fxTok);
                device.WaitForCompletion(fxTok, 5000u);
                postConverged = true;
                break;
            }
        }

        ok &= Check(device.GetQueueDrainCount() == drainsBeforePostReset,
                    std::string(backendName) + " Sub-test 16: Expected 0 WaitIdle drains during post-reset streaming recovery");
        ok &= Check(sawRootsRestored && postConverged,
                    std::string(backendName) + " Sub-test 16: Failed to auto-restore roots and re-converge after reset (res=" +
                    std::to_string(streamer.GetResidentPageCount()) + "/" + std::to_string(2u * totalPages) + ")");

        device.WaitIdle();

        // Verify post-reset VRAM payloads match pre-reset bytes bit-identically and GPU PageTables match CPU!
        std::vector<uint8_t> postLooseP0, postLooseP1, postKtpkP0, postKtpkP1;
        ok &= Check(streamer.ReadbackSlotBytesForTest(streamer.GetPhysicalSlot(looseID, 0u), 4096u, postLooseP0) &&
                    streamer.ReadbackSlotBytesForTest(streamer.GetPhysicalSlot(looseID, 1u), 4096u, postLooseP1) &&
                    streamer.ReadbackSlotBytesForTest(streamer.GetPhysicalSlot(ktpkID, 0u), 4096u, postKtpkP0) &&
                    streamer.ReadbackSlotBytesForTest(streamer.GetPhysicalSlot(ktpkID, 1u), 4096u, postKtpkP1) &&
                    postLooseP0 == preLooseP0 && postLooseP1 == preLooseP1 &&
                    postKtpkP0 == preKtpkP0 && postKtpkP1 == preKtpkP1,
                    std::string(backendName) + " Sub-test 16: Post-reset VRAM page payloads must be bit-identical");

        for (const uint32_t id : { looseID, ktpkID }) {
            std::vector<GPUPageTableEntry> gpuPT;
            std::vector<uint32_t> gpuGM;
            const bool ptOk = streamer.ReadbackPageTableAndGroupMaskForTest(id, gpuPT, gpuGM);
            ok &= Check(ptOk && gpuPT.size() == totalPages,
                        "Sub-test 16 PageTable readback (ptOk=" + std::to_string(ptOk) +
                        ", sz=" + std::to_string(gpuPT.size()) + ", err=" +
                        (device.GetFirstError().has_value() ? device.GetFirstError()->Operation : "none") + ")");
            if (ptOk && gpuPT.size() == totalPages) {
                for (uint32_t p = 0u; p < totalPages; ++p) {
                    ok &= Check((gpuPT[p].PhysicalSlotAndFlags & kVGPageTableFlagResident) != 0u &&
                                (gpuPT[p].PhysicalSlotAndFlags & kVGPageTableSlotMask) == streamer.GetPhysicalSlot(id, p),
                                std::string(backendName) + " Sub-test 16 post-reset GPU PageTable mismatch");
                }
            }
        }

        streamer.Shutdown();
        device.WaitIdle();
        const uint64_t poolCurAfter = telemetry.GetDomainStats(MemoryDomain::NaniteFixedSlotPagePool).CurrentBytes;
        const uint64_t rhiBufAfter = telemetry.GetDomainStats(MemoryDomain::RHI_Buffers).CurrentBytes;
        const bool hasDevErr = device.GetFirstError().has_value();
        ok &= Check(poolCurAfter == 0ull &&
                    rhiBufAfter == rhiBufBaselineAfterReset &&
                    !hasDevErr,
                    std::string(backendName) + " Sub-test 16: VRAM leak or RHI error detected after reset recovery (poolCur=" +
                    std::to_string(poolCurAfter) + ", rhiBufAfter=" + std::to_string(rhiBufAfter) +
                    ", baseline=" + std::to_string(rhiBufBaselineAfterReset) +
                    ", devErr=" + (hasDevErr ? device.GetFirstError()->Operation : "none") + ")");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " [" << backendName
                  << "] Sub-test 16: Simulated GPU device reset recovery (epoch "
                  << oldEpoch << "->" << device.GetEpoch() << ", resets=" << recStats.DeviceResetCount
                  << ", bit-exact re-convergence, 0 leaks)\n";
        return ok;
    }

    bool RunGPUStreamingBackendTests(RHI::RHIType backend,
                                     const std::filesystem::path& workDir,
                                     const std::filesystem::path& loosePath,
                                     const std::filesystem::path& pkgPath,
                                     const std::string& vpagVirtPath,
                                     const std::vector<uint8_t>& cookedKitebin,
                                     const std::filesystem::path& multiPagePath,
                                     const StaticClusterDAGData& multiDAG,
                                     const VirtualGeometryPageData& multiVPAG,
                                     const std::vector<uint8_t>& multiBytes) {
        using namespace RHI;
        const char* backendName = (backend == RHIType::Vulkan) ? "Vulkan" : "Direct3D12";

        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << backendName << " unavailable; skipping GPU streaming tests.\n";
            return true;
        }

        struct BackendGuard {
            ~BackendGuard() {
                RHIPipelineCache::Get().Clear();
                RHIDevice::Get().Shutdown();
                if (RHIShaderCompiler::Get().IsInitialized()) {
                    RHIShaderCompiler::Get().Shutdown();
                }
            }
        } bGuard;

#ifdef KITE_SOURCE_DIR
        RHIShaderLibrary::Get().SetShaderRootDirectory(
            (std::filesystem::path(KITE_SOURCE_DIR) / "Engine" / "Resources" / "Shaders").string());
#else
        RHIShaderLibrary::Get().SetShaderRootDirectory("Engine/Resources/Shaders");
#endif

        if (!RHIShaderCompiler::Get().IsInitialized() &&
            !Check(RHIShaderCompiler::Get().Init(), "RHIShaderCompiler::Init failed")) {
            return false;
        }

        bool ok = true;
        const std::filesystem::path stressPkgPath = workDir / "stress_multi_15p.ktpk";
        const std::filesystem::path flyLoose0 = workDir / "fly_loose_0.kitebin";
        const std::filesystem::path flyLoose1 = workDir / "fly_loose_1.kitebin";
        {
            std::string stressErr;
            ok &= Check(FileSystem::WriteBinaryFileAtomically(flyLoose0, multiBytes.data(), multiBytes.size(), &stressErr) &&
                        FileSystem::WriteBinaryFileAtomically(flyLoose1, multiBytes.data(), multiBytes.size(), &stressErr),
                        "Write fly-through loose .kitebin copies: " + stressErr);
            PackageWriter sw;
            sw.SetCompressionEnabled(true);
            ok &= Check(sw.Begin(stressPkgPath) &&
                        sw.AddData("assets/meshes/fly_ktpk_0.kitebin", multiBytes.data(), multiBytes.size(), UUID(3001ull), 2u, false) &&
                        sw.AddData("assets/meshes/fly_ktpk_1.kitebin", multiBytes.data(), multiBytes.size(), UUID(3002ull), 2u, false) &&
                        sw.Finish(),
                        "Create store-only stress KTPK v2: " + sw.GetLastError());
        }

        ok &= TestSubtest8_FixedSlotPagePoolAndTelemetry(backendName);
        ok &= TestSubtest9_GPUPageRequestRingDeduplication(backendName);
        ok &= TestSubtest10_EndToEndAsyncStreamingLoop(
            backendName, loosePath, pkgPath, vpagVirtPath, cookedKitebin);
        ok &= TestSubtest11_DependencyGateAndAtomicGPUFixup(
            backendName, multiPagePath, multiVPAG);
        ok &= TestSubtest12_WeightedLRUEvictionAndTopologyClosure(
            backendName, multiPagePath, multiVPAG);
        ok &= TestSubtest13_GPUWatertightCutAndAncestorFallback(
            backendName, multiPagePath, multiDAG, multiVPAG);
        ok &= TestSubtest14_PoolCapsAndFlyThroughStress(
            backendName, workDir, stressPkgPath, flyLoose0, flyLoose1, multiDAG, multiVPAG);
        ok &= TestSubtest15_MidStreamUnloadAndReregisterStress(
            backendName, stressPkgPath, flyLoose0, multiVPAG);
        ok &= TestSubtest16_SimulatedDeviceResetRecovery(
            backendName, backend, stressPkgPath, flyLoose0, multiDAG, multiVPAG);
        ok &= Check(!device.GetFirstError().has_value(),
                    std::string(backendName) + " must record 0 RHI errors");
        device.WaitIdle();
        return ok;
    }

} // namespace

int main() {
    struct GlobalCleanupGuard {
        ~GlobalCleanupGuard() {
            if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                JobSystem::Shutdown();
            }
            MemoryTelemetryRegistry::Get().Shutdown();
            Log::Shutdown();
        }
    } globalGuard;

    bool allPassed = true;
    std::cout << "=== KiteM26StreamingTests (M26-E1.1, M26-E1.2, M26-E1.3 & M26-E2.1) ===\n";

    const std::filesystem::path workDir =
        std::filesystem::path(KITE_SOURCE_DIR) / "build" / "agent-runs" / "m26-e1-streaming-test";
    std::error_code ec;
    std::filesystem::remove_all(workDir, ec);
    std::filesystem::create_directories(workDir, ec);

    allPassed &= TestSubtest1_CoreLZ4Helpers();
    allPassed &= TestSubtest2_DeterministicVPAGAndTopology();
    allPassed &= TestSubtest3_OneMillionTrianglePageScale();

    const KiteMeshSource src8k = MakeDenseWaveGridMesh(64u);
    std::vector<uint8_t> cookedKitebin;
    allPassed &= TestSubtest4_DerivedCacheAndCorruptionFallback(workDir, src8k, cookedKitebin);

    // Build a 15-page multi-level VPAG fixture (8-16 KB pages) for M26-E1.3/E2.1 dependency gate, LRU, fly-through & reset tests.
    const std::filesystem::path multiPagePath = workDir / "multi_page_15p.kitebin";
    StaticClusterDAGData multiDAG{};
    VirtualGeometryPageData multiVPAG{};
    std::vector<uint8_t> multiBytes;
    {
        VirtualGeometryPageProfile smallProf{};
        smallProf.TargetPageBytes = 8192u;
        smallProf.MaxPageBytes = 16384u;
        smallProf.CompressStreamingPages = true;
        smallProf.AllowSmallTestPageBudget = true;
        allPassed &= Check(AssetSerializer::SerializeKiteBinaryWithDerived(
                               src8k,
                               multiBytes,
                               SHA256Digest{},
                               StaticMeshLODProfile{}, true,
                               StaticMeshletProfile{}, true,
                               {}, nullptr, nullptr,
                               StaticClusterDAGProfile{}, true, &multiDAG,
                               smallProf, true, &multiVPAG),
                           "Serialize 15-page VPAG test fixture");
        std::ofstream mf(multiPagePath, std::ios::binary | std::ios::trunc);
        allPassed &= Check(mf.is_open(), "Open multi_page_15p.kitebin for write");
        if (mf.is_open()) {
            mf.write(reinterpret_cast<const char*>(multiBytes.data()), static_cast<std::streamsize>(multiBytes.size()));
            mf.flush();
        }
    }

    const std::filesystem::path pkgPath = workDir / "test_streaming.ktpk";
    const std::filesystem::path loosePath = workDir / "loose_wavegrid8k.kitebin";
    std::string vpagVirtPath;
    if (!cookedKitebin.empty() && !multiVPAG.Empty()) {
        allPassed &= TestSubtest5_StoreOnlyKTPKv2AndTryReadEntryRange(workDir, cookedKitebin, pkgPath, vpagVirtPath);
        allPassed &= TestSubtest6_O1StreamingOpenAndDecode(workDir, pkgPath, vpagVirtPath, cookedKitebin);
        allPassed &= TestSubtest7_ConcurrentJobSystemRangeStreaming(workDir, pkgPath, vpagVirtPath, cookedKitebin);

        allPassed &= RunGPUStreamingBackendTests(
            RHI::RHIType::Direct3D12, workDir, loosePath, pkgPath, vpagVirtPath, cookedKitebin,
            multiPagePath, multiDAG, multiVPAG, multiBytes);
        allPassed &= RunGPUStreamingBackendTests(
            RHI::RHIType::Vulkan, workDir, loosePath, pkgPath, vpagVirtPath, cookedKitebin,
            multiPagePath, multiDAG, multiVPAG, multiBytes);
    } else {
        allPassed = false;
    }

    std::filesystem::remove_all(workDir, ec);
    std::cout << (allPassed ? "=== KiteM26StreamingTests PASSED ===\n"
                            : "=== KiteM26StreamingTests FAILED ===\n");
    return allPassed ? 0 : 1;
}
