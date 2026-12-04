#include <Kite/AssetSerializer.hpp>
#include <Kite/Compression.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/DerivedCacheStore.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GeometryCooker.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Package.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/VirtualGeometryPage.hpp>

#include <glm/glm.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <numeric>
#include <string>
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
            1001ull, "meshes/wavegrid8k.kite", srcHash, profileHash,
            req.LODProfile, true, req.MeshletProfile, true, req.ClusterDAGProfile, true, req.VPAGProfile, true);

        VirtualGeometryPageProfile altVpag = req.VPAGProfile;
        altVpag.TargetPageBytes = 20u * 1024u;
        const SHA256Digest key2 = GeometryCooker::ComputeStaticMeshProductKey(
            1001ull, "meshes/wavegrid8k.kite", srcHash, profileHash,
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

} // namespace

int main() {
    bool allPassed = true;
    std::cout << "=== KiteM26StreamingTests (M26-E1.1) ===\n";

    const std::filesystem::path workDir =
        std::filesystem::path(KITE_SOURCE_DIR) / "build" / "agent-runs" / "m26-e1-1-test";
    std::error_code ec;
    std::filesystem::remove_all(workDir, ec);
    std::filesystem::create_directories(workDir, ec);

    allPassed &= TestSubtest1_CoreLZ4Helpers();
    allPassed &= TestSubtest2_DeterministicVPAGAndTopology();
    allPassed &= TestSubtest3_OneMillionTrianglePageScale();

    const KiteMeshSource src8k = MakeDenseWaveGridMesh(64u);
    std::vector<uint8_t> cookedKitebin;
    allPassed &= TestSubtest4_DerivedCacheAndCorruptionFallback(workDir, src8k, cookedKitebin);

    const std::filesystem::path pkgPath = workDir / "test_streaming.ktpk";
    std::string vpagVirtPath;
    if (!cookedKitebin.empty()) {
        allPassed &= TestSubtest5_StoreOnlyKTPKv2AndTryReadEntryRange(workDir, cookedKitebin, pkgPath, vpagVirtPath);
        allPassed &= TestSubtest6_O1StreamingOpenAndDecode(workDir, pkgPath, vpagVirtPath, cookedKitebin);
        allPassed &= TestSubtest7_ConcurrentJobSystemRangeStreaming(workDir, pkgPath, vpagVirtPath, cookedKitebin);
    } else {
        allPassed = false;
    }

    std::filesystem::remove_all(workDir, ec);
    std::cout << (allPassed ? "=== KiteM26StreamingTests PASSED ===\n"
                            : "=== KiteM26StreamingTests FAILED ===\n");
    return allPassed ? 0 : 1;
}
