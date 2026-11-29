#include <Axle/AssetSerializer.hpp>
#include <Axle/CryptoHash.hpp>
#include <Axle/DerivedCacheStore.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/GeometryCooker.hpp>
#include <Axle/Log.hpp>
#include <Axle/Package.hpp>
#include <Axle/ProjectCooker.hpp>
#include <Axle/SectionedBinaryContainer.hpp>
#include <Axle/StaticMeshLOD.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

    bool Check(bool cond, const char* msg, int line) {
        if (!cond) {
            std::cerr << "[STATIC MESH LOD TEST FAIL] " << msg << " (line " << line << ")\n";
            return false;
        }
        return true;
    }

#define LOD_CHECK(cond, msg) \
    do { \
        if (!Check((cond), (msg), __LINE__)) { \
            return false; \
        } \
    } while (0)

    Axle::AxleMeshSource MakeUVSphere(uint32_t rings, uint32_t sectors, float radius = 2.0f) {
        using namespace Axle;
        AxleMeshSource mesh;
        mesh.Name = "UVSphere";
        constexpr float kPi = 3.14159265358979323846f;
        for (uint32_t r = 0; r <= rings; ++r) {
            const float v = static_cast<float>(r) / static_cast<float>(rings);
            const float theta = v * kPi;
            const float sinTheta = std::sin(theta);
            const float cosTheta = std::cos(theta);
            for (uint32_t s = 0; s <= sectors; ++s) {
                const float u = static_cast<float>(s) / static_cast<float>(sectors);
                const float phi = u * 2.0f * kPi;
                const glm::vec3 n(std::cos(phi) * sinTheta, cosTheta, std::sin(phi) * sinTheta);
                mesh.Vertices.push_back(n * radius);
                mesh.Normals.push_back(glm::normalize(n));
                mesh.UVs.push_back(glm::vec2(u, v));
            }
        }
        const uint32_t rowStride = sectors + 1u;
        for (uint32_t r = 0; r < rings; ++r) {
            for (uint32_t s = 0; s < sectors; ++s) {
                const uint32_t i0 = r * rowStride + s;
                const uint32_t i1 = i0 + 1u;
                const uint32_t i2 = (r + 1u) * rowStride + s;
                const uint32_t i3 = i2 + 1u;
                mesh.Indices.push_back(i0);
                mesh.Indices.push_back(i2);
                mesh.Indices.push_back(i1);
                mesh.Indices.push_back(i1);
                mesh.Indices.push_back(i2);
                mesh.Indices.push_back(i3);
            }
        }
        return mesh;
    }

    Axle::AxleMeshSource MakeCorrugatedGrid(uint32_t nx, uint32_t nz, float amplitude, bool twoMaterialSeam,
                                            std::vector<Axle::StaticMeshMaterialRange>& outRanges) {
        using namespace Axle;
        AxleMeshSource mesh;
        mesh.Name = "CorrugatedGrid";
        outRanges.clear();

        if (!twoMaterialSeam) {
            for (uint32_t z = 0; z <= nz; ++z) {
                for (uint32_t x = 0; x <= nx; ++x) {
                    const float fx = (static_cast<float>(x) / static_cast<float>(nx)) * 2.0f - 1.0f;
                    const float fz = (static_cast<float>(z) / static_cast<float>(nz)) * 2.0f - 1.0f;
                    const float fy = amplitude * std::sin(fx * 18.0f) * std::cos(fz * 18.0f);
                    mesh.Vertices.push_back(glm::vec3(fx * 4.0f, fy, fz * 4.0f));
                    mesh.Normals.push_back(glm::vec3(0.0f, 1.0f, 0.0f));
                    mesh.UVs.push_back(glm::vec2(0.5f * (fx + 1.0f), 0.5f * (fz + 1.0f)));
                }
            }
            const uint32_t row = nx + 1u;
            for (uint32_t z = 0; z < nz; ++z) {
                for (uint32_t x = 0; x < nx; ++x) {
                    const uint32_t i0 = z * row + x;
                    const uint32_t i1 = i0 + 1u;
                    const uint32_t i2 = (z + 1u) * row + x;
                    const uint32_t i3 = i2 + 1u;
                    mesh.Indices.push_back(i0); mesh.Indices.push_back(i2); mesh.Indices.push_back(i1);
                    mesh.Indices.push_back(i1); mesh.Indices.push_back(i2); mesh.Indices.push_back(i3);
                }
            }
            outRanges.push_back({ 0u, 0u, static_cast<uint32_t>(mesh.Indices.size()) });
            return mesh;
        }

        // Split across x = 0 with duplicated seam vertices along x = 0 and discontinuous UVs.
        const uint32_t halfX = nx / 2u;
        auto appendPatch = [&](uint32_t xStart, uint32_t xEnd, uint32_t matSlot, float uvBias) {
            const uint32_t cols = xEnd - xStart;
            const uint32_t baseV = static_cast<uint32_t>(mesh.Vertices.size());
            const uint32_t idxStart = static_cast<uint32_t>(mesh.Indices.size());
            for (uint32_t z = 0; z <= nz; ++z) {
                for (uint32_t x = xStart; x <= xEnd; ++x) {
                    const float fx = (static_cast<float>(x) / static_cast<float>(nx)) * 2.0f - 1.0f;
                    const float fz = (static_cast<float>(z) / static_cast<float>(nz)) * 2.0f - 1.0f;
                    const float fy = amplitude * std::sin(fx * 6.0f);
                    mesh.Vertices.push_back(glm::vec3(fx * 4.0f, fy, fz * 4.0f));
                    mesh.Normals.push_back(glm::normalize(glm::vec3(matSlot == 0u ? -0.1f : 0.1f, 1.0f, 0.0f)));
                    mesh.UVs.push_back(glm::vec2(uvBias + 0.5f * (fx + 1.0f), 0.5f * (fz + 1.0f)));
                }
            }
            const uint32_t row = cols + 1u;
            for (uint32_t z = 0; z < nz; ++z) {
                for (uint32_t x = 0; x < cols; ++x) {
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
        appendPatch(halfX, nx, 1u, 10.0f);
        return mesh;
    }

    Axle::AxleMeshSource MakeUnitBox12Tris() {
        using namespace Axle;
        AxleMeshSource box;
        box.Name = "UnitBox";
        const glm::vec3 corners[8] = {
            {-0.5f, -0.5f, -0.5f}, { 0.5f, -0.5f, -0.5f}, { 0.5f,  0.5f, -0.5f}, {-0.5f,  0.5f, -0.5f},
            {-0.5f, -0.5f,  0.5f}, { 0.5f, -0.5f,  0.5f}, { 0.5f,  0.5f,  0.5f}, {-0.5f,  0.5f,  0.5f}
        };
        box.Vertices.assign(std::begin(corners), std::end(corners));
        box.Normals.assign(8, glm::vec3(0.0f, 1.0f, 0.0f));
        box.UVs.assign(8, glm::vec2(0.0f));
        box.Indices = {
            0,2,1, 0,3,2, // back
            4,5,6, 4,6,7, // front
            0,4,7, 0,7,3, // left
            1,2,6, 1,6,5, // right
            3,7,6, 3,6,2, // top
            0,1,5, 0,5,4  // bottom
        };
        return box;
    }

    bool LevelsBitExactEqual(const Axle::StaticMeshLODChain& a, const Axle::StaticMeshLODChain& b) {
        if (a.SchemaVersion != b.SchemaVersion ||
            a.MeshOptimizerVersion != b.MeshOptimizerVersion ||
            a.SimplifyScale != b.SimplifyScale ||
            a.Levels.size() != b.Levels.size()) {
            return false;
        }
        for (size_t i = 0; i < a.Levels.size(); ++i) {
            const auto& la = a.Levels[i];
            const auto& lb = b.Levels[i];
            if (la.LevelIndex != lb.LevelIndex ||
                la.TargetRatio != lb.TargetRatio ||
                la.TargetTriangleCount != lb.TargetTriangleCount ||
                la.SourceTriangleCount != lb.SourceTriangleCount ||
                la.RelativeError != lb.RelativeError ||
                la.ObjectSpaceError != lb.ObjectSpaceError ||
                la.StopReason != lb.StopReason ||
                la.Positions != lb.Positions ||
                la.Normals != lb.Normals ||
                la.UVs != lb.UVs ||
                la.Indices != lb.Indices ||
                la.MaterialRanges != lb.MaterialRanges ||
                la.BoundsMin != lb.BoundsMin ||
                la.BoundsMax != lb.BoundsMax ||
                la.BoundingSphereCenter != lb.BoundingSphereCenter ||
                la.BoundingSphereRadius != lb.BoundingSphereRadius) {
                return false;
            }
        }
        return true;
    }

    bool TestPinAndDenseSphereLODTargets() {
        using namespace Axle;
        LOD_CHECK(GetMeshOptimizerVersion() == 1030u, "Pinned meshoptimizer v1.3 reports MESHOPTIMIZER_VERSION == 1030");
        LOD_CHECK(std::string(GetMeshOptimizerPinTag()) == "v1.3", "Pinned meshoptimizer tag is v1.3");
        LOD_CHECK(GeometryCooker::GetMeshOptimizerVersion() == 1030u, "GeometryCooker exposes pinned meshoptimizer version");

        const AxleMeshSource sphere = MakeUVSphere(32u, 32u, 2.5f); // 2048 tris
        const uint32_t baseTris = static_cast<uint32_t>(sphere.Indices.size() / 3u);
        LOD_CHECK(baseTris == 2048u, "UVSphere fixture has 2048 triangles");

        const GeometryCookResult cookRes = GeometryCooker::BuildStaticMeshLODs(sphere);
        LOD_CHECK(cookRes.Success && cookRes.MeshOptimizerVersion == 1030u, "GeometryCooker built UVSphere LOD chain");
        std::string chainErr;
        LOD_CHECK(StaticMeshLODBuilder::ValidateChain(cookRes.LODChain, &chainErr), "LOD chain validates cleanly");
        LOD_CHECK(cookRes.LODChain.Levels.size() == 4u, "4 LOD levels built (100/50/25/10%)");

        const auto& l0 = cookRes.LODChain.Levels[0];
        const auto& l1 = cookRes.LODChain.Levels[1];
        const auto& l2 = cookRes.LODChain.Levels[2];
        const auto& l3 = cookRes.LODChain.Levels[3];

        LOD_CHECK(l0.StopReason == StaticMeshLODStopReason::BaseLevel &&
                  l0.TriangleCount() == baseTris &&
                  l0.RelativeError == 0.0f &&
                  l0.Positions == sphere.Vertices &&
                  l0.Normals == sphere.Normals &&
                  l0.UVs == sphere.UVs &&
                  l0.Indices == sphere.Indices,
                  "LOD0 preserves authored vertices, attributes, and indices verbatim");

        // 50%, 25%, 10% targets within modest tolerance for smooth sphere
        LOD_CHECK(l1.StopReason == StaticMeshLODStopReason::TargetReached &&
                  l1.TriangleCount() >= 900u && l1.TriangleCount() <= 1150u,
                  "LOD1 hits ~50% triangle target");
        LOD_CHECK(l2.StopReason == StaticMeshLODStopReason::TargetReached &&
                  l2.TriangleCount() >= 450u && l2.TriangleCount() <= 580u,
                  "LOD2 hits ~25% triangle target");
        LOD_CHECK(l3.StopReason == StaticMeshLODStopReason::TargetReached &&
                  l3.TriangleCount() >= 180u && l3.TriangleCount() <= 240u,
                  "LOD3 hits ~10% triangle target");
        LOD_CHECK(l0.TriangleCount() > l1.TriangleCount() &&
                  l1.TriangleCount() > l2.TriangleCount() &&
                  l2.TriangleCount() > l3.TriangleCount(),
                  "Smooth dense sphere triangles decrease strictly across LOD0..LOD3");
        LOD_CHECK(l1.ObjectSpaceError <= l2.ObjectSpaceError && l2.ObjectSpaceError <= l3.ObjectSpaceError,
                  "Recorded object-space errors increase monotonically across coarser levels");
        return true;
    }

    bool TestErrorLimitAndTopologyAndMinFloorStopReasons() {
        using namespace Axle;

        // 1. Error limit reached on high-frequency corrugated grid with tight error cap
        std::vector<StaticMeshMaterialRange> singleRange;
        const AxleMeshSource bumpy = MakeCorrugatedGrid(32u, 32u, 0.75f, false, singleRange);
        StaticMeshLODProfile tightErrProfile;
        tightErrProfile.MaxRelativeErrors = { 0.0f, 0.002f, 0.003f, 0.004f };
        tightErrProfile.LockOpenBorders = true;
        const auto errRes = StaticMeshLODBuilder::Build(bumpy, tightErrProfile, singleRange);
        LOD_CHECK(errRes.Success && StaticMeshLODBuilder::ValidateChain(errRes.Chain),
                  "Tight-error corrugated chain builds and validates");
        bool sawErrorStop = false;
        for (size_t i = 1; i < errRes.Chain.Levels.size(); ++i) {
            if (errRes.Chain.Levels[i].StopReason == StaticMeshLODStopReason::ErrorLimitReached) {
                sawErrorStop = true;
            }
            LOD_CHECK(errRes.Chain.Levels[i].TriangleCount() > 0u,
                      "Error-limited level retains non-empty valid geometry");
        }
        LOD_CHECK(sawErrorStop, "Tight-error corrugated mesh records ErrorLimitReached stop reason");

        // 2. MinTrianglesReached on 12-triangle unit box
        const AxleMeshSource box = MakeUnitBox12Tris();
        const auto boxRes = StaticMeshLODBuilder::Build(box);
        LOD_CHECK(boxRes.Success && StaticMeshLODBuilder::ValidateChain(boxRes.Chain) &&
                  boxRes.Chain.Levels[1].StopReason == StaticMeshLODStopReason::MinTrianglesReached &&
                  boxRes.Chain.Levels[2].StopReason == StaticMeshLODStopReason::MinTrianglesReached &&
                  boxRes.Chain.Levels[3].StopReason == StaticMeshLODStopReason::MinTrianglesReached &&
                  boxRes.Chain.Levels[3].TriangleCount() == 12u,
                  "12-triangle box stops at MinTrianglesReached and retains all 12 triangles");

        // 3. TopologyLocked when all vertices are locked
        std::vector<uint8_t> allLocked(bumpy.Vertices.size(), 1u);
        StaticMeshLODProfile unlockedErr;
        unlockedErr.MaxRelativeErrors = { 0.0f, 0.2f, 0.4f, 0.8f };
        const auto lockedRes = StaticMeshLODBuilder::Build(bumpy, unlockedErr, singleRange, allLocked);
        LOD_CHECK(lockedRes.Success && StaticMeshLODBuilder::ValidateChain(lockedRes.Chain) &&
                  lockedRes.Chain.Levels[1].StopReason == StaticMeshLODStopReason::TopologyLocked &&
                  lockedRes.Chain.Levels[1].TriangleCount() == bumpy.Indices.size() / 3u,
                  "Fully locked mesh records TopologyLocked and retains last valid level");
        return true;
    }

    bool TestMultiMaterialAndAttributeSeamPreservation() {
        using namespace Axle;

        std::vector<StaticMeshMaterialRange> twoRanges;
        const AxleMeshSource twoMatMesh = MakeCorrugatedGrid(32u, 32u, 0.25f, true, twoRanges);
        StaticMeshLODProfile seamProfile;
        seamProfile.MaxRelativeErrors = { 0.0f, 0.05f, 0.12f, 0.25f };
        seamProfile.LockMaterialSeams = true;
        seamProfile.PreserveMaterialAssignments = true;

        const auto seamRes = GeometryCooker::BuildStaticMeshLODs(twoMatMesh, { seamProfile, twoRanges, {} });
        LOD_CHECK(seamRes.Success && StaticMeshLODBuilder::ValidateChain(seamRes.LODChain),
                  "Two-material split mesh LOD chain validates");
        LOD_CHECK(seamRes.LODChain.Levels[3].TriangleCount() < seamRes.LODChain.Levels[0].TriangleCount() / 2u,
                  "Two-material split mesh reduces interior triangles across LODs");

        for (const auto& lvl : seamRes.LODChain.Levels) {
            LOD_CHECK(lvl.MaterialRanges.size() == 2u &&
                      lvl.MaterialRanges[0].MaterialSlot == 0u &&
                      lvl.MaterialRanges[1].MaterialSlot == 1u &&
                      lvl.MaterialRanges[0].IndexCount > 0u &&
                      lvl.MaterialRanges[1].IndexCount > 0u,
                      "Both material slots 0 and 1 remain non-empty across every LOD level");

            // Check seam vertices at x == 0 still exist identically in both material submeshes (no seam tearing)
            uint32_t slot0SeamVerts = 0;
            uint32_t slot1SeamVerts = 0;
            for (const auto& r : lvl.MaterialRanges) {
                for (uint32_t i = r.IndexOffset; i < r.IndexOffset + r.IndexCount; ++i) {
                    const float x = lvl.Positions[lvl.Indices[i]].x;
                    if (std::fabs(x) < 1e-4f) {
                        if (r.MaterialSlot == 0u) ++slot0SeamVerts;
                        else ++slot1SeamVerts;
                    }
                }
            }
            LOD_CHECK(slot0SeamVerts >= 32u && slot1SeamVerts >= 32u,
                      "Material seam boundary along x == 0 stays locked and present on both material slots");
        }
        return true;
    }

    bool TestDeterminismAndInputValidation() {
        using namespace Axle;

        std::vector<StaticMeshMaterialRange> twoRanges;
        const AxleMeshSource mesh = MakeCorrugatedGrid(24u, 24u, 0.35f, true, twoRanges);
        const AxleMeshSource snapshot = mesh;

        const auto runA = StaticMeshLODBuilder::Build(mesh, {}, twoRanges);
        const auto runB = GeometryCooker::BuildStaticMeshLODs(mesh, { {}, twoRanges, {} });
        LOD_CHECK(runA.Success && runB.Success, "Both Asset and Cooker entry points succeed");
        LOD_CHECK(LevelsBitExactEqual(runA.Chain, runB.LODChain),
                  "Repeated builds via StaticMeshLODBuilder and GeometryCooker are bit-exact identical");
        LOD_CHECK(mesh.Vertices == snapshot.Vertices &&
                  mesh.Normals == snapshot.Normals &&
                  mesh.UVs == snapshot.UVs &&
                  mesh.Indices == snapshot.Indices,
                  "Source AxleMeshSource is never mutated");

        // Invalid input cases
        AxleMeshSource emptyMesh;
        LOD_CHECK(!StaticMeshLODBuilder::Build(emptyMesh).Success, "Reject empty source mesh");

        AxleMeshSource oobMesh = MakeUnitBox12Tris();
        oobMesh.Indices[0] = 9999u;
        LOD_CHECK(!StaticMeshLODBuilder::Build(oobMesh).Success, "Reject out-of-bounds index");

        AxleMeshSource badCountMesh = MakeUnitBox12Tris();
        badCountMesh.Indices.pop_back();
        LOD_CHECK(!StaticMeshLODBuilder::Build(badCountMesh).Success, "Reject non-triangle index count");

        AxleMeshSource nanMesh = MakeUnitBox12Tris();
        nanMesh.Vertices[0].x = std::numeric_limits<float>::quiet_NaN();
        LOD_CHECK(!StaticMeshLODBuilder::Build(nanMesh).Success, "Reject NaN vertex position");

        const AxleMeshSource okBox = MakeUnitBox12Tris();
        const std::vector<StaticMeshMaterialRange> badRanges = { { 0u, 0u, 12u } }; // incomplete coverage of 36 indices
        LOD_CHECK(!StaticMeshLODBuilder::Build(okBox, {}, badRanges).Success,
                  "Reject incomplete material range partitioning");

        return true;
    }

    bool TestLODSectionCodecAndMalformedInputs() {
        using namespace Axle;

        std::vector<StaticMeshMaterialRange> twoRanges;
        const AxleMeshSource mesh = MakeCorrugatedGrid(24u, 24u, 0.3f, true, twoRanges);
        const auto built = StaticMeshLODBuilder::Build(mesh, {}, twoRanges);
        LOD_CHECK(built.Success && built.Chain.Levels.size() == 4u, "Built 4-level corrugated chain for codec");

        std::vector<uint8_t> lodBytes;
        std::string err;
        LOD_CHECK(StaticMeshLODBuilder::SerializeLODSection(built.Chain, lodBytes, &err),
                  "SerializeLODSection succeeds");

        StaticMeshLODChain decoded;
        LOD_CHECK(StaticMeshLODBuilder::DeserializeLODSection(lodBytes, decoded, &err) &&
                  LevelsBitExactEqual(built.Chain, decoded),
                  "DeserializeLODSection round-trips bit-exact identical chain");

        // Reject truncated, bad magic, trailing byte, wrong meshoptimizer version, huge VertexCount overflow
        auto truncBytes = lodBytes;
        truncBytes.resize(lodBytes.size() - 5u);
        StaticMeshLODChain badChain;
        LOD_CHECK(!StaticMeshLODBuilder::DeserializeLODSection(truncBytes, badChain, &err),
                  "Reject truncated LODS payload");

        auto badMagic = lodBytes;
        badMagic[0] = 'X';
        LOD_CHECK(!StaticMeshLODBuilder::DeserializeLODSection(badMagic, badChain, &err),
                  "Reject bad LODS magic");

        auto trailing = lodBytes;
        trailing.push_back(0x00);
        LOD_CHECK(!StaticMeshLODBuilder::DeserializeLODSection(trailing, badChain, &err),
                  "Reject trailing bytes in LODS payload");

        auto badVer = lodBytes;
        const uint32_t wrongVer = 999u;
        std::memcpy(badVer.data() + 8, &wrongVer, sizeof(wrongVer));
        LOD_CHECK(!StaticMeshLODBuilder::DeserializeLODSection(badVer, badChain, &err),
                  "Reject wrong MeshOptimizerVersion in LODS payload");

        auto overflowCount = lodBytes;
        const uint32_t hugeVerts = 0x7FFFFFFFu;
        std::memcpy(overflowCount.data() + 24 + 68, &hugeVerts, sizeof(hugeVerts));
        LOD_CHECK(!StaticMeshLODBuilder::DeserializeLODSection(overflowCount, badChain, &err),
                  "Reject tampered huge VertexCount in LODS payload before allocation");

        // Mismatch between BASE and valid LODS (different mesh encoded into LODS section) -> recovers BASE LOD0
        const AxleMeshSource box = MakeUnitBox12Tris();
        SectionedBinaryWriter::SectionInput mismatchedLods{};
        LOD_CHECK(StaticMeshLODBuilder::MakeLODSectionInput(built.Chain, mismatchedLods), "Make mismatched LODS");
        std::vector<uint8_t> mismatchedBin;
        LOD_CHECK(AssetSerializer::SerializeAxleBinaryToMemory(box, mismatchedBin, {}, { mismatchedLods }),
                  "Serialize box with sphere/grid LODS mismatch");
        AxleMeshSource recovered;
        AxleBinaryLoadDiagnostics diag;
        LOD_CHECK(AssetSerializer::DeserializeAxleBinaryFromMemory(mismatchedBin, recovered, &diag) &&
                  diag.UsedOptionalFallback && !diag.HasDerivedLODs &&
                  recovered.DerivedLODs.Levels.size() == 1u &&
                  recovered.DerivedLODs.Levels[0].Positions == box.Vertices &&
                  recovered.DerivedLODs.Levels[0].Indices == box.Indices,
                  "BASE/LODS correspondence mismatch recovers valid BASE LOD0 cleanly");
        return true;
    }

    bool TestDerivedCacheProvenanceInvalidation() {
        using namespace Axle;

        ProjectCookProfileConfig profA;
        profA.Name = "Dev";
        profA.MaxMeshLODLevels = 4;
        profA.GenerateMeshLODs = true;
        ProjectCookProfileConfig profB = profA;
        profB.MaxMeshLODLevels = 2;

        const SHA256Digest profHashA = DerivedCacheStore::ComputeCookProfileHash(profA);
        const SHA256Digest profHashB = DerivedCacheStore::ComputeCookProfileHash(profB);
        LOD_CHECK(profHashA != profHashB, "CookProfile hash changes when MaxMeshLODLevels changes");

        StaticMeshLODProfile lodA = GeometryCooker::MakeLODProfileForCookProfile(profA);
        StaticMeshLODProfile lodC = lodA;
        lodC.TargetRatios[1] = 0.35f;

        const SHA256Digest srcHash1 = SHA256Hasher::ComputeString("MeshSourceV1");
        const SHA256Digest srcHash2 = SHA256Hasher::ComputeString("MeshSourceV2");

        const auto kBase = GeometryCooker::ComputeStaticMeshProductKey(101u, "meshes/Hero.axlemesh", srcHash1, profHashA, lodA, true);
        const auto kRepeat = GeometryCooker::ComputeStaticMeshProductKey(101u, "meshes/Hero.axlemesh", srcHash1, profHashA, lodA, true);
        const auto kUuid = GeometryCooker::ComputeStaticMeshProductKey(102u, "meshes/Hero.axlemesh", srcHash1, profHashA, lodA, true);
        const auto kPath = GeometryCooker::ComputeStaticMeshProductKey(101u, "meshes/Villain.axlemesh", srcHash1, profHashA, lodA, true);
        const auto kContent = GeometryCooker::ComputeStaticMeshProductKey(101u, "meshes/Hero.axlemesh", srcHash2, profHashA, lodA, true);
        const auto kCookProf = GeometryCooker::ComputeStaticMeshProductKey(101u, "meshes/Hero.axlemesh", srcHash1, profHashB, lodA, true);
        const auto kLodProf = GeometryCooker::ComputeStaticMeshProductKey(101u, "meshes/Hero.axlemesh", srcHash1, profHashA, lodC, true);
        const auto kGenOff = GeometryCooker::ComputeStaticMeshProductKey(101u, "meshes/Hero.axlemesh", srcHash1, profHashA, lodA, false);

        LOD_CHECK(kBase == kRepeat, "Identical provenance inputs yield identical ProductKey");
        LOD_CHECK(kBase != kUuid && kBase != kPath && kBase != kContent &&
                  kBase != kCookProf && kBase != kLodProf && kBase != kGenOff,
                  "Changing UUID, path, source content, cook profile, LOD profile, or GenerateMeshLODs invalidates ProductKey");
        return true;
    }

    bool TestLooseVsPackagedAXPKParityAndReadOnly() {
        using namespace Axle;

        const auto prevAssetDir = FileSystem::GetAssetDirectory();
        const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto sandbox = std::filesystem::temp_directory_path() / ("axle_m23b12_" + std::to_string(tick));
        std::filesystem::create_directories(sandbox / "assets" / "scenes");
        std::filesystem::create_directories(sandbox / "assets" / "meshes");

        struct CleanupGuard {
            std::filesystem::path PrevDir;
            std::filesystem::path Dir;
            ~CleanupGuard() {
                FileSystem::UnmountPackage();
                FileSystem::SetAssetDirectory(PrevDir);
                std::error_code ec;
                std::filesystem::remove_all(Dir, ec);
            }
        } guard{ prevAssetDir, sandbox };

        const auto projPath = sandbox / "Game.axleproj";
        const auto assets = sandbox / "assets";
        FileSystem::WriteTextFile(projPath,
            "Project:\n"
            "  SchemaVersion: 2\n"
            "  Name: M23B12ParityTest\n"
            "  StartScene: scenes/Start.axlescene\n"
            "  AssetDirectory: assets\n");
        FileSystem::WriteTextFile(assets / "scenes" / "Start.axlescene",
            "# AxleFileIdentity: 1 100\n"
            "Scene: Start\n"
            "Entities:\n"
            "  - Entity: 1\n"
            "    TagComponent:\n"
            "      Tag: Sphere\n"
            "    MeshInstance3D:\n"
            "      AssetPath: meshes/HeroSphere.axlemesh\n");

        const AxleMeshSource sphere = MakeUVSphere(32u, 32u, 2.5f);
        const auto meshTextPath = assets / "meshes" / "HeroSphere.axlemesh";
        LOD_CHECK(AssetSerializer::SaveToAxleText(meshTextPath, sphere), "Saved dense HeroSphere.axlemesh");

        // 1. Editor loose load (cold bake + warm reload)
        FileSystem::UnmountPackage();
        FileSystem::SetAssetDirectory(assets);
        const auto looseCold = AssetSerializer::LoadMesh(meshTextPath);
        const auto looseWarm = AssetSerializer::LoadMesh(meshTextPath);
        LOD_CHECK(looseCold.Success && !looseCold.LoadedFromCache &&
                  looseWarm.Success && looseWarm.LoadedFromCache &&
                  LevelsBitExactEqual(looseCold.SourceData.DerivedLODs, looseWarm.SourceData.DerivedLODs) &&
                  looseWarm.SourceData.DerivedLODs.Levels.size() == 4u,
                  "Editor loose cold bake and warm reload match bit-exact with 4 LOD levels");

        // Remove .cache before ProjectCooker so cold DerivedCache + package read comes from clean cook
        std::filesystem::remove_all(assets / "meshes" / ".cache");

        // 2. Cold and warm ProjectCooker into AXPK v2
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

        const CookResult rCold = ProjectCooker::CookProject(cs);
        LOD_CHECK(rCold.Success && rCold.DerivedCacheMisses == 1 && rCold.DerivedCacheHits == 0,
                  "ProjectCooker cold cook builds HeroSphere AXDC v3 + LODS once");
        const CookResult rWarm = ProjectCooker::CookProject(cs);
        LOD_CHECK(rWarm.Success && rWarm.DerivedCacheHits == 1 && rWarm.DerivedCacheMisses == 0,
                  "ProjectCooker warm cook reuses DerivedCache");

        // Hash AXPK before mounting to verify strict read-only contract
        bool hashOk = false;
        const SHA256Digest pakHashBefore = SHA256Hasher::ComputeFile(rCold.PackagePath, &hashOk);
        LOD_CHECK(hashOk, "Computed pre-mount AXPK SHA-256");

        // 3. Mount AXPK v2 read-only in strict package mode & load packaged .axlebin
        FileSystem::MountPackage(rCold.PackagePath);
        FileSystem::SetStrictPackageMode(true);

        AxleMeshSource packagedMesh;
        AxleBinaryLoadDiagnostics pakDiag;
        LOD_CHECK(AssetSerializer::LoadFromAxleBinary("meshes/.cache/HeroSphere.axlebin", packagedMesh, &pakDiag) &&
                  pakDiag.FormatVersion == 3 && !pakDiag.UsedOptionalFallback &&
                  pakDiag.HasDerivedLODs && pakDiag.DerivedLODCount == 4u,
                  "Mounted AXPK v2 serves AXDC v3 HeroSphere.axlebin with 4 derived LODs");
        LOD_CHECK(LevelsBitExactEqual(looseWarm.SourceData.DerivedLODs, packagedMesh.DerivedLODs),
                  "Editor loose and Runtime AXPK packaged LOD chains are bit-exact identical");

        // Verify LoadMesh under mounted package never writes disk .cache files and leaves AXPK unmodified
        std::filesystem::remove_all(assets / "meshes" / ".cache");
        const auto pakTextReload = AssetSerializer::LoadMesh("meshes/HeroSphere.axlemesh");
        LOD_CHECK(pakTextReload.Success && !std::filesystem::exists(assets / "meshes" / ".cache"),
                  "Mounted AXPK mode never creates disk .cache writes during LoadMesh");
        const SHA256Digest pakHashAfter = SHA256Hasher::ComputeFile(rCold.PackagePath, &hashOk);
        LOD_CHECK(hashOk && pakHashBefore == pakHashAfter,
                  "Mounted AXPK v2 package stays strictly read-only byte-for-byte");
        FileSystem::UnmountPackage();

        // 4. Cook with GenerateMeshLODs = false -> emits BASE only; load recovers 1-level LOD0 cleanly
        FileSystem::WriteTextFile(projPath,
            "Project:\n"
            "  SchemaVersion: 2\n"
            "  Name: M23B12NoLODTest\n"
            "  StartScene: scenes/Start.axlescene\n"
            "  AssetDirectory: assets\n"
            "  DefaultCookProfile: Development\n"
            "  CookProfiles:\n"
            "    - Name: Development\n"
            "      MaxTextureResolution: 2048\n"
            "      TextureCompressionPolicy: BCn\n"
            "      CompressionLevel: 6\n"
            "      RejectOversizedTextures: false\n"
            "      GenerateMeshLODs: false\n"
            "      MaxMeshLODLevels: 4\n");
        cs.OutputDirectory = sandbox / "OutNoLOD";
        const CookResult rNoLod = ProjectCooker::CookProject(cs);
        LOD_CHECK(rNoLod.Success && rNoLod.DerivedCacheMisses == 1 && rNoLod.DerivedCacheHits == 0,
                  "GenerateMeshLODs: false invalidates DerivedCache and rebuilds BASE-only AXDC");
        FileSystem::MountPackage(rNoLod.PackagePath);
        AxleMeshSource noLodMesh;
        AxleBinaryLoadDiagnostics noLodDiag;
        LOD_CHECK(AssetSerializer::LoadFromAxleBinary("meshes/.cache/HeroSphere.axlebin", noLodMesh, &noLodDiag) &&
                  !noLodDiag.UsedOptionalFallback && !noLodDiag.HasDerivedLODs &&
                  noLodDiag.DerivedLODCount == 1u &&
                  noLodMesh.DerivedLODs.Levels.size() == 1u &&
                  noLodMesh.DerivedLODs.Levels[0].Positions == noLodMesh.Vertices &&
                  noLodMesh.DerivedLODs.Levels[0].Positions == looseWarm.SourceData.Vertices &&
                  noLodMesh.DerivedLODs.Levels[0].Indices == noLodMesh.Indices &&
                  noLodMesh.DerivedLODs.Levels[0].Indices == sphere.Indices,
                  "BASE-only AXDC v3 without LODS recovers valid LOD0 cleanly");
        return true;
    }

} // namespace

int main() {
    Axle::Log::Init();
    bool ok = true;
    ok = TestPinAndDenseSphereLODTargets() && ok;
    ok = TestErrorLimitAndTopologyAndMinFloorStopReasons() && ok;
    ok = TestMultiMaterialAndAttributeSeamPreservation() && ok;
    ok = TestDeterminismAndInputValidation() && ok;
    ok = TestLODSectionCodecAndMalformedInputs() && ok;
    ok = TestDerivedCacheProvenanceInvalidation() && ok;
    ok = TestLooseVsPackagedAXPKParityAndReadOnly() && ok;
    std::cout << "[StaticMeshLODUnitTests] " << (ok ? "PASS" : "FAIL") << "\n";
    return ok ? 0 : 1;
}
