#include <Kite/AssetSerializer.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/DerivedCacheStore.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GPUIndirectCuller.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/GeometryCooker.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Package.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneMeshResourceResolver.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/StaticMeshLOD.hpp>
#include <Kite/StaticMeshlet.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#define MSHL_CHECK(cond, msg)                                                                  \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";    \
            return false;                                                                      \
        }                                                                                      \
    } while (0)

namespace {
    using namespace Kite;
    using namespace Kite::RHI;

    KiteMeshSource MakeUVSphereSource(uint32_t rings, uint32_t sectors, float radius, const char* name) {
        KiteMeshSource mesh;
        mesh.Name = name;
        constexpr float kPi = 3.14159265358979323846f;
        for (uint32_t r = 0u; r <= rings; ++r) {
            const float v = static_cast<float>(r) / static_cast<float>(rings);
            const float theta = v * kPi;
            const float sinTheta = std::sin(theta);
            const float cosTheta = std::cos(theta);
            for (uint32_t s = 0u; s <= sectors; ++s) {
                const float u = static_cast<float>(s) / static_cast<float>(sectors);
                const float phi = u * 2.0f * kPi;
                const glm::vec3 n(std::cos(phi) * sinTheta, cosTheta, std::sin(phi) * sinTheta);
                mesh.Vertices.push_back(n * radius);
                mesh.Normals.push_back(glm::normalize(n));
                mesh.UVs.push_back(glm::vec2(u, v));
            }
        }
        const uint32_t rowStride = sectors + 1u;
        for (uint32_t r = 0u; r < rings; ++r) {
            for (uint32_t s = 0u; s < sectors; ++s) {
                const uint32_t i0 = r * rowStride + s;
                const uint32_t i1 = i0 + 1u;
                const uint32_t i2 = (r + 1u) * rowStride + s;
                const uint32_t i3 = i2 + 1u;
                mesh.Indices.push_back(i0); mesh.Indices.push_back(i2); mesh.Indices.push_back(i1);
                mesh.Indices.push_back(i1); mesh.Indices.push_back(i2); mesh.Indices.push_back(i3);
            }
        }
        mesh.BoundingSize = glm::vec3(radius * 2.0f);
        mesh.HalfExtent = glm::vec3(radius);
        return mesh;
    }

    KiteMeshSource MakeTwoMaterialGridSource(uint32_t nx,
                                               uint32_t nz,
                                               std::vector<StaticMeshMaterialRange>& outRanges) {
        KiteMeshSource mesh;
        mesh.Name = "TwoMaterialGrid";
        outRanges.clear();
        const uint32_t halfX = nx / 2u;
        auto appendPatch = [&](uint32_t xStart, uint32_t xEnd, uint32_t matSlot, float uvBias) {
            const uint32_t cols = xEnd - xStart;
            const uint32_t baseV = static_cast<uint32_t>(mesh.Vertices.size());
            const uint32_t idxStart = static_cast<uint32_t>(mesh.Indices.size());
            for (uint32_t z = 0u; z <= nz; ++z) {
                for (uint32_t x = xStart; x <= xEnd; ++x) {
                    const float fx = (static_cast<float>(x) / static_cast<float>(nx)) * 2.0f - 1.0f;
                    const float fz = (static_cast<float>(z) / static_cast<float>(nz)) * 2.0f - 1.0f;
                    const float fy = 0.2f * std::sin(fx * 5.0f) * std::cos(fz * 4.0f);
                    mesh.Vertices.push_back(glm::vec3(fx * 3.0f, fy, fz * 3.0f));
                    mesh.Normals.push_back(glm::vec3(0.0f, 1.0f, 0.0f));
                    mesh.UVs.push_back(glm::vec2(uvBias + 0.5f * (fx + 1.0f), 0.5f * (fz + 1.0f)));
                }
            }
            const uint32_t row = cols + 1u;
            for (uint32_t z = 0u; z < nz; ++z) {
                for (uint32_t x = 0u; x < cols; ++x) {
                    const uint32_t i0 = baseV + z * row + x;
                    const uint32_t i1 = i0 + 1u;
                    const uint32_t i2 = baseV + (z + 1u) * row + x;
                    const uint32_t i3 = i2 + 1u;
                    mesh.Indices.push_back(i0); mesh.Indices.push_back(i2); mesh.Indices.push_back(i1);
                    mesh.Indices.push_back(i1); mesh.Indices.push_back(i2); mesh.Indices.push_back(i3);
                }
            }
            outRanges.push_back({ matSlot, idxStart, static_cast<uint32_t>(mesh.Indices.size()) - idxStart });
        };
        appendPatch(0u, halfX, 0u, 0.0f);
        appendPatch(halfX, nx, 2u, 4.0f);
        mesh.BoundingSize = glm::vec3(6.0f, 1.0f, 6.0f);
        mesh.HalfExtent = glm::vec3(3.0f, 0.5f, 3.0f);
        return mesh;
    }

    KiteMeshSource MakeUnitBoxSource() {
        KiteMeshSource box;
        box.Name = "UnitBox";
        const glm::vec3 corners[8] = {
            {-0.5f, -0.5f, -0.5f}, { 0.5f, -0.5f, -0.5f}, { 0.5f,  0.5f, -0.5f}, {-0.5f,  0.5f, -0.5f},
            {-0.5f, -0.5f,  0.5f}, { 0.5f, -0.5f,  0.5f}, { 0.5f,  0.5f,  0.5f}, {-0.5f,  0.5f,  0.5f}
        };
        box.Vertices.assign(std::begin(corners), std::end(corners));
        box.Normals.assign(8, glm::vec3(0.0f, 1.0f, 0.0f));
        box.UVs.assign(8, glm::vec2(0.0f));
        box.Indices = {
            0,2,1, 0,3,2,
            4,5,6, 4,6,7,
            0,4,7, 0,7,3,
            1,2,6, 1,6,5,
            3,7,6, 3,6,2,
            0,1,5, 0,5,4
        };
        box.BoundingSize = glm::vec3(1.0f);
        box.HalfExtent = glm::vec3(0.5f);
        return box;
    }

    // -------------------------------------------------------------------------
    // CPU Tests (C23-06.1 & C23-06.2)
    // -------------------------------------------------------------------------

