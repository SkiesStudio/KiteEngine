#include <Axle/AssetSerializer.hpp>
#include <Axle/CryptoHash.hpp>
#include <Axle/DerivedCacheStore.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Log.hpp>
#include <Axle/Package.hpp>
#include <Axle/Path.hpp>
#include <Axle/ProjectCooker.hpp>
#include <Axle/SectionedBinaryContainer.hpp>
#include <Axle/StaticMeshLOD.hpp>
#include <Axle/StaticMeshlet.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#define DC_CHECK(cond, msg)                                                           \
    do {                                                                              \
        if (!(cond)) {                                                                \
            std::cerr << "[FAIL] " << (msg) << " (" << __FILE__ << ":" << __LINE__    \
                      << ")\n";                                                       \
            return false;                                                             \
        }                                                                             \
    } while (0)

namespace {

    struct ScopedTempDir {
        std::filesystem::path PrevAssetDir;
        std::filesystem::path Root;

        explicit ScopedTempDir(const std::string& tag)
            : PrevAssetDir(Axle::FileSystem::GetAssetDirectory()) {
            const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
            Root = std::filesystem::temp_directory_path() / (tag + "_" + std::to_string(tick));
            std::filesystem::create_directories(Root);
        }

        ~ScopedTempDir() {
            Axle::FileSystem::UnmountPackage();
            Axle::FileSystem::SetAssetDirectory(PrevAssetDir);
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    Axle::AxleMeshSource MakeSampleMesh(const std::string& name, float offsetX) {
        Axle::AxleMeshSource mesh;
        mesh.Name = name;
        mesh.Vertices = {
            { 0.0f + offsetX, 0.0f, 0.0f },
            { 1.0f + offsetX, 0.0f, 0.0f },
            { 0.0f + offsetX, 1.0f, 0.0f }
        };
        mesh.Normals = {
            { 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, 1.0f }
        };
        mesh.UVs = {
            { 0.0f, 0.0f },
            { 1.0f, 0.0f },
            { 0.0f, 1.0f }
        };
        mesh.Indices = { 0u, 1u, 2u };
        mesh.BoundingSize = { 1.0f, 1.0f, 0.1f };
        mesh.HalfExtent = { 0.5f, 0.5f, 0.05f };
        return mesh;
    }

    bool TestAXDCLayoutAndHashes() {
        using namespace Axle;

        static_assert(sizeof(AXDCHeader) == 80, "AXDCHeader must be 80 bytes");
        static_assert(sizeof(AXDCSectionEntry) == 40, "AXDCSectionEntry must be 40 bytes");
        static_assert(offsetof(AXDCHeader, PayloadOffset64) == 24, "PayloadOffset64 8-byte aligned");
        static_assert(offsetof(AXDCHeader, TotalSize64) == 32, "TotalSize64 8-byte aligned");
        static_assert(offsetof(AXDCHeader, ProductKey) == 40, "ProductKey offset 40");
        static_assert(offsetof(AXDCSectionEntry, Offset64) == 16, "Offset64 8-byte aligned");
        static_assert(offsetof(AXDCSectionEntry, Size64) == 24, "Size64 8-byte aligned");

        // NIST SHA-256 vectors & IEEE CRC32 check
        DC_CHECK(SHA256Hasher::ComputeString("").ToHex() ==
                 "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
                 "SHA-256 empty vector matches NIST");
        DC_CHECK(SHA256Hasher::ComputeString("abc").ToHex() ==
                 "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
                 "SHA-256 'abc' vector matches NIST");
        DC_CHECK(SHA256Hasher::ComputeString("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq").ToHex() ==
                 "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
                 "SHA-256 multi-block vector matches NIST");
        DC_CHECK(ComputeCRC32("123456789", 9) == 0xCBF43926u,
                 "IEEE CRC32 standard vector matches");

        SHA256Digest parsed{};
        DC_CHECK(SHA256Digest::FromHex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", parsed) &&
                 parsed == SHA256Hasher::ComputeString("abc"),
                 "SHA256Digest hex round-trip");

        // Duplicate section rejected cleanly
        const SHA256Digest key = SHA256Hasher::ComputeString("test-key");
        SectionedBinaryWriter::SectionInput dupA{};
        std::memcpy(dupA.FourCC, "BASE", 4);
        dupA.Data = { 1, 2, 3, 4 };
        std::vector<uint8_t> bytes;
        std::string err;
        DC_CHECK(!SectionedBinaryWriter::Serialize("MESH", key, { dupA, dupA }, bytes, 0, &err),
                 "Duplicate AXDC section FourCC rejected");

        // Serialize + Parse + Tamper rejection
        SectionedBinaryWriter::SectionInput optSec{};
        std::memcpy(optSec.FourCC, "META", 4);
        optSec.Flags = AXDC_SECTION_OPTIONAL_FALLBACK;
        optSec.SchemaVersion = 2;
        optSec.Data = { 9, 8, 7 };

        DC_CHECK(SectionedBinaryWriter::Serialize("TEX2", key, { dupA, optSec }, bytes, 7, &err),
                 "SectionedBinaryWriter::Serialize succeeds");
        SectionedBinaryReader reader;
        DC_CHECK(reader.Parse(bytes, "TEX2", &err) && reader.ValidateAllSections(&err) &&
                 reader.ProductKey() == key && reader.Header().Flags == 7 && reader.Sections().size() == 2,
                 "SectionedBinaryReader parses & validates cleanly");
        const auto* baseSec = reader.FindSection("BASE");
        DC_CHECK(baseSec != nullptr, "BASE section found");
        const size_t baseOff = static_cast<size_t>(baseSec->Offset64);

        DC_CHECK(!reader.Parse(bytes, "MESH", &err), "Wrong domain FourCC rejected");

        // Tamper header CRC
        auto tamperedHdr = bytes;
        tamperedHdr[12] ^= 0xFF;
        DC_CHECK(!reader.Parse(tamperedHdr, "TEX2", &err), "Tampered AXDC header rejected");

        // Tamper mandatory section payload
        auto tamperedSec = bytes;
        tamperedSec[baseOff] ^= 0xFF;
        DC_CHECK(reader.Parse(tamperedSec, "TEX2", &err) && !reader.ValidateMandatorySections(&err),
                 "Tampered mandatory section CRC detected cleanly");

        return true;
    }

    bool TestAxleBinV3AndM23OptionalFallback() {
        using namespace Axle;

        const AxleMeshSource mesh = MakeSampleMesh("HeroCube", 2.5f);
        const SHA256Digest key = SHA256Hasher::ComputeString("HeroCubeKey");

        const StaticMeshLODBuildResult lodBuild = StaticMeshLODBuilder::Build(mesh);
        DC_CHECK(lodBuild.Success, "Built real LODS chain for HeroCube");
        SectionedBinaryWriter::SectionInput lods{};
        DC_CHECK(StaticMeshLODBuilder::MakeLODSectionInput(lodBuild.Chain, lods), "Encoded real LODS section");

        const StaticMeshletBuildResult mshlBuild = StaticMeshletBuilder::Build(mesh);
        DC_CHECK(mshlBuild.Success, "Built real MSHL payload for HeroCube");
        SectionedBinaryWriter::SectionInput mshl{};
        DC_CHECK(StaticMeshletBuilder::MakeMeshletSectionInput(mshlBuild.Data, mshl), "Encoded real MSHL section");

        SectionedBinaryWriter::SectionInput cdagFuture{};
        std::memcpy(cdagFuture.FourCC, "CDAG", 4);
        cdagFuture.SchemaVersion = 99; // future incompatible M23 schema
        cdagFuture.Flags = AXDC_SECTION_OPTIONAL_FALLBACK;
        cdagFuture.Data = { 0x01, 0x02, 0x03 };

        // 1. Clean M23-ready v3 container with real LODS payload
        std::vector<uint8_t> cleanBytes;
        DC_CHECK(AssetSerializer::SerializeAxleBinaryToMemory(mesh, cleanBytes, key, { lods, mshl }),
                 "Serialize AXDC v3 with optional M23 sections");

        AxleMeshSource decoded;
        AxleBinaryLoadDiagnostics diag;
        DC_CHECK(AssetSerializer::DeserializeAxleBinaryFromMemory(cleanBytes, decoded, &diag) &&
                 diag.FormatVersion == 3 && !diag.UsedOptionalFallback && diag.Warnings.empty() &&
                 diag.HasDerivedLODs && diag.DerivedLODCount == 4u && decoded.DerivedLODs.Levels.size() == 4u,
                 "Clean AXDC v3 deserializes real LODS section with zero fallback warnings");
        DC_CHECK(decoded.Name == mesh.Name && decoded.Vertices == mesh.Vertices &&
                 decoded.Normals == mesh.Normals && decoded.UVs == mesh.UVs && decoded.Indices == mesh.Indices,
                 "Decoded BASE LOD0 geometry matches authored mesh");

        // 1b. Corrupt LODS CRC32 -> falls back cleanly to BASE LOD0
        SectionedBinaryReader reader;
        DC_CHECK(reader.Parse(cleanBytes, "MESH"), "Parse AXDC MESH");
        const auto* lodsEntry = reader.FindSection("LODS");
        DC_CHECK(lodsEntry != nullptr, "LODS section present");
        auto corruptLodsBytes = cleanBytes;
        corruptLodsBytes[static_cast<size_t>(lodsEntry->Offset64)] ^= 0xFF;

        AxleBinaryLoadDiagnostics corruptLodsDiag;
        AxleMeshSource fallbackFromCorruptLods;
        DC_CHECK(AssetSerializer::DeserializeAxleBinaryFromMemory(corruptLodsBytes, fallbackFromCorruptLods, &corruptLodsDiag) &&
                 corruptLodsDiag.UsedOptionalFallback && !corruptLodsDiag.HasDerivedLODs &&
                 corruptLodsDiag.DerivedLODCount == 1u &&
                 fallbackFromCorruptLods.DerivedLODs.Levels.size() == 1u &&
                 fallbackFromCorruptLods.DerivedLODs.Levels[0].Positions == mesh.Vertices &&
                 fallbackFromCorruptLods.DerivedLODs.Levels[0].Indices == mesh.Indices,
                 "Corrupt optional LODS CRC falls back safely to valid 1-level BASE LOD0");

        // 1c. Valid-CRC malformed LODS inner payload -> falls back cleanly to BASE LOD0
        SectionedBinaryWriter::SectionInput badLodsInner{};
        std::memcpy(badLodsInner.FourCC, "LODS", 4);
        badLodsInner.SchemaVersion = AssetSerializer::AXLEBIN_M23_OPTIONAL_SCHEMA_VERSION;
        badLodsInner.Flags = AXDC_SECTION_OPTIONAL_FALLBACK;
        badLodsInner.Data = { 0x10, 0x20, 0x30, 0x40, 0x50 };
        std::vector<uint8_t> malformedLodsBytes;
        DC_CHECK(AssetSerializer::SerializeAxleBinaryToMemory(mesh, malformedLodsBytes, key, { badLodsInner }),
                 "Serialize AXDC v3 with valid-CRC malformed LODS payload");
        AxleBinaryLoadDiagnostics badInnerDiag;
        AxleMeshSource fallbackFromMalformed;
        DC_CHECK(AssetSerializer::DeserializeAxleBinaryFromMemory(malformedLodsBytes, fallbackFromMalformed, &badInnerDiag) &&
                 badInnerDiag.UsedOptionalFallback && !badInnerDiag.HasDerivedLODs &&
                 fallbackFromMalformed.DerivedLODs.Levels.size() == 1u &&
                 fallbackFromMalformed.DerivedLODs.Levels[0].Positions == mesh.Vertices,
                 "Malformed inner LODS payload falls back safely to valid BASE LOD0");

        // 2. Corrupt optional MSHL payload -> falls back to BASE LOD0 cleanly with diagnostic warning
        const auto* mshlEntry = reader.FindSection("MSHL");
        DC_CHECK(mshlEntry != nullptr, "MSHL section present");
        auto corruptOptBytes = cleanBytes;
        corruptOptBytes[static_cast<size_t>(mshlEntry->Offset64)] ^= 0xFF;

        AxleBinaryLoadDiagnostics corruptOptDiag;
        AxleMeshSource fallbackFromCorrupt;
        DC_CHECK(AssetSerializer::DeserializeAxleBinaryFromMemory(corruptOptBytes, fallbackFromCorrupt, &corruptOptDiag) &&
                 corruptOptDiag.UsedOptionalFallback && !corruptOptDiag.Warnings.empty() &&
                 fallbackFromCorrupt.Vertices == mesh.Vertices && fallbackFromCorrupt.Indices == mesh.Indices,
                 "Corrupt optional MSHL falls back safely to BASE LOD0 with diagnostic");

        // 3. Incompatible optional CDAG version -> falls back to BASE LOD0 cleanly with diagnostic warning
        std::vector<uint8_t> versionMismatchBytes;
        DC_CHECK(AssetSerializer::SerializeAxleBinaryToMemory(mesh, versionMismatchBytes, key, { cdagFuture }),
                 "Serialize AXDC v3 with future optional CDAG version");
        AxleBinaryLoadDiagnostics mismatchDiag;
        AxleMeshSource fallbackFromMismatch;
        DC_CHECK(AssetSerializer::DeserializeAxleBinaryFromMemory(versionMismatchBytes, fallbackFromMismatch, &mismatchDiag) &&
                 mismatchDiag.UsedOptionalFallback && !mismatchDiag.Warnings.empty() &&
                 fallbackFromMismatch.Vertices == mesh.Vertices &&
                 fallbackFromMismatch.DerivedLODs.Levels.size() == 1u,
                 "Version-mismatched optional CDAG falls back safely to BASE LOD0 with diagnostic");

        // 4. Corrupt mandatory BASE section -> hard fail
        const auto* baseEntry = reader.FindSection("BASE");
        DC_CHECK(baseEntry != nullptr, "BASE section present");
        auto corruptBaseBytes = cleanBytes;
        corruptBaseBytes[static_cast<size_t>(baseEntry->Offset64)] ^= 0xFF;
        AxleMeshSource badMesh;
        DC_CHECK(!AssetSerializer::DeserializeAxleBinaryFromMemory(corruptBaseBytes, badMesh),
                 "Corrupt mandatory BASE section rejected");

        return true;
    }

    bool TestDerivedCacheStoreDirectAndConcurrent() {
        using namespace Axle;

        ScopedTempDir sandbox("axle_dcache_direct");
        const auto cacheRoot = sandbox.Root / "Intermediate" / "DerivedCache";
        DerivedCacheStore store(cacheRoot);

        auto makeKey = [](const std::string& tag, const std::string& content) {
            DerivedProductKeyInput in;
            in.CanonicalAssetUUID = 42;
            in.NormalizedPath = tag;
            in.SourceContentHash = SHA256Hasher::ComputeString(content);
            in.CookProfileHash = SHA256Hasher::ComputeString("DevProfile");
            in.ProducerTag = "TestProducer";
            in.ProducerSchemaVersion = 1;
            in.ProducerToolVersion = 1;
            return DerivedCacheStore::ComputeProductKey(in);
        };

        const SHA256Digest keyA = makeKey("a.mesh", "A_V1");
        const SHA256Digest keyB = makeKey("b.mesh", "B_V1");

        auto producePayload = [](const SHA256Digest& key, const std::vector<uint8_t>& body) {
            SectionedBinaryWriter::SectionInput sec{};
            std::memcpy(sec.FourCC, "BASE", 4);
            sec.SchemaVersion = 1;
            sec.Flags = AXDC_SECTION_MANDATORY;
            sec.Data = body;
            std::vector<uint8_t> bytes;
            SectionedBinaryWriter::Serialize("MESH", key, { sec }, bytes);
            return bytes;
        };

        std::vector<uint8_t> outBytes;
        bool fromCache = true;
        std::atomic<int> buildCountA{ 0 };
        std::atomic<int> buildCountB{ 0 };

        DC_CHECK(store.GetOrBuild(keyA, "MESH", [&](std::vector<uint8_t>& out, std::string&) {
            ++buildCountA;
            out = producePayload(keyA, { 1, 2, 3 });
            return true;
        }, outBytes, &fromCache) && !fromCache && buildCountA.load() == 1,
                 "Cold miss builds keyA once");

        DC_CHECK(store.GetOrBuild(keyB, "MESH", [&](std::vector<uint8_t>& out, std::string&) {
            ++buildCountB;
            out = producePayload(keyB, { 4, 5, 6 });
            return true;
        }, outBytes, &fromCache) && !fromCache && buildCountB.load() == 1,
                 "Cold miss builds keyB once");

        // Second lookup hits without invoking producer
        DC_CHECK(store.GetOrBuild(keyA, "MESH", [&](std::vector<uint8_t>& out, std::string&) {
            ++buildCountA;
            out = producePayload(keyA, { 1, 2, 3 });
            return true;
        }, outBytes, &fromCache) && fromCache && buildCountA.load() == 1,
                 "Warm lookup hits keyA cleanly");

        // Edit A -> new keyA2 misses, untouched keyB still hits
        const SHA256Digest keyA2 = makeKey("a.mesh", "A_V2");
        DC_CHECK(store.GetOrBuild(keyA2, "MESH", [&](std::vector<uint8_t>& out, std::string&) {
            ++buildCountA;
            out = producePayload(keyA2, { 7, 8, 9 });
            return true;
        }, outBytes, &fromCache) && !fromCache && buildCountA.load() == 2,
                 "Edited keyA2 invalidates & rebuilds");
        DC_CHECK(store.GetOrBuild(keyB, "MESH", [&](std::vector<uint8_t>& out, std::string&) {
            ++buildCountB;
            out = producePayload(keyB, { 4, 5, 6 });
            return true;
        }, outBytes, &fromCache) && fromCache && buildCountB.load() == 1,
                 "Untouched keyB still reuses cache");

        // Corrupt cached .axdc file on disk -> auto-heals without failing
        const auto pathB = store.GetEntryPath(keyB);
        DC_CHECK(std::filesystem::is_regular_file(pathB), "Sharded .axdc file exists");
        {
            std::ofstream corrupt(pathB, std::ios::binary | std::ios::trunc);
            corrupt << "GARBAGE_CORRUPT_AXDC";
        }
        DC_CHECK(store.GetOrBuild(keyB, "MESH", [&](std::vector<uint8_t>& out, std::string&) {
            ++buildCountB;
            out = producePayload(keyB, { 4, 5, 6 });
            return true;
        }, outBytes, &fromCache) && !fromCache && buildCountB.load() == 2 &&
                 store.GetStats().CorruptAutoRebuilds == 1,
                 "Corrupt cache entry detected and auto-rebuilt");
        DC_CHECK(store.GetOrBuild(keyB, "MESH", [&](std::vector<uint8_t>&, std::string&) {
            ++buildCountB;
            return true;
        }, outBytes, &fromCache) && fromCache && buildCountB.load() == 2,
                 "Auto-rebuilt entry serves subsequent warm hit");

        // Concurrent worker stress across shared + distinct keys
        std::atomic<int> failures{ 0 };
        std::vector<std::thread> threads;
        for (int t = 0; t < 8; ++t) {
            threads.emplace_back([&, t]() {
                DerivedCacheStore workerStore(cacheRoot);
                for (int iter = 0; iter < 5; ++iter) {
                    const SHA256Digest sharedKey = makeKey("concurrent.mesh", "SHARED_" + std::to_string(iter));
                    std::vector<uint8_t> bytes;
                    bool hit = false;
                    std::string err;
                    if (!workerStore.GetOrBuild(sharedKey, "MESH", [&](std::vector<uint8_t>& out, std::string&) {
                            out = producePayload(sharedKey, { static_cast<uint8_t>(iter), 0x42 });
                            return true;
                        }, bytes, &hit, &err)) {
                        ++failures;
                        return;
                    }
                    SectionedBinaryReader r;
                    if (!r.Parse(bytes, "MESH") || !r.ValidateAllSections() || r.ProductKey() != sharedKey) {
                        ++failures;
                        return;
                    }
                }
            });
        }
        for (auto& th : threads) th.join();
        DC_CHECK(failures.load() == 0, "8-thread concurrent DerivedCacheStore writes/reads succeed with 0 tears");

        for (const auto& entry : std::filesystem::recursive_directory_iterator(cacheRoot)) {
            DC_CHECK(entry.path().extension() == ".axdc" || entry.is_directory(),
                     "Zero leftover .tmp files in DerivedCache after concurrent completion");
        }
        return true;
    }

    bool TestProjectCookerParityAndSelectiveReuse() {
        using namespace Axle;

        ScopedTempDir sandbox("axle_dcache_cook");
        const auto projPath = sandbox.Root / "Game.axleproj";
        const auto assets = sandbox.Root / "assets";
        std::filesystem::create_directories(assets / "scenes");
        std::filesystem::create_directories(assets / "meshes");

        FileSystem::WriteTextFile(projPath,
            "Project:\n"
            "  SchemaVersion: 2\n"
            "  Name: DerivedCacheCookTest\n"
            "  StartScene: scenes/Start.axlescene\n"
            "  AssetDirectory: assets\n");
        FileSystem::WriteTextFile(assets / "scenes" / "Start.axlescene",
            "# AxleFileIdentity: 1 100\n"
            "Scene: Start\n"
            "Entities:\n"
            "  - Entity: 1\n"
            "    TagComponent:\n"
            "      Tag: A\n"
            "    MeshInstance3D:\n"
            "      AssetPath: meshes/CubeA.axlemesh\n"
            "  - Entity: 2\n"
            "    TagComponent:\n"
            "      Tag: B\n"
            "    MeshInstance3D:\n"
            "      AssetPath: meshes/CubeB.axlemesh\n");

        const auto meshA = MakeSampleMesh("CubeA", 0.0f);
        const auto meshB = MakeSampleMesh("CubeB", 5.0f);
        DC_CHECK(AssetSerializer::SaveToAxleText(assets / "meshes" / "CubeA.axlemesh", meshA), "Write CubeA.axlemesh");
        DC_CHECK(AssetSerializer::SaveToAxleText(assets / "meshes" / "CubeB.axlemesh", meshB), "Write CubeB.axlemesh");

        auto readPakMeshBytes = [](const std::filesystem::path& pak,
                                   std::vector<uint8_t>& outA,
                                   std::vector<uint8_t>& outB) -> bool {
            Package p;
            if (!p.Open(pak)) return false;
            outA = p.ReadEntry("meshes/.cache/CubeA.axlebin");
            outB = p.ReadEntry("meshes/.cache/CubeB.axlebin");
            p.Close();
            return !outA.empty() && !outB.empty();
        };

        // 1. Direct cook with DerivedCache disabled
        CookSettings noCacheSettings;
        noCacheSettings.ProjectPath = projPath;
        noCacheSettings.AssetDirectory = assets;
        noCacheSettings.OutputDirectory = sandbox.Root / "OutClean";
        noCacheSettings.BakeMeshesToBinary = true;
        noCacheSettings.IncludeShaders = false;
        noCacheSettings.CopyExecutables = false;
        noCacheSettings.EnableDerivedCache = false;
        const CookResult rClean = ProjectCooker::CookProject(noCacheSettings);
        DC_CHECK(rClean.Success, "Clean no-cache cook succeeds: " + rClean.ErrorMessage);
        std::vector<uint8_t> cleanA, cleanB;
        DC_CHECK(readPakMeshBytes(rClean.PackagePath, cleanA, cleanB), "Read clean .axlebin entries");

        // Verify mounted VFS LoadFromAxleBinary decodes AXDC v3 from Data.axlepak cleanly
        {
            FileSystem::SetAssetDirectory(assets);
            FileSystem::MountPackage(rClean.PackagePath);
            AxleMeshSource vfsMeshA;
            AxleBinaryLoadDiagnostics vfsDiag;
            DC_CHECK(AssetSerializer::LoadFromAxleBinary("meshes/.cache/CubeA.axlebin", vfsMeshA, &vfsDiag) &&
                     vfsDiag.FormatVersion == 3 && vfsMeshA.Vertices == meshA.Vertices && vfsMeshA.Normals == meshA.Normals,
                     "Mounted Data.axlepak serves AXDC v3 .axlebin cleanly");
            FileSystem::UnmountPackage();
        }

        // 2. Cold DerivedCache cook -> 2 misses, byte-identical output
        CookSettings cacheSettings = noCacheSettings;
        cacheSettings.OutputDirectory = sandbox.Root / "OutCached";
        cacheSettings.EnableDerivedCache = true;
        const CookResult rCold = ProjectCooker::CookProject(cacheSettings);
        DC_CHECK(rCold.Success && rCold.DerivedCacheMisses == 2 && rCold.DerivedCacheHits == 0,
                 "Cold DerivedCache cook records 2 misses, 0 hits");
        std::vector<uint8_t> coldA, coldB;
        DC_CHECK(readPakMeshBytes(rCold.PackagePath, coldA, coldB) && coldA == cleanA && coldB == cleanB,
                 "Cold cached .axlebin entries match clean cook byte-for-byte");

        // 3. Warm DerivedCache cook -> 2 hits, byte-identical output
        const CookResult rWarm = ProjectCooker::CookProject(cacheSettings);
        DC_CHECK(rWarm.Success && rWarm.DerivedCacheHits == 2 && rWarm.DerivedCacheMisses == 0,
                 "Warm DerivedCache cook records 2 hits, 0 misses");
        std::vector<uint8_t> warmA, warmB;
        DC_CHECK(readPakMeshBytes(rWarm.PackagePath, warmA, warmB) && warmA == cleanA && warmB == cleanB,
                 "Warm cached .axlebin entries match clean cook byte-for-byte");

        // 4. Modify CubeA only -> 1 hit (CubeB) + 1 miss (CubeA)
        std::vector<std::filesystem::path> preEditCacheFiles;
        for (const auto& e : std::filesystem::recursive_directory_iterator(sandbox.Root / "Intermediate" / "DerivedCache")) {
            if (e.is_regular_file() && e.path().extension() == ".axdc") {
                preEditCacheFiles.push_back(e.path());
            }
        }
        const auto meshA2 = MakeSampleMesh("CubeA_Modified", 12.0f);
        DC_CHECK(AssetSerializer::SaveToAxleText(assets / "meshes" / "CubeA.axlemesh", meshA2), "Update CubeA.axlemesh");
        const CookResult rIncr = ProjectCooker::CookProject(cacheSettings);
        DC_CHECK(rIncr.Success && rIncr.DerivedCacheHits == 1 && rIncr.DerivedCacheMisses == 1,
                 "Editing only CubeA reuses CubeB cache hit and rebuilds CubeA");

        // 5. Corrupt the newly written active CubeA_Modified .axdc file on disk -> self-heals during next cook!
        std::filesystem::path activeCacheFile;
        for (const auto& e : std::filesystem::recursive_directory_iterator(sandbox.Root / "Intermediate" / "DerivedCache")) {
            if (e.is_regular_file() && e.path().extension() == ".axdc") {
                if (std::find(preEditCacheFiles.begin(), preEditCacheFiles.end(), e.path()) == preEditCacheFiles.end()) {
                    activeCacheFile = e.path();
                    break;
                }
            }
        }
        DC_CHECK(!activeCacheFile.empty(), "Found active CubeA_Modified .axdc file to corrupt");
        {
            std::ofstream bad(activeCacheFile, std::ios::binary | std::ios::trunc);
            bad << "CORRUPT_CACHE";
        }
        const CookResult rHeal = ProjectCooker::CookProject(cacheSettings);
        DC_CHECK(rHeal.Success && rHeal.DerivedCacheHits == 1 && rHeal.DerivedCacheMisses == 1,
                 "Corrupt DerivedCache entry auto-recovers seamlessly during ProjectCooker");

        return true;
    }

} // namespace

int main() {
    Axle::Log::Init();

    bool ok = true;
    ok &= TestAXDCLayoutAndHashes();
    ok &= TestAxleBinV3AndM23OptionalFallback();
    ok &= TestDerivedCacheStoreDirectAndConcurrent();
    ok &= TestProjectCookerParityAndSelectiveReuse();

    if (!ok) {
        std::cerr << "DerivedCacheUnitTests FAILED\n";
        return 1;
    }
    std::cout << "DerivedCacheUnitTests PASSED\n";
    return 0;
}