    bool TestMeshletConstructionLimitsAndCorrespondence() {
        const KiteMeshSource sphere = MakeUVSphereSource(32u, 32u, 2.0f, "DenseSphere");
        GeometryCookRequest sphereReq;
        const StaticMeshletBuildResult res1 = GeometryCooker::BuildStaticMeshlets(sphere, sphereReq);
        const StaticMeshletBuildResult res2 = GeometryCooker::BuildStaticMeshlets(sphere, sphereReq);
        MSHL_CHECK(res1.Success && res2.Success, "Build flat meshlets for dense UV sphere");
        MSHL_CHECK(res1.Data == res2.Data, "Flat meshlet construction is strictly deterministic");
        MSHL_CHECK(res1.Data.Meshlets.size() > 16u, "Dense 2048-tri sphere partitions into multiple meshlets");
        MSHL_CHECK(StaticMeshletBuilder::Validate(res1.Data, &sphere), "Dense sphere meshlets validate against source");

        uint32_t coneCullableCount = 0u;
        uint32_t clusterBoundaryCount = 0u;
        for (const auto& m : res1.Data.Meshlets) {
            MSHL_CHECK(m.VertexCount <= 64u && m.TriangleCount <= 126u, "Respect default <=64v / <=126t meshlet profile");
            if ((m.Flags & kStaticMeshletFlagConeCullable) != 0u) ++coneCullableCount;
            if ((m.Flags & kStaticMeshletFlagHasClusterBoundary) != 0u && m.LockedBoundaryEdgeCount > 0u) {
                ++clusterBoundaryCount;
            }
        }
        MSHL_CHECK(coneCullableCount > res1.Data.Meshlets.size() / 2u,
                   "Smooth curved sphere meshlets emit usable normal cones");
        MSHL_CHECK(clusterBoundaryCount == res1.Data.Meshlets.size(),
                   "Partitioned meshlets record locked inter-cluster boundary metadata");

        std::vector<uint32_t> expanded;
        res1.Data.BuildExpandedIndices(expanded);
        MSHL_CHECK(expanded.size() == sphere.Indices.size(), "Expanded meshlet indices match source triangle count");

        std::vector<StaticMeshMaterialRange> matRanges;
        const KiteMeshSource grid = MakeTwoMaterialGridSource(24u, 24u, matRanges);
        GeometryCookRequest gridReq;
        gridReq.MaterialRanges = matRanges;
        gridReq.LockedVertexMask.assign(grid.Vertices.size(), 0u);
        gridReq.LockedVertexMask[0] = 1u;
        const StaticMeshletBuildResult gridRes = GeometryCooker::BuildStaticMeshlets(grid, gridReq);
        MSHL_CHECK(gridRes.Success && StaticMeshletBuilder::Validate(gridRes.Data, &grid),
                   "Multi-material open-border grid meshlets build & validate cleanly");

        bool sawSlot0 = false, sawSlot2 = false, sawBorder = false, sawSeam = false;
        for (const auto& m : gridRes.Data.Meshlets) {
            MSHL_CHECK(m.MaterialSlot == 0u || m.MaterialSlot == 2u, "Meshlet inherits exact material slot");
            if (m.MaterialSlot == 0u) sawSlot0 = true;
            if (m.MaterialSlot == 2u) sawSlot2 = true;
            if ((m.Flags & kStaticMeshletFlagHasOpenBorder) != 0u) sawBorder = true;
            if ((m.Flags & kStaticMeshletFlagHasMaterialSeam) != 0u && m.BoundaryVertexMask != 0ull) sawSeam = true;
        }
        MSHL_CHECK(sawSlot0 && sawSlot2 && sawBorder && sawSeam,
                   "Multi-material meshlets preserve material slots, open borders, and seam locks");

        const KiteMeshSource box = MakeUnitBoxSource();
        const StaticMeshletBuildResult boxRes = GeometryCooker::BuildStaticMeshlets(box);
        MSHL_CHECK(boxRes.Success && boxRes.Data.Meshlets.size() == 1u, "12-tri unit box fits in single meshlet");
        MSHL_CHECK((boxRes.Data.Meshlets[0].Flags & kStaticMeshletFlagConeCullable) == 0u,
                   "All-direction closed box meshlet is safely marked non-cone-cullable");
        return true;
    }

    bool TestMSHLCodecTamperingAndFallback() {
        const KiteMeshSource sphere = MakeUVSphereSource(24u, 24u, 1.5f, "CodecSphere");
        const StaticMeshletBuildResult mBuild = StaticMeshletBuilder::Build(sphere);
        MSHL_CHECK(mBuild.Success, "Build CodecSphere meshlets");

        std::vector<uint8_t> mshlBytes;
        std::string err;
        MSHL_CHECK(StaticMeshletBuilder::SerializeMeshletSection(mBuild.Data, mshlBytes, &err), "Serialize MSHL section");
        StaticMeshletData decoded;
        MSHL_CHECK(StaticMeshletBuilder::DeserializeMeshletSection(mshlBytes, decoded, &err) && decoded == mBuild.Data,
                   "Deserialize MSHL section round-trips bit-exact");

        // Tamper cases
        {
            auto badMagic = mshlBytes;
            badMagic[0] = 'X';
            StaticMeshletData tmp;
            MSHL_CHECK(!StaticMeshletBuilder::DeserializeMeshletSection(badMagic, tmp, &err), "Reject bad MSHL magic");
        }
        {
            auto badVer = mshlBytes;
            const uint32_t wrongVer = 999u;
            std::memcpy(badVer.data() + 8, &wrongVer, sizeof(wrongVer));
            StaticMeshletData tmp;
            MSHL_CHECK(!StaticMeshletBuilder::DeserializeMeshletSection(badVer, tmp, &err), "Reject wrong MeshOptimizerVersion");
        }
        {
            auto trailing = mshlBytes;
            trailing.push_back(0xAAu);
            StaticMeshletData tmp;
            MSHL_CHECK(!StaticMeshletBuilder::DeserializeMeshletSection(trailing, tmp, &err), "Reject trailing bytes");
        }
        {
            auto overflowCnt = mshlBytes;
            const uint32_t huge = 0x7FFFFFFFu;
            std::memcpy(overflowCnt.data() + 96u, &huge, sizeof(huge)); // MeshletCount offset
            StaticMeshletData tmp;
            MSHL_CHECK(!StaticMeshletBuilder::DeserializeMeshletSection(overflowCnt, tmp, &err),
                       "Reject huge overflow MeshletCount before allocation");
        }
        {
            StaticMeshletData badDup = mBuild.Data;
            badDup.Meshlets[1].StableClusterID = badDup.Meshlets[0].StableClusterID;
            MSHL_CHECK(!StaticMeshletBuilder::Validate(badDup, &sphere, &err), "Reject duplicate StableClusterID");
        }
        {
            StaticMeshletData badOff = mBuild.Data;
            badOff.Meshlets[0].VertexOffset = 1u;
            MSHL_CHECK(!StaticMeshletBuilder::Validate(badOff, &sphere, &err), "Reject malformed vertex range offset");
        }
        {
            const KiteMeshSource box = MakeUnitBoxSource();
            MSHL_CHECK(!StaticMeshletBuilder::Validate(mBuild.Data, &box, &err), "Reject BASE/MSHL geometry mismatch");
        }

        // Corrupt MSHL inside full KTDC v3 -> safe fallback to discrete LODs without failing load
        SectionedBinaryWriter::SectionInput corruptMshl{};
        std::memcpy(corruptMshl.FourCC, "MSHL", 4);
        corruptMshl.SchemaVersion = kStaticMeshletSchemaVersion;
        corruptMshl.Flags = KTDC_SECTION_OPTIONAL_FALLBACK;
        corruptMshl.Data = mshlBytes;
        corruptMshl.Data[0] = 'B';

        std::vector<uint8_t> binBytes;
        StaticMeshLODChain builtLods;
        MSHL_CHECK(AssetSerializer::SerializeKiteBinaryWithDerived(
                       sphere, binBytes, {}, {}, true, {}, false, { corruptMshl }, &builtLods, nullptr),
                   "Serialize KTDC v3 with valid LODS and corrupt MSHL");

        KiteMeshSource loaded;
        KiteBinaryLoadDiagnostics diag;
        MSHL_CHECK(AssetSerializer::DeserializeKiteBinaryFromMemory(binBytes, loaded, &diag),
                   "Load succeeds cleanly when optional MSHL is corrupt");
        MSHL_CHECK(diag.UsedOptionalFallback && diag.HasDerivedLODs && diag.DerivedLODCount == 4u &&
                   !diag.HasDerivedMeshlets && diag.MeshletFallbackToDiscreteLOD &&
                   loaded.DerivedMeshlets.Empty() && !loaded.DerivedLODs.Levels.empty(),
                   "Corrupt MSHL falls back safely to valid discrete LODs with diagnostics");
        return true;
    }

    bool TestDerivedCacheAndLooseVsCookedParity() {
        const auto prevAssetDir = FileSystem::GetAssetDirectory();
        const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto sandbox = std::filesystem::temp_directory_path() / ("kite_m23e1_" + std::to_string(tick));
        std::filesystem::create_directories(sandbox / "assets" / "scenes");
        std::filesystem::create_directories(sandbox / "assets" / "meshes");

        struct Guard {
            std::filesystem::path Prev;
            std::filesystem::path Dir;
            ~Guard() {
                FileSystem::UnmountPackage();
                FileSystem::SetAssetDirectory(Prev);
                std::error_code ec;
                std::filesystem::remove_all(Dir, ec);
            }
        } guard{ prevAssetDir, sandbox };

        // ProductKey invalidation checks
        const ProjectCookProfileConfig profA{ "Dev", 2048, "BCn", 3, false, true, 4, true };
        ProjectCookProfileConfig profNoMshl = profA;
        profNoMshl.GenerateMeshlets = false;
        const SHA256Digest phA = DerivedCacheStore::ComputeCookProfileHash(profA);
        const SHA256Digest phNo = DerivedCacheStore::ComputeCookProfileHash(profNoMshl);
        MSHL_CHECK(phA != phNo, "CookProfile hash changes when GenerateMeshlets flips");

        StaticMeshletProfile mpA{};
        StaticMeshletProfile mpB{};
        mpB.MaxTriangles = 64u;
        const SHA256Digest src1 = SHA256Hasher::ComputeString("Src1");
        const SHA256Digest src2 = SHA256Hasher::ComputeString("Src2");
        const StaticMeshLODProfile lp{};
        const auto k1 = GeometryCooker::ComputeStaticMeshProductKey(77u, "m.kite", src1, phA, lp, true, mpA, true);
        const auto k2 = GeometryCooker::ComputeStaticMeshProductKey(77u, "m.kite", src1, phA, lp, true, mpB, true);
        const auto k3 = GeometryCooker::ComputeStaticMeshProductKey(77u, "m.kite", src2, phA, lp, true, mpA, true);
        const auto k4 = GeometryCooker::ComputeStaticMeshProductKey(77u, "m.kite", src1, phNo, lp, true, mpA, false);
        MSHL_CHECK(k1 != k2 && k1 != k3 && k1 != k4,
                   "ProductKey invalidates on MeshletProfile, source geometry, or GenerateMeshlets change");

        const auto projPath = sandbox / "Game.kiteproj";
        const auto assets = sandbox / "assets";
        FileSystem::WriteTextFile(projPath,
            "Project:\n"
            "  SchemaVersion: 2\n"
            "  Name: M23E1Parity\n"
            "  StartScene: scenes/Start.kitescene\n"
            "  AssetDirectory: assets\n");
        FileSystem::WriteTextFile(assets / "scenes" / "Start.kitescene",
            "# KiteFileIdentity: 1 100\n"
            "Scene: Start\n"
            "Entities:\n"
            "  - Entity: 1\n"
            "    TagComponent:\n"
            "      Tag: Sphere\n"
            "    MeshInstance3D:\n"
            "      AssetPath: meshes/PropSphere.kitemesh\n");

        const KiteMeshSource sphere = MakeUVSphereSource(24u, 24u, 2.0f, "PropSphere");
        const auto textPath = assets / "meshes" / "PropSphere.kitemesh";
        MSHL_CHECK(AssetSerializer::SaveToKiteText(textPath, sphere), "Save PropSphere.kitemesh");

        FileSystem::UnmountPackage();
        FileSystem::SetAssetDirectory(assets);
        const auto looseCold = AssetSerializer::LoadMesh(textPath);
        const auto looseWarm = AssetSerializer::LoadMesh(textPath);
        MSHL_CHECK(looseCold.Success && looseWarm.Success &&
                   !looseCold.SourceData.DerivedMeshlets.Empty() &&
                   looseCold.SourceData.DerivedMeshlets == looseWarm.SourceData.DerivedMeshlets,
                   "Loose bake and warm reload match bit-exact including MSHL");

        std::filesystem::remove_all(assets / "meshes" / ".cache");

        CookSettings cs;
        cs.ProjectPath = projPath;
        cs.AssetDirectory = assets;
        cs.OutputDirectory = sandbox / "Out";
        cs.BakeMeshesToBinary = true;
        cs.CookTextures = false;
        cs.IncludeShaders = false;
        cs.PrewarmShaders = false;
        cs.CopyExecutables = false;
        cs.EnableDerivedCache = true;
        cs.VerifyStagedRuntimeContent = false;
        const CookResult rCook = ProjectCooker::CookProject(cs);
        MSHL_CHECK(rCook.Success, "ProjectCooker cooks KTDC v3 + LODS + MSHL");

        bool hashOk = false;
        const SHA256Digest pakBefore = SHA256Hasher::ComputeFile(rCook.PackagePath, &hashOk);
        MSHL_CHECK(hashOk, "Hash KTPK before mount");

        FileSystem::MountPackage(rCook.PackagePath);
        FileSystem::SetStrictPackageMode(true);
        KiteMeshSource packaged;
        KiteBinaryLoadDiagnostics pakDiag;
        MSHL_CHECK(AssetSerializer::LoadFromKiteBinary("meshes/.cache/PropSphere.kitebin", packaged, &pakDiag) &&
                   pakDiag.HasDerivedLODs && pakDiag.HasDerivedMeshlets &&
                   !pakDiag.MeshletFallbackToDiscreteLOD &&
                   packaged.DerivedMeshlets == looseWarm.SourceData.DerivedMeshlets,
                   "Cooked KTPK v2 PropSphere MSHL is bit-exact identical to loose path");
        const SHA256Digest pakAfter = SHA256Hasher::ComputeFile(rCook.PackagePath, &hashOk);
        MSHL_CHECK(hashOk && pakBefore == pakAfter, "Mounted KTPK stays read-only");
        FileSystem::UnmountPackage();

        // GenerateMeshlets: false -> loads BASE + LODS without MSHL cleanly
        FileSystem::WriteTextFile(projPath,
            "Project:\n"
            "  SchemaVersion: 2\n"
            "  Name: M23E1NoMshl\n"
            "  StartScene: scenes/Start.kitescene\n"
            "  AssetDirectory: assets\n"
            "  DefaultCookProfile: Development\n"
            "  CookProfiles:\n"
            "    - Name: Development\n"
            "      MaxTextureResolution: 2048\n"
            "      TextureCompressionPolicy: BCn\n"
            "      CompressionLevel: 6\n"
            "      RejectOversizedTextures: false\n"
            "      GenerateMeshLODs: true\n"
            "      MaxMeshLODLevels: 4\n"
            "      GenerateMeshlets: false\n");
        cs.OutputDirectory = sandbox / "OutNoMshl";
        const CookResult rNoMshl = ProjectCooker::CookProject(cs);
        MSHL_CHECK(rNoMshl.Success && rNoMshl.DerivedCacheMisses == 1 && rNoMshl.DerivedCacheHits == 0,
                   "GenerateMeshlets: false invalidates DerivedCache cleanly");
        FileSystem::MountPackage(rNoMshl.PackagePath);
        KiteMeshSource noMshl;
        KiteBinaryLoadDiagnostics noDiag;
        MSHL_CHECK(AssetSerializer::LoadFromKiteBinary("meshes/.cache/PropSphere.kitebin", noMshl, &noDiag) &&
                   !noDiag.UsedOptionalFallback && noDiag.HasDerivedLODs && !noDiag.HasDerivedMeshlets &&
                   noDiag.MeshletFallbackToDiscreteLOD && noMshl.DerivedMeshlets.Empty(),
                   "Absent MSHL routes cleanly to discrete LOD without corrupt fallback");
        return true;
    }

    bool RunCPUTests() {
        MSHL_CHECK(TestMeshletConstructionLimitsAndCorrespondence(), "C23-06.1 flat meshlet build & correspondence");
        MSHL_CHECK(TestMSHLCodecTamperingAndFallback(), "C23-06.2 MSHL codec & corrupt fallback");
        MSHL_CHECK(TestDerivedCacheAndLooseVsCookedParity(), "C23-06.2 DerivedCache invalidation & KTPK parity");
        std::cout << "[FlatMeshletAndAdmission] CPU PASS\n";
        return true;
    }

    // -------------------------------------------------------------------------
    // GPU Tests (C23-06.3 on D3D12 & Vulkan)
    // -------------------------------------------------------------------------

    std::string LoadShaderText(const char* filename) {
        const std::filesystem::path full = std::filesystem::path(KITE_SHADER_DIR) / filename;
        std::ifstream ifs(full);
        if (!ifs) return {};
        std::ostringstream ss;
        ss << ifs.rdbuf();
        return ss.str();
    }

    template <typename T>
    bool ReadbackBufferRange(const RHIBuffer& src, uint64_t offsetBytes, uint32_t count, std::vector<T>& out) {
        auto& device = RHIDevice::Get();
        const uint64_t bytes = static_cast<uint64_t>(count) * sizeof(T);
        if (bytes == 0 || offsetBytes + bytes > src.GetSize()) return false;
        RHIBufferDesc rbDesc{};
        rbDesc.Size = bytes;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "ArenaSliceReadback";
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;
        cmd.CopyBuffer(*rb.GetNative(), 0ull, *src.GetNative(), offsetBytes, bytes);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
        const void* ptr = rb.Map();
        if (!ptr) return false;
        out.resize(count);
        std::memcpy(out.data(), ptr, static_cast<size_t>(bytes));
        rb.Unmap();
        return true;
    }

    std::vector<uint8_t> ReadbackRGBA8(RHITexture& tex) {
        auto& device = RHIDevice::Get();
        const uint32_t w = tex.GetWidth(), h = tex.GetHeight();
        const uint32_t rawRow = w * 4u;
        const uint32_t align = std::max<uint32_t>(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = (rawRow + align - 1u) & ~(align - 1u);
        RHIBufferDesc desc{};
        desc.Size = static_cast<uint64_t>(rowPitch) * h;
        desc.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(desc) || !cmd.Init() || !cmd.Begin()) return {};
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = rowPitch;
        layout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return {};
        std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4u);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(out.data() + static_cast<size_t>(y) * rawRow, mapped + static_cast<size_t>(y) * rowPitch, rawRow);
        }
        rb.Unmap();
        return out;
    }

    struct CookedMeshFixture {
        KiteMeshSource Source;
        std::shared_ptr<RHIMesh> Mesh;
        std::shared_ptr<const RHIMeshView> View;
    };

    bool BuildCookedFixture(uint32_t rings, uint32_t sectors, float radius, const glm::vec4& color, const char* name, CookedMeshFixture& out) {
        out.Source = MakeUVSphereSource(rings, sectors, radius, name);
        out.Source.ColorPrimary = color;
        std::vector<uint8_t> bin;
        if (!AssetSerializer::SerializeKiteBinaryWithDerived(out.Source, bin)) return false;
        KiteMeshSource loaded;
        KiteBinaryLoadDiagnostics diag;
        if (!AssetSerializer::DeserializeKiteBinaryFromMemory(bin, loaded, &diag)) return false;
        if (!diag.HasDerivedLODs || !diag.HasDerivedMeshlets) return false;
        out.Source = std::move(loaded);
        out.Mesh = CreateRHIMeshFromSource(out.Source, name);
        if (!out.Mesh || !out.Mesh->IsValid()) return false;
        out.View = out.Mesh->CaptureView();
        return out.View && out.View->IsValid();
    }

    uint64_t ComputeAlignedFallbackBytes(const RHIMeshView& v) {
        auto align64 = [](uint64_t n) { return (n + 63ull) & ~63ull; };
        return align64(static_cast<uint64_t>(v.GetTotalVertexCount()) * sizeof(RHIVertex3D)) +
               align64(static_cast<uint64_t>(v.GetTotalIndexCount()) * sizeof(uint32_t)) +
               align64(sizeof(GPUGeometryLODRecord));
    }

    uint64_t ComputeAlignedMeshletBytes(const StaticMeshletData& m) {
        auto align64 = [](uint64_t n) { return (n + 63ull) & ~63ull; };
        return align64(static_cast<uint64_t>(m.Meshlets.size()) * sizeof(GPUMeshletDescriptor)) +
               align64(static_cast<uint64_t>(m.TotalTriangleCount() * 3u) * sizeof(uint32_t));
    }

    bool RunBudgetAndHotReloadGPUTest(RHIType backend) {
        auto& device = RHIDevice::Get();

        CookedMeshFixture dense{}, compact{}, oversized{};
        MSHL_CHECK(BuildCookedFixture(32u, 32u, 1.3f, { 0.85f, 0.35f, 0.25f, 1.0f }, "DenseProp", dense),
                   "Build cooked dense meshlet+LOD fixture");
        MSHL_CHECK(BuildCookedFixture(6u, 6u, 1.2f, { 0.25f, 0.80f, 0.45f, 1.0f }, "CompactProp", compact),
                   "Build cooked compact meshlet+LOD fixture");
        MSHL_CHECK(BuildCookedFixture(48u, 48u, 1.4f, { 0.30f, 0.45f, 0.90f, 1.0f }, "OversizedProp", oversized),
                   "Build cooked oversized meshlet+LOD fixture");

        const uint64_t denseFb = ComputeAlignedFallbackBytes(*dense.View);
        const uint64_t denseMshl = ComputeAlignedMeshletBytes(dense.Source.DerivedMeshlets);
        const uint64_t compactTotal = ComputeAlignedFallbackBytes(*compact.View) +
                                      ComputeAlignedMeshletBytes(compact.Source.DerivedMeshlets);
        const uint64_t oversizedFb = ComputeAlignedFallbackBytes(*oversized.View);

        // Choose budget so dense fallback + compact total fit (for overlap / recovery),
        // while dense fallback + dense meshlets AND dense fallback + oversized fallback exceed budget.
        const uint64_t tightDeviceBudget = ((denseFb + compactTotal + 4096ull + 63ull) & ~63ull);
        MSHL_CHECK(tightDeviceBudget < denseFb + denseMshl && tightDeviceBudget < denseFb + oversizedFb,
                   "Sanity check budget separating fallback, meshlets, and oversized hot-reload");

        UnifiedGeometryArena arena;
        UnifiedGeometryArenaDesc arenaDesc{};
        arenaDesc.InitialCapacityBytes = std::min<uint64_t>(64ull * 1024ull, tightDeviceBudget);
        arenaDesc.MaxCapacityBytes = tightDeviceBudget * 4ull;
        arenaDesc.DeviceMemoryBudgetBytes = tightDeviceBudget;
        arenaDesc.StagingBudgetBytes = 8ull * 1024ull * 1024ull;
        arenaDesc.DebugName = "BudgetedArena";
        MSHL_CHECK(arena.Init(arenaDesc), "Init constrained-budget UnifiedGeometryArena");

        // 1. Admit dense generation -> fallback succeeds, meshlets rejected with explicit budget reason
        AssetAdmissionReport repDense{};
        const ArenaGeometryHandle hDense = AdmitKiteMeshSourceToArena(arena, 1001ull, dense.Source, dense.View, {}, nullptr, &repDense);
        MSHL_CHECK(hDense.Valid && !hDense.HasMeshlets &&
                   repDense.AcceptedNewGeneration && repDense.FallbackResident && !repDense.MeshletsResident &&
                   repDense.Status == GeometryAdmissionStatus::FallbackOnlyMeshletBudgetExceeded,
                   "Constrained budget rejects oversized optional meshlets while admitting indexed fallback");
        const auto stats1 = arena.GetStats();
        MSHL_CHECK(stats1.UsedBytes <= tightDeviceBudget &&
                   stats1.FallbackUsedBytes == denseFb && stats1.MeshletUsedBytes == 0ull &&
                   stats1.FallbackOnlyAssetCount == 1u && stats1.AdmittedMeshletAssetCount == 0u &&
                   stats1.BudgetRejectionCount >= 1u,
                   "Per-domain arena stats accurately account fallback-only admission under pressure");

        // 2. Render fallback-only dense asset via GPU indirect & verify pixel parity vs direct LOD draw
        const std::string drawSrc = LoadShaderText("GPUArenaIndirectDraw.hlsl");
        MSHL_CHECK(!drawSrc.empty(), "Load GPUArenaIndirectDraw.hlsl");
        auto& compiler = RHIShaderCompiler::Get();
        MSHL_CHECK(compiler.Init(), "Init RHIShaderCompiler");
        const RHIShaderFormat fmt = (backend == RHIType::Vulkan) ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;
        RHIShaderCompileDesc vsd{}, psd{};
        vsd.Source = drawSrc; vsd.EntryPoint = "VSMain"; vsd.Stage = RHIShaderStage::Vertex;
        vsd.Format = fmt; vsd.ShaderModel = "6_0"; vsd.HLSLVersion = "2021"; vsd.IncludeDirs = { KITE_SHADER_DIR };
        psd.Source = drawSrc; psd.EntryPoint = "PSMain"; psd.Stage = RHIShaderStage::Fragment;
        psd.Format = fmt; psd.ShaderModel = "6_0"; psd.HLSLVersion = "2021"; psd.IncludeDirs = { KITE_SHADER_DIR };
        const auto vsRes = compiler.Compile(vsd);
        const auto psRes = compiler.Compile(psd);
        MSHL_CHECK(vsRes.Success && psRes.Success, "Compile GPUArenaIndirectDraw");

        RHIPipelineLayout gfxLayout;
        {
            nri::RootDescriptorDesc camRoot{ 1u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::VERTEX_SHADER };
            nri::DescriptorRangeDesc space8Rng{ 0u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER };
            nri::DescriptorSetDesc set8{ 8u, &space8Rng, 1u };
            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u; pl.rootDescriptors = &camRoot; pl.rootDescriptorNum = 1u;
            pl.descriptorSets = &set8; pl.descriptorSetNum = 1u;
            pl.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
            MSHL_CHECK(gfxLayout.Init(pl), "Init indirect draw layout");
        }
        RHIGraphicsPipelineDesc gDesc{};
        gDesc.Layout = &gfxLayout;
        gDesc.Shaders = { vsRes.Bytecode, psRes.Bytecode };
        gDesc.VertexInput = VertexLayoutContract::GetCanonicalVertexInputDesc();
        gDesc.VertexInput.Streams.push_back({ 1u, static_cast<uint16_t>(sizeof(uint32_t)), nri::VertexStreamStepRate::PER_INSTANCE });
        gDesc.VertexInput.Attributes.push_back({ "TEXCOORD", 5u, 5u, 0u, nri::Format::R32_UINT, 1u });
        gDesc.Rasterizer.CullMode = nri::CullMode::BACK;
        gDesc.Rasterizer.FrontCounterClockwise = true;
        gDesc.DepthStencil.DepthStencilFormat = nri::Format::D32_SFLOAT;
        gDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        gDesc.ColorAttachmentFormats = { nri::Format::RGBA8_UNORM };
        nri::Pipeline* gfxPSO = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gDesc);
        MSHL_CHECK(gfxPSO != nullptr, "Create GPUArenaIndirectDraw PSO");

        PerspectiveCamera cam(55.0f, 1.0f, 0.2f, 100.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 0.0f, 4.0f));
        const glm::mat4 projZO = cam.GetProjectionMatrixZO();
        struct alignas(256) CamCB {
            glm::mat4 VP{ 1.0f };
            glm::vec4 CamPos{ 0.0f };
            glm::vec4 Pad[11]{};
        } cbData{ projZO * cam.GetViewMatrix(), glm::vec4(cam.GetPosition(), 1.0f) };
        RHIBuffer camCB;
        MSHL_CHECK(camCB.Init(RHIBufferDesc::Constant(sizeof(CamCB), RHIMemoryLocation::HostUpload, "BudgetCamCB"), &cbData),
                   "Init Camera CB");

        auto matBack = std::make_shared<RHIMaterial>(RHIMaterialDesc{});
        RenderWorld world{};
        RenderMeshInstance inst{};
        inst.EntityID = 1001u;
        inst.StableUUID = UUID(1001ull);
        inst.NativeView = dense.View;
        inst.Material.RHIMaterialAsset = matBack;
        world.Meshes.push_back(inst);

        GPUInstanceStream stream;
        MSHL_CHECK(stream.Init({ 16u, 3u, 6u, false, "BudgetStream" }), "Init GPUInstanceStream");
        const auto slice = stream.BeginUploadSlice(world, &arena, nullptr, nullptr);
        MSHL_CHECK(slice.Valid && slice.InstanceCount == 1u, "Upload fallback instance slice");

        // Check packed GPUInstanceData confirms fallback-only (no HasMeshlets flag)
        std::vector<GPUInstanceData> packedReadback;
        MSHL_CHECK(ReadbackBufferRange(*slice.Buffer, 0ull, 1u, packedReadback) &&
                   (packedReadback[0].MaterialAndFlags.z & kGPUInstanceFlagArenaResident) != 0u &&
                   (packedReadback[0].MaterialAndFlags.z & kGPUInstanceFlagHasMeshlets) == 0u,
                   "GPUInstanceData marks resident fallback without HasMeshlets under budget pressure");

        GPUIndirectCuller culler;
        MSHL_CHECK(culler.Init({ 16u, 2u, 16u, RHIIndirectCountMode::HardwareCountBuffer, 3u, "BudgetCuller" }),
                   "Init GPUIndirectCuller");
        const auto cullView = GPUIndirectCuller::BuildCameraCullView(
            cam.GetViewMatrix(), projZO, cam.GetNearClip(), 128u, 128u, LODSelectionPolicy{},
            0u, 1u, 0u, 1u, 0u, 0u, 1u, 0u, kGPUPipelineBucketOpaqueCullBack);
        MSHL_CHECK(culler.Prepare(slice, arena, std::span<const GPUCullViewDesc>(&cullView, 1u)), "Prepare culler");

        RHITexture rtInd, depthInd, rtRef, depthRef;
        MSHL_CHECK(rtInd.Init(RHITextureDesc::RenderTarget2D(128u, 128u, RHITextureFormat::RGBA8_UNORM, "BudgetIndRT")) &&
                   depthInd.Init(RHITextureDesc::DepthStencil2D(128u, 128u, RHITextureFormat::D32_FLOAT, "BudgetIndDepth")) &&
                   rtRef.Init(RHITextureDesc::RenderTarget2D(128u, 128u, RHITextureFormat::RGBA8_UNORM, "BudgetRefRT")) &&
                   depthRef.Init(RHITextureDesc::DepthStencil2D(128u, 128u, RHITextureFormat::D32_FLOAT, "BudgetRefDepth")),
                   "Init color & depth RTs");

        RHIDescriptorPool gfxPool;
        MSHL_CHECK(gfxPool.Init(), "Init graphics descriptor pool");
        nri::DescriptorSet* gfxSet8 = gfxPool.AllocateDescriptorSet(gfxLayout, 0u);
        MSHL_CHECK(gfxSet8 && gfxPool.UpdateStructuredBuffer(gfxSet8, 0u, 0u, slice.Buffer->GetSRV()), "Bind instance SRV");

        RHICommandBuffer cmd;
        MSHL_CHECK(cmd.Init() && cmd.Begin(), "Begin fallback render cmd");
        {
            RenderGraph graph;
            const auto cRes = graph.Import("BudgetIndRT", rtInd.GetNative(), false);
            const auto dRes = graph.Import("BudgetIndDepth", depthInd.GetNative(), false);
            graph.AddPass("BudgetCull", {});
            MSHL_CHECK(culler.DeclareCullPass(graph, "BudgetCull"), "Declare BudgetCull");
            graph.AddPass("BudgetDraw", {
                { cRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear },
                { dRes, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Clear }
            });
            MSHL_CHECK(culler.DeclareDrawPassReads(graph, "BudgetDraw") && graph.DeclareRead("BudgetDraw", camCB.GetCBV()),
                       "Declare BudgetDraw");
            MSHL_CHECK(graph.Compile(true) && graph.BeginPass("BudgetCull", cmd), "Begin BudgetCull");
            MSHL_CHECK(culler.RecordCull(cmd), "Record BudgetCull");
            MSHL_CHECK(graph.BeginPass("BudgetDraw", cmd), "Begin BudgetDraw");

            nri::AttachmentDesc col{};
            col.descriptor = rtInd.GetRTV(); col.loadOp = nri::LoadOp::CLEAR; col.storeOp = nri::StoreOp::STORE;
            col.clearValue.color.f = { 0.04f, 0.04f, 0.06f, 1.0f };
            nri::AttachmentDesc dep{};
            dep.descriptor = depthInd.GetDSV(); dep.loadOp = nri::LoadOp::CLEAR; dep.storeOp = nri::StoreOp::STORE;
            dep.clearValue.depthStencil.depth = 1.0f;
            nri::RenderingDesc rd{}; rd.colors = &col; rd.colorNum = 1; rd.depth = dep;
            cmd.BeginRendering(rd);
            cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, gfxLayout);
            cmd.SetPipeline(gfxPSO);
            gfxPool.Bind(cmd.GetNative());
            RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, gfxSet8, nri::BindPoint::GRAPHICS);
            cmd.SetRootDescriptor(0u, camCB.GetCBV());
            cmd.SetViewport({ 0.0f, 0.0f, 128.0f, 128.0f, 0.0f, 1.0f });
            cmd.SetScissor({ 0, 0, 128u, 128u });
            MSHL_CHECK(arena.BindVertexAndIndexBuffers(cmd) &&
                       culler.BindInstanceLookupVertexStream(cmd, 1u) &&
                       culler.RecordDrawIndexed(cmd, 0u),
                       "Execute indirect fallback draw under budget pressure");
            cmd.EndRendering();
            graph.EndRecording();
        }
        MSHL_CHECK(cmd.End() && cmd.Submit(), "Submit fallback render");
        const RHICompletionToken inFlightTok = device.GetLastSubmittedToken();
        culler.StampCompletion(inFlightTok);
        stream.CommitSlice(slice, inFlightTok);

        // 3. While generation 1 (dense) is in-flight, attempt failed upload & oversized hot-reload replacement
        AssetGeometryAdmissionRequest failReq{};
        failReq.AssetKey = 1001ull;
        failReq.AssetName = "SimulatedFailReload";
        failReq.FallbackMeshView = compact.View;
        failReq.OptionalMeshlets = &compact.Source.DerivedMeshlets;
        failReq.PreviousInFlightToken = inFlightTok;
        failReq.SimulateFallbackUploadFailure = true;
        AssetAdmissionReport failRep{};
        const ArenaGeometryHandle hAfterFail = arena.AdmitAssetGeneration(failReq, nullptr, &failRep);
        MSHL_CHECK(hAfterFail.Valid && hAfterFail.GeometryGeneration == hDense.GeometryGeneration &&
                   !failRep.AcceptedNewGeneration && failRep.RetainedPreviousGeneration &&
                   failRep.Status == GeometryAdmissionStatus::RejectedUploadFailed &&
                   arena.GetStats().UsedBytes == denseFb,
                   "Simulated failed upload preserves previous active generation without leaking memory");

        AssetGeometryAdmissionRequest overReq{};
        overReq.AssetKey = 1001ull;
        overReq.AssetName = "OversizedReload";
        overReq.FallbackMeshView = oversized.View;
        overReq.OptionalMeshlets = &oversized.Source.DerivedMeshlets;
        overReq.PreviousInFlightToken = inFlightTok;
        AssetAdmissionReport overRep{};
        const ArenaGeometryHandle hAfterOver = arena.AdmitAssetGeneration(overReq, nullptr, &overRep);
        MSHL_CHECK(hAfterOver.Valid && hAfterOver.GeometryGeneration == hDense.GeometryGeneration &&
                   !overRep.AcceptedNewGeneration && overRep.RetainedPreviousGeneration &&
                   overRep.Status == GeometryAdmissionStatus::RejectedDeviceBudgetExceeded &&
                   arena.GetStats().UsedBytes <= tightDeviceBudget,
                   "Oversized replacement is rejected cleanly while previous generation stays intact");

        MSHL_CHECK(device.WaitIdle(), "WaitIdle before verifying fallback render & retiring dense");

        // Compare fallback indirect render against direct LOD0 reference draw
        std::vector<uint32_t> zeroLookup(1u, 0u);
        RHIBuffer refLookup;
        MSHL_CHECK(refLookup.Init(RHIBufferDesc::Vertex(sizeof(uint32_t), RHIMemoryLocation::Device, "RefLookup"), zeroLookup.data()),
                   "Init reference lookup buffer");
        MSHL_CHECK(cmd.Reset() && cmd.Begin(), "Begin ref draw");
        {
            RenderGraph graph;
            const auto cRes = graph.Import("BudgetRefRT", rtRef.GetNative(), false);
            const auto dRes = graph.Import("BudgetRefDepth", depthRef.GetNative(), false);
            graph.AddPass("BudgetRef", {
                { cRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear },
                { dRes, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Clear }
            });
            MSHL_CHECK(arena.DeclareRead(graph, "BudgetRef") &&
                       graph.DeclareBuffer("BudgetRef", refLookup.AcquireLease(), RHIAccess::VertexBuffer) &&
                       graph.DeclareBuffer("BudgetRef", slice.BufferLease, RHIAccess::ShaderResourceRead) &&
                       graph.DeclareRead("BudgetRef", camCB.GetCBV()),
                       "Declare BudgetRef reads");
            MSHL_CHECK(graph.Compile(true) && graph.BeginPass("BudgetRef", cmd), "Begin BudgetRef");
            nri::AttachmentDesc col{};
            col.descriptor = rtRef.GetRTV(); col.loadOp = nri::LoadOp::CLEAR; col.storeOp = nri::StoreOp::STORE;
            col.clearValue.color.f = { 0.04f, 0.04f, 0.06f, 1.0f };
            nri::AttachmentDesc dep{};
            dep.descriptor = depthRef.GetDSV(); dep.loadOp = nri::LoadOp::CLEAR; dep.storeOp = nri::StoreOp::STORE;
            dep.clearValue.depthStencil.depth = 1.0f;
            nri::RenderingDesc rd{}; rd.colors = &col; rd.colorNum = 1; rd.depth = dep;
            cmd.BeginRendering(rd);
            cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, gfxLayout);
            cmd.SetPipeline(gfxPSO);
            gfxPool.Bind(cmd.GetNative());
            RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, gfxSet8, nri::BindPoint::GRAPHICS);
            cmd.SetRootDescriptor(0u, camCB.GetCBV());
            cmd.SetViewport({ 0.0f, 0.0f, 128.0f, 128.0f, 0.0f, 1.0f });
            cmd.SetScissor({ 0, 0, 128u, 128u });
            MSHL_CHECK(arena.BindVertexAndIndexBuffers(cmd), "Bind arena");
            cmd.SetVertexBuffer(1u, refLookup.GetNative(), 0ull, sizeof(uint32_t));
            cmd.DrawIndexed(dense.View->GetLODIndexCount(0u), 1u, hDense.BaseIndex, hDense.BaseVertex, 0u);
            cmd.EndRendering();
            graph.EndRecording();
        }
        MSHL_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Submit & wait ref draw");
        const auto pxInd = ReadbackRGBA8(rtInd);
        const auto pxRef = ReadbackRGBA8(rtRef);
        size_t nonBg = 0u, mismatches = 0u;
        for (size_t i = 0u; i < pxInd.size(); i += 4u) {
            if (pxRef[i] > 20u || pxRef[i + 1] > 20u || pxRef[i + 2] > 20u) ++nonBg;
            if (std::abs(int(pxInd[i]) - int(pxRef[i])) +
                std::abs(int(pxInd[i + 1]) - int(pxRef[i + 1])) +
                std::abs(int(pxInd[i + 2]) - int(pxRef[i + 2])) > 4) {
                ++mismatches;
            }
        }
        MSHL_CHECK(nonBg > 400u && mismatches == 0u,
                   "Budgeted fallback render maintains complete raster coverage identical to direct draw");

        // 4. Retire dense asset and admit fitting compact replacement -> recovers to full meshlet admission
        arena.RetireAsset(1001ull, inFlightTok);
        arena.ReclaimCompletedAllocations();
        MSHL_CHECK(arena.GetStats().UsedBytes == 0ull && arena.GetStats().OverlappingRetiredBytes == 0ull,
                   "Completed asset retirement reclaims all blocks to 0");

        AssetAdmissionReport repCompact{};
        const ArenaGeometryHandle hCompact = AdmitKiteMeshSourceToArena(arena, 1001ull, compact.Source, compact.View, {}, nullptr, &repCompact);
        MSHL_CHECK(hCompact.Valid && hCompact.HasMeshlets &&
                   hCompact.MeshletCount == static_cast<uint32_t>(compact.Source.DerivedMeshlets.Meshlets.size()) &&
                   repCompact.AcceptedNewGeneration && repCompact.FallbackResident && repCompact.MeshletsResident &&
                   repCompact.Status == GeometryAdmissionStatus::AdmittedFallbackAndMeshlets &&
                   arena.GetStats().UsedBytes == compactTotal && arena.GetStats().UsedBytes <= tightDeviceBudget,
                   "Arena recovers to AdmittedFallbackAndMeshlets when fitting replacement arrives");

        // Verify uploaded GPUMeshletDescriptor table in UnifiedGeometryArena on native GPU memory & draw meshlets
        std::vector<GPUMeshletDescriptor> gpuMeshlets;
        MSHL_CHECK(ReadbackBufferRange(*arena.GetBuffer(), hCompact.MeshletDescByteOffset, hCompact.MeshletCount, gpuMeshlets),
                   "Readback GPUMeshletDescriptor array from UnifiedGeometryArena");
        for (size_t i = 0u; i < gpuMeshlets.size(); ++i) {
            const auto& gm = gpuMeshlets[i];
            const auto& cm = compact.Source.DerivedMeshlets.Meshlets[i];
            MSHL_CHECK(gm.IndexRangeAndMeta.y == cm.TriangleCount * 3u &&
                       static_cast<int32_t>(gm.IndexRangeAndMeta.z) == hCompact.BaseVertex &&
                       gm.BoundingSphere.w >= cm.BoundingSphereRadius - 1e-5f,
                       "GPU meshlet descriptor matches cooked bounds and expanded index slices");
        }

        // Render compact via expanded meshlet index slices vs compact fallback LOD0 and compare pixels
        world.Meshes[0].NativeView = compact.View;
        const auto compactSlice = stream.BeginUploadSlice(world, &arena, nullptr, nullptr);
        MSHL_CHECK(compactSlice.Valid, "Upload compact instance slice");
        std::vector<GPUInstanceData> compactInstRb;
        MSHL_CHECK(ReadbackBufferRange(*compactSlice.Buffer, 0ull, 1u, compactInstRb) &&
                   (compactInstRb[0].MaterialAndFlags.z & kGPUInstanceFlagHasMeshlets) != 0u &&
                   compactInstRb[0].ArenaOffsets.z == static_cast<uint32_t>(hCompact.MeshletDescByteOffset) &&
                   compactInstRb[0].ClusterAndReserved.x == hCompact.MeshletCount,
                   "GPUInstanceData binds HasMeshlets, MeshletDescByteOffset, and MeshletCount");

        nri::DescriptorSet* compactSet8 = gfxPool.AllocateDescriptorSet(gfxLayout, 0u);
        MSHL_CHECK(compactSet8 && gfxPool.UpdateStructuredBuffer(compactSet8, 0u, 0u, compactSlice.Buffer->GetSRV()),
                   "Bind compact SRV");
        MSHL_CHECK(cmd.Reset() && cmd.Begin(), "Begin meshlet draw cmd");
        {
            RenderGraph graph;
            const auto cRes = graph.Import("BudgetIndRT", rtInd.GetNative(), false);
            const auto dRes = graph.Import("BudgetIndDepth", depthInd.GetNative(), false);
            graph.AddPass("MeshletExpandedDraw", {
                { cRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear },
                { dRes, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Clear }
            });
            MSHL_CHECK(arena.DeclareRead(graph, "MeshletExpandedDraw") &&
                       graph.DeclareBuffer("MeshletExpandedDraw", refLookup.AcquireLease(), RHIAccess::VertexBuffer) &&
                       graph.DeclareBuffer("MeshletExpandedDraw", compactSlice.BufferLease, RHIAccess::ShaderResourceRead) &&
                       graph.DeclareRead("MeshletExpandedDraw", camCB.GetCBV()),
                       "Declare MeshletExpandedDraw reads");
            MSHL_CHECK(graph.Compile(true) && graph.BeginPass("MeshletExpandedDraw", cmd), "Begin MeshletExpandedDraw");
            nri::AttachmentDesc col{};
            col.descriptor = rtInd.GetRTV(); col.loadOp = nri::LoadOp::CLEAR; col.storeOp = nri::StoreOp::STORE;
            col.clearValue.color.f = { 0.04f, 0.04f, 0.06f, 1.0f };
            nri::AttachmentDesc dep{};
            dep.descriptor = depthInd.GetDSV(); dep.loadOp = nri::LoadOp::CLEAR; dep.storeOp = nri::StoreOp::STORE;
            dep.clearValue.depthStencil.depth = 1.0f;
            nri::RenderingDesc rd{}; rd.colors = &col; rd.colorNum = 1; rd.depth = dep;
            cmd.BeginRendering(rd);
            cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, gfxLayout);
            cmd.SetPipeline(gfxPSO);
            gfxPool.Bind(cmd.GetNative());
            RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, compactSet8, nri::BindPoint::GRAPHICS);
            cmd.SetRootDescriptor(0u, camCB.GetCBV());
            cmd.SetViewport({ 0.0f, 0.0f, 128.0f, 128.0f, 0.0f, 1.0f });
            cmd.SetScissor({ 0, 0, 128u, 128u });
            MSHL_CHECK(arena.BindVertexAndIndexBuffers(cmd), "Bind arena for meshlet slices");
            cmd.SetVertexBuffer(1u, refLookup.GetNative(), 0ull, sizeof(uint32_t));
            for (const auto& gm : gpuMeshlets) {
                cmd.DrawIndexed(gm.IndexRangeAndMeta.y, 1u, gm.IndexRangeAndMeta.x, static_cast<int32_t>(gm.IndexRangeAndMeta.z), 0u);
            }
            cmd.EndRendering();
            graph.EndRecording();
        }
        MSHL_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Submit meshlet draw");
        stream.CommitSlice(compactSlice, device.GetLastSubmittedToken());

        // Compare against LOD0 discrete reference of compact
        MSHL_CHECK(cmd.Reset() && cmd.Begin(), "Begin compact ref draw");
        {
            RenderGraph graph;
            const auto cRes = graph.Import("BudgetRefRT", rtRef.GetNative(), false);
            const auto dRes = graph.Import("BudgetRefDepth", depthRef.GetNative(), false);
            graph.AddPass("CompactRef", {
                { cRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear },
                { dRes, RHIResourceLayout::DepthStencilWrite, RenderGraph::Access::Write, RenderGraph::Load::Clear }
            });
            MSHL_CHECK(arena.DeclareRead(graph, "CompactRef") &&
                       graph.DeclareBuffer("CompactRef", refLookup.AcquireLease(), RHIAccess::VertexBuffer) &&
                       graph.DeclareBuffer("CompactRef", compactSlice.BufferLease, RHIAccess::ShaderResourceRead) &&
                       graph.DeclareRead("CompactRef", camCB.GetCBV()),
                       "Declare CompactRef reads");
            MSHL_CHECK(graph.Compile(true) && graph.BeginPass("CompactRef", cmd), "Begin CompactRef");
            nri::AttachmentDesc col{};
            col.descriptor = rtRef.GetRTV(); col.loadOp = nri::LoadOp::CLEAR; col.storeOp = nri::StoreOp::STORE;
            col.clearValue.color.f = { 0.04f, 0.04f, 0.06f, 1.0f };
            nri::AttachmentDesc dep{};
            dep.descriptor = depthRef.GetDSV(); dep.loadOp = nri::LoadOp::CLEAR; dep.storeOp = nri::StoreOp::STORE;
            dep.clearValue.depthStencil.depth = 1.0f;
            nri::RenderingDesc rd{}; rd.colors = &col; rd.colorNum = 1; rd.depth = dep;
            cmd.BeginRendering(rd);
            cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, gfxLayout);
            cmd.SetPipeline(gfxPSO);
            gfxPool.Bind(cmd.GetNative());
            RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, compactSet8, nri::BindPoint::GRAPHICS);
            cmd.SetRootDescriptor(0u, camCB.GetCBV());
            cmd.SetViewport({ 0.0f, 0.0f, 128.0f, 128.0f, 0.0f, 1.0f });
            cmd.SetScissor({ 0, 0, 128u, 128u });
            MSHL_CHECK(arena.BindVertexAndIndexBuffers(cmd), "Bind arena for compact ref");
            cmd.SetVertexBuffer(1u, refLookup.GetNative(), 0ull, sizeof(uint32_t));
            cmd.DrawIndexed(compact.View->GetLODIndexCount(0u), 1u, hCompact.BaseIndex, hCompact.BaseVertex, 0u);
            cmd.EndRendering();
            graph.EndRecording();
        }
        MSHL_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Submit compact ref draw");
        const auto pxMshl = ReadbackRGBA8(rtInd);
        const auto pxCompRef = ReadbackRGBA8(rtRef);
        size_t mshlMismatches = 0u;
        for (size_t i = 0u; i < pxMshl.size(); i += 4u) {
            if (std::abs(int(pxMshl[i]) - int(pxCompRef[i])) +
                std::abs(int(pxMshl[i + 1]) - int(pxCompRef[i + 1])) +
                std::abs(int(pxMshl[i + 2]) - int(pxCompRef[i + 2])) > 4) {
                ++mshlMismatches;
            }
        }
        MSHL_CHECK(mshlMismatches == 0u, "Expanded GPU meshlets draw matches discrete LOD0 pixel-for-pixel");
        std::cout << "  [BudgetArena][" << RHITypeToString(backend) << "] fallback=" << denseFb
                  << "B, compactTotal=" << compactTotal << "B, meshlets=" << hCompact.MeshletCount << "\n";
        return true;
    }

    bool RunStagingDomainAndOverlapGPUTest(RHIType backend) {
        auto& device = RHIDevice::Get();

        CookedMeshFixture f1{}, f2{};
        MSHL_CHECK(BuildCookedFixture(16u, 16u, 1.0f, { 0.8f, 0.7f, 0.2f, 1.0f }, "StagingA", f1), "Build StagingA");
        MSHL_CHECK(BuildCookedFixture(12u, 12u, 1.0f, { 0.2f, 0.7f, 0.8f, 1.0f }, "StagingB", f2), "Build StagingB");

        const uint64_t f1Mshl = ComputeAlignedMeshletBytes(f1.Source.DerivedMeshlets);
        MSHL_CHECK(f1Mshl > 512ull, "Meshlet staging payload exceeds 512 bytes");

        UnifiedGeometryArena arena;
        UnifiedGeometryArenaDesc desc{};
        desc.InitialCapacityBytes = 512ull * 1024ull;
        desc.MaxCapacityBytes = 8ull * 1024ull * 1024ull;
        desc.DeviceMemoryBudgetBytes = 8ull * 1024ull * 1024ull;
        desc.StagingBudgetBytes = 512ull; // Enough for 64B LODRecord staging, smaller than meshlet upload!
        desc.DebugName = "StagingDomainArena";
        MSHL_CHECK(arena.Init(desc), "Init staging-constrained arena");

        AssetAdmissionReport stRep{};
        const ArenaGeometryHandle h1 = AdmitKiteMeshSourceToArena(arena, 2001ull, f1.Source, f1.View, {}, nullptr, &stRep);
        MSHL_CHECK(h1.Valid && !h1.HasMeshlets &&
                   stRep.FallbackResident && !stRep.MeshletsResident &&
                   stRep.Status == GeometryAdmissionStatus::FallbackOnlyStagingBudgetExceeded &&
                   arena.GetStats().StagingPeakBytes <= 512ull &&
                   arena.GetStats().StagingUsedBytes <= 512ull,
                   "Tight StagingBudgetBytes admits fallback and blocks oversized optional meshlet staging");

        // Raise staging budget -> now meshlets admit cleanly on hot-reload / re-admission
        arena.SetMemoryBudgets(8ull * 1024ull * 1024ull, 4ull * 1024ull * 1024ull, 0ull);
        AssetAdmissionReport okRep{};
        const ArenaGeometryHandle h1Full = AdmitKiteMeshSourceToArena(arena, 2001ull, f1.Source, f1.View, {}, nullptr, &okRep);
        MSHL_CHECK(h1Full.Valid && h1Full.HasMeshlets &&
                   okRep.Status == GeometryAdmissionStatus::AdmittedFallbackAndMeshlets,
                   "Raising StagingBudgetBytes unlocks optional meshlet admission");

        // Hot-reload replacement with active in-flight token: verifies OverlappingRetiredBytes tracking & reclamation
        RHICommandBuffer dummyCmd;
        MSHL_CHECK(dummyCmd.Init() && dummyCmd.Begin(), "Begin dummy command buffer for token");
        dummyCmd.KeepAlive(arena.AcquireBufferLease());
        MSHL_CHECK(dummyCmd.End() && dummyCmd.Submit(), "Submit dummy command buffer");
        const RHICompletionToken tok = device.GetLastSubmittedToken();

        const ArenaGeometryHandle h2 = AdmitKiteMeshSourceToArena(arena, 2001ull, f2.Source, f2.View, tok, nullptr, &okRep);
        MSHL_CHECK(h2.Valid && h2.HasMeshlets && h2.GeometryGeneration != h1Full.GeometryGeneration,
                   "Hot-reload admits new asset generation cleanly");
        MSHL_CHECK(device.WaitIdle(), "WaitIdle after overlapping hot-reload");
        arena.ReclaimCompletedAllocations();
        const auto afterStats = arena.GetStats();
        MSHL_CHECK(afterStats.OverlappingRetiredBytes == 0ull &&
                   afterStats.UsedBytes == ComputeAlignedFallbackBytes(*f2.View) + ComputeAlignedMeshletBytes(f2.Source.DerivedMeshlets),
                   "Retired previous generation blocks are reclaimed once GPU completes");
        std::cout << "  [StagingAndOverlap][" << RHITypeToString(backend) << "] stagingPeak="
                  << afterStats.StagingPeakBytes << "B, finalUsed=" << afterStats.UsedBytes << "B\n";
        return true;
    }

    bool RunGPUTests(RHIType backend) {
        JobSystem::Init(1);
        struct JobsGuard { ~JobsGuard() { ScriptHotReloadManager::Get().Shutdown(); JobSystem::Shutdown(); } } jobsGuard;

        auto& device = RHIDevice::Get();
        RHIDeviceDesc init{};
        init.PreferredBackend = backend;
        init.Headless = true;
        init.AllowFallback = false;
        init.EnableNRIValidation = true;
        init.EnableValidation = RHIDevice::IsGraphicsAPIValidationAvailable(backend);
        MSHL_CHECK(device.Init(init) && device.GetBackend() == backend && !device.IsSoftwareAdapter(),
                   "Init strict physical GPU device");
        struct DeviceGuard { ~DeviceGuard() { RHIDevice::Get().WaitIdle(); RHIDevice::Get().Shutdown(); } } devGuard;

        const uint64_t initialValErrors = GetRHIValidationErrorCount();

        MSHL_CHECK(RunBudgetAndHotReloadGPUTest(backend), "C23-06.3 Device VRAM budget, fallback parity, & recovery");
        MSHL_CHECK(RunStagingDomainAndOverlapGPUTest(backend), "C23-06.3 Separate staging budget & overlap retention");

        MSHL_CHECK(GetRHIValidationErrorCount() == initialValErrors,
                   "Zero new RHI validation errors across FlatMeshletAndAdmission suite");
        std::cout << "[FlatMeshletAndAdmission] " << RHITypeToString(backend) << " PASS\n";
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    Log::Init();
    const std::string mode = (argc > 1 && argv[1]) ? argv[1] : "cpu";
    if (mode == "cpu") return RunCPUTests() ? 0 : 1;
    if (mode == "vulkan" || mode == "vk") return RunGPUTests(RHIType::Vulkan) ? 0 : 1;
    if (mode == "dx12" || mode == "d3d12") return RunGPUTests(RHIType::Direct3D12) ? 0 : 1;
    std::cerr << "Unknown mode: " << mode << " (expected cpu | dx12 | vulkan)\n";
    return 1;
}
