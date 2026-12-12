#include <Kite/AssetDSL.hpp>
#include <Kite/AssetImporter.hpp>
#include <Kite/AssetLinter.hpp>
#include <Kite/AssetTypes.hpp>
#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/Components.hpp>
#include <Kite/CookGraph.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GeometryCooker.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/Package.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/Project.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/VirtualGeometryPage.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

    using namespace Kite;

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    struct ScopedTempDir {
        std::filesystem::path Root;

        explicit ScopedTempDir(const std::string& tag) {
            std::error_code ec;
            Root = std::filesystem::temp_directory_path(ec) / ("KiteM26Lint_" + tag);
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root / "assets", ec);
        }

        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    KiteMeshSource MakeClosedOctahedronMesh(const std::string& name = "ValidOctahedron") {
        KiteMeshSource mesh;
        mesh.Name = name;
        mesh.Vertices = {
            {  1.0f,  0.0f,  0.0f },
            { -1.0f,  0.0f,  0.0f },
            {  0.0f,  1.0f,  0.0f },
            {  0.0f, -1.0f,  0.0f },
            {  0.0f,  0.0f,  1.0f },
            {  0.0f,  0.0f, -1.0f }
        };
        mesh.Normals = mesh.Vertices;
        mesh.UVs.assign(mesh.Vertices.size(), { 0.5f, 0.5f });
        mesh.Indices = {
            0, 2, 4,   4, 2, 1,   1, 2, 5,   5, 2, 0,
            4, 3, 0,   1, 3, 4,   5, 3, 1,   0, 3, 5
        };
        mesh.BoundingSize = { 2.0f, 2.0f, 2.0f };
        mesh.HalfExtent = { 1.0f, 1.0f, 1.0f };
        return mesh;
    }

    KiteMeshSource MakeDenseGridMesh(uint32_t gridN, const std::string& name) {
        KiteMeshSource src{};
        src.Name = name;
        const uint32_t stride = gridN + 1u;
        const size_t vCount = static_cast<size_t>(stride) * stride;
        src.Vertices.resize(vCount);
        src.Normals.resize(vCount);
        src.UVs.resize(vCount);

        for (uint32_t z = 0u; z <= gridN; ++z) {
            const float v = static_cast<float>(z) / static_cast<float>(gridN);
            for (uint32_t x = 0u; x <= gridN; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(gridN);
                const float wx = (u - 0.5f) * 10.0f;
                const float wz = (v - 0.5f) * 10.0f;
                const float wy = 0.35f * std::sin(wx) * std::cos(wz);
                const size_t idx = static_cast<size_t>(z) * stride + x;
                src.Vertices[idx] = { wx, wy, wz };
                src.Normals[idx] = { 0.0f, 1.0f, 0.0f };
                src.UVs[idx] = { u, v };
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
        src.BoundingSize = { 10.0f, 1.0f, 10.0f };
        src.HalfExtent = { 5.0f, 0.5f, 5.0f };
        return src;
    }

    bool WriteProjectFile(const std::filesystem::path& projPath,
                          bool generateVPAG = true,
                          u32 budgetMB = 256u) {
        auto project = std::make_shared<Project>();
        auto& cfg = project->GetConfig();
        cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
        cfg.Name = "LintFixture";
        cfg.StartScene = "Start.kitescene";
        cfg.AssetDirectory = "assets";
        cfg.DefaultCookProfile = "Development";
        cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
        for (auto& prof : cfg.CookProfiles) {
            prof.GenerateVirtualGeometryPages = generateVPAG;
            prof.NanitePagePoolBudgetMB = budgetMB;
        }
        ProjectSerializer serializer(project);
        return serializer.Serialize(projPath);
    }

    bool WriteSimpleScene(const std::filesystem::path& scenePath,
                          const std::vector<std::string>& meshPaths,
                          const std::vector<std::string>& materialPaths = {}) {
        std::ostringstream oss;
        oss << "Scene: LintScene\nEntities:\n";
        uint64_t nextID = 1000ull;
        const size_t count = (std::max)(meshPaths.size(), materialPaths.size());
        for (size_t i = 0; i < count; ++i) {
            oss << "  - Entity: " << (nextID++) << "\n"
                << "    TagComponent:\n"
                << "      Tag: Entity_" << i << "\n"
                << "    TransformComponent:\n"
                << "      Translation: [0, 0, 0]\n"
                << "      Rotation: [1, 0, 0, 0]\n"
                << "      Scale: [1, 1, 1]\n";
            if (i < meshPaths.size() && !meshPaths[i].empty()) {
                oss << "    MeshInstance3D:\n"
                    << "      AssetPath: \"" << meshPaths[i] << "\"\n";
            }
            if (i < materialPaths.size() && !materialPaths[i].empty()) {
                oss << "    MaterialComponent:\n"
                    << "      AssetPath: \"" << materialPaths[i] << "\"\n";
            }
        }
        std::string err;
        return FileSystem::WriteTextFileAtomically(scenePath, oss.str(), &err);
    }

    bool SaveMaterialGraphWithID(const std::filesystem::path& path,
                                 MaterialGraphDocument& doc,
                                 uint64_t identity) {
        doc.Identity = identity;
        MaterialGraphDiagnostic diag;
        if (!MaterialGraph::Save(path, doc, &diag)) {
            std::cerr << "[ERROR] MaterialGraph::Save failed: " << diag.Code << ": " << diag.Message << "\n";
            return false;
        }
        return true;
    }

    MaterialGraphDocument MakeExtendedMaterialGraph(const std::string& name) {
        MaterialGraphDocument doc = MaterialGraph::Create(name);
        const auto* surfaceDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
        if (surfaceDef && surfaceDef->Signatures.size() > 3u) {
            doc.Nodes.front().Inputs.clear();
            for (const auto& pin : surfaceDef->Signatures[3].Inputs) {
                doc.Nodes.front().Inputs.push_back(MaterialGraphPin{ pin.Name, *pin.Type, pin.Default, {} });
            }
        }
        return doc;
    }

    void SetOutputPinDefault(MaterialGraphDocument& doc, const std::string& pinName, MaterialValue val) {
        for (auto& node : doc.Nodes) {
            if (node.ID != 1) continue;
            for (auto& pin : node.Inputs) {
                if (pin.Name == pinName) {
                    pin.Default = std::move(val);
                    return;
                }
            }
            node.Inputs.push_back(MaterialGraphPin{ pinName, val.Type, std::move(val), {} });
            return;
        }
    }

    bool HasDiag(const AssetLintReport& report,
                 CookGraphDiagnosticSeverity sev,
                 std::string_view code,
                 std::string_view msgSubstring = {}) {
        for (const auto& d : report.Diagnostics) {
            if (d.Severity == sev && d.Code == code) {
                if (msgSubstring.empty() || d.Message.find(msgSubstring) != std::string::npos) {
                    return true;
                }
            }
        }
        return false;
    }

    bool TestCleanBaselineAndProjectRoundTrip() {
        ScopedTempDir tmp("Clean");
        const std::filesystem::path projPath = tmp.Root / "LintFixture.kiteproj";
        if (!Check(WriteProjectFile(projPath, false, 512u), "ProjectSerializer::Serialize must succeed")) return false;

        auto loaded = std::make_shared<Project>();
        ProjectSerializer loader(loaded);
        if (!Check(loader.Deserialize(projPath), "ProjectSerializer::Deserialize must succeed")) return false;
        const ProjectCookProfileConfig* devProf = nullptr;
        for (const auto& p : loaded->GetConfig().CookProfiles) {
            if (p.Name == "Development") {
                devProf = &p;
                break;
            }
        }
        if (!Check(devProf != nullptr &&
                   devProf->GenerateVirtualGeometryPages == false &&
                   devProf->NanitePagePoolBudgetMB == 512u,
                   "CookProfile Nanite fields must round-trip cleanly through ProjectSerializer")) {
            return false;
        }

        if (!Check(WriteProjectFile(projPath, true, 256u), "Resetting clean ProjectConfig must succeed")) return false;

        // Clean cooked .kitebin with CDAG v2 + VPAG
        const KiteMeshSource octa = MakeClosedOctahedronMesh("CleanOcta");
        std::vector<uint8_t> ktdcBytes;
        GeometryCookRequest cookReq{};
        cookReq.VPAGProfile.TargetPageBytes = 1024u;
        cookReq.VPAGProfile.MaxPageBytes = 8192u;
        cookReq.VPAGProfile.AllowSmallTestPageBudget = true;
        std::string cookErr;
        if (!Check(GeometryCooker::CookStaticMeshBinary(
                       octa, SHA256Digest{}, cookReq, true, ktdcBytes, cookErr, nullptr,
                       true, nullptr, true, nullptr, true, nullptr),
                   "Cooking clean octahedron .kitebin must succeed: " + cookErr)) {
            return false;
        }
        if (!Check(FileSystem::WriteBinaryFileAtomically(tmp.Root / "assets/clean.kitebin", ktdcBytes.data(), ktdcBytes.size()),
                   "Writing clean.kitebin must succeed")) {
            return false;
        }

        // Clean opaque MaterialGraph
        MaterialGraphDocument matDoc = MaterialGraph::Create("CleanOpaque");
        if (!Check(SaveMaterialGraphWithID(tmp.Root / "assets/clean_mat.kiteasset", matDoc, 90001ull),
                   "Saving clean MaterialGraph must succeed")) {
            return false;
        }

        if (!Check(WriteSimpleScene(tmp.Root / "assets/Start.kitescene", { "clean.kitebin" }, { "clean_mat.kiteasset" }),
                   "Writing clean scene must succeed")) {
            return false;
        }

        AssetLintOptions opts{};
        opts.ProfileName = "Development";
        opts.NaniteStreamingWarningTriangleThreshold = 10u; // Verify valid CDAG v2 + VPAG does NOT trigger G002!
        std::string preflightErr;
        AssetLintReport report{};
        const bool okPreflight = AssetLinter::RunExportPreflight(projPath, opts, preflightErr, &report);
        if (!Check(okPreflight && report.Passed() && report.ErrorCount == 0 && report.WarningCount == 0,
                   "Clean Nanite baseline must pass with 0 errors and 0 warnings:\n" + report.FormatText())) {
            return false;
        }
        return true;
    }

    bool TestG001InvalidAndNonManifoldGeometry() {
        bool ok = true;

        // 1a. Non-manifold edge (>2 triangles sharing edge 0-1)
        {
            ScopedTempDir tmp("G001_NonManifold");
            const std::filesystem::path projPath = tmp.Root / "Project.kiteproj";
            ok &= Check(WriteProjectFile(projPath, true, 256u), "G001_NonManifold project write");

            KiteMeshSource badMesh = MakeClosedOctahedronMesh("NonManifold");
            badMesh.Vertices.push_back({ 0.0f, 0.5f, -0.5f });
            // Edge (0, 2) already belongs to tris (0,2,4) and (5,2,0). Add a 3rd triangle sharing edge (0,2).
            badMesh.Indices.push_back(0u);
            badMesh.Indices.push_back(2u);
            badMesh.Indices.push_back(6u);
            ok &= Check(AssetSerializer::SaveToKiteText(tmp.Root / "assets/nonmanifold.kiteasset", badMesh),
                        "Saving nonmanifold.kiteasset");
            ok &= Check(WriteSimpleScene(tmp.Root / "assets/Start.kitescene", { "nonmanifold.kiteasset" }),
                        "Saving nonmanifold scene");

            const AssetLintReport report = AssetLinter::LintProject(projPath);
            ok &= Check(!report.Passed() && report.ExitCode == LintExitCode::LintFailed &&
                        HasDiag(report, CookGraphDiagnosticSeverity::Error, "G001", "non-manifold"),
                        "Non-manifold static mesh must fail with Error G001:\n" + report.FormatText());
            bool hasProv = false;
            for (const auto& d : report.Diagnostics) {
                if (d.Code == "G001" && !d.ProvenanceChain.empty()) hasProv = true;
            }
            ok &= Check(hasProv, "G001 diagnostic must include non-empty ProvenanceChain");
        }

        // 1b. Zero-area / degenerate collinear triangle
        {
            ScopedTempDir tmp("G001_ZeroArea");
            const std::filesystem::path projPath = tmp.Root / "Project.kiteproj";
            ok &= Check(WriteProjectFile(projPath, true, 256u), "G001_ZeroArea project write");

            KiteMeshSource degMesh;
            degMesh.Name = "ZeroArea";
            degMesh.Vertices = { { 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, { 2.0f, 0.0f, 0.0f } };
            degMesh.Indices = { 0u, 1u, 2u };
            ok &= Check(AssetSerializer::SaveToKiteText(tmp.Root / "assets/zeroarea.kiteasset", degMesh),
                        "Saving zeroarea.kiteasset");
            ok &= Check(WriteSimpleScene(tmp.Root / "assets/Start.kitescene", { "zeroarea.kiteasset" }),
                        "Saving zeroarea scene");

            const AssetLintReport report = AssetLinter::LintProject(projPath);
            ok &= Check(!report.Passed() &&
                        HasDiag(report, CookGraphDiagnosticSeverity::Error, "G001", "zero-area"),
                        "Zero-area triangle static mesh must fail with Error G001:\n" + report.FormatText());
        }

        // 1c. Corrupt CDAG section in .kitebin
        {
            ScopedTempDir tmp("G001_CorruptCDAG");
            const std::filesystem::path projPath = tmp.Root / "Project.kiteproj";
            ok &= Check(WriteProjectFile(projPath, true, 256u), "G001_CorruptCDAG project write");

            const KiteMeshSource octa = MakeClosedOctahedronMesh("CorruptCDAG");
            std::vector<uint8_t> ktdcBytes;
            std::string cookErr;
            GeometryCookRequest req{};
            ok &= Check(GeometryCooker::CookStaticMeshBinary(
                            octa, SHA256Digest{}, req, true, ktdcBytes, cookErr, nullptr,
                            true, nullptr, true, nullptr, true, nullptr),
                        "Cook valid .kitebin before corrupting CDAG");

            SectionedBinaryReader reader;
            ok &= Check(reader.Parse(ktdcBytes, "MESH"), "Parse valid .kitebin KTDC");
            const KTDCSectionEntry* cdagSec = reader.FindSection("CDAG");
            ok &= Check(cdagSec != nullptr && cdagSec->Size64 > 16ull, "Locate CDAG section");
            if (cdagSec && cdagSec->Offset64 + 12ull < ktdcBytes.size()) {
                ktdcBytes[static_cast<size_t>(cdagSec->Offset64) + 8u] ^= 0xFFu;
            }
            ok &= Check(FileSystem::WriteBinaryFileAtomically(tmp.Root / "assets/corrupt.kitebin", ktdcBytes.data(), ktdcBytes.size()),
                        "Write corrupt.kitebin");
            ok &= Check(WriteSimpleScene(tmp.Root / "assets/Start.kitescene", { "corrupt.kitebin" }),
                        "Write corrupt scene");

            const AssetLintReport report = AssetLinter::LintProject(projPath);
            ok &= Check(!report.Passed() &&
                        HasDiag(report, CookGraphDiagnosticSeverity::Error, "G001", "CDAG"),
                        "Corrupt CDAG section in .kitebin must fail with Error G001:\n" + report.FormatText());
        }

        return ok;
    }

    bool TestG002OversizedUnstreamedMeshWarning() {
        bool ok = true;

        // 2a. Oversized > 50,000 tris .kitebin without CDAG/VPAG triggers Warning G002 under default threshold!
        {
            ScopedTempDir tmp("G002_Default50k");
            const std::filesystem::path projPath = tmp.Root / "Project.kiteproj";
            ok &= Check(WriteProjectFile(projPath, true, 256u), "G002_50k project write");

            // 160x160 quads = 51,200 triangles (>= default 50,000 threshold).
            const KiteMeshSource hugeGrid = MakeDenseGridMesh(160u, "HugeUnstreamed");
            std::vector<uint8_t> ktdcNoNanite;
            std::string cookErr;
            GeometryCookRequest req{};
            ok &= Check(GeometryCooker::CookStaticMeshBinary(
                            hugeGrid, SHA256Digest{}, req, false, ktdcNoNanite, cookErr, nullptr,
                            false, nullptr, false, nullptr, false, nullptr),
                        "Cook unstreamed 51.2k-tri .kitebin");
            ok &= Check(FileSystem::WriteBinaryFileAtomically(tmp.Root / "assets/huge.kitebin", ktdcNoNanite.data(), ktdcNoNanite.size()),
                        "Write huge.kitebin");
            ok &= Check(WriteSimpleScene(tmp.Root / "assets/Start.kitescene", { "huge.kitebin" }),
                        "Write huge scene");

            const AssetLintReport defaultReport = AssetLinter::LintProject(projPath);
            ok &= Check(defaultReport.Passed() &&
                        HasDiag(defaultReport, CookGraphDiagnosticSeverity::Warning, "G002", "VPAG"),
                        "51.2k-tri .kitebin without VPAG/CDAG v2 must emit Warning G002:\n" + defaultReport.FormatText());

            AssetLintOptions strictOpts{};
            strictOpts.WarningsAsErrors = true;
            const AssetLintReport strictReport = AssetLinter::LintProject(projPath, strictOpts);
            ok &= Check(!strictReport.Passed() && strictReport.ExitCode == LintExitCode::LintFailed,
                        "G002 warning must fail lint when WarningsAsErrors=true");
        }

        // 2b. Oversized .kiteasset source mesh with GenerateVirtualGeometryPages=false in CookProfile triggers Warning G002
        {
            ScopedTempDir tmp("G002_ProfileDisabled");
            const std::filesystem::path projPath = tmp.Root / "Project.kiteproj";
            ok &= Check(WriteProjectFile(projPath, false, 256u), "G002_ProfileDisabled project write");

            const KiteMeshSource medGrid = MakeDenseGridMesh(20u, "Grid20"); // 800 triangles
            ok &= Check(AssetSerializer::SaveToKiteText(tmp.Root / "assets/grid20.kiteasset", medGrid),
                        "Save grid20.kiteasset");
            ok &= Check(WriteSimpleScene(tmp.Root / "assets/Start.kitescene", { "grid20.kiteasset" }),
                        "Write grid20 scene");

            AssetLintOptions opts{};
            opts.NaniteStreamingWarningTriangleThreshold = 500u;
            const AssetLintReport report = AssetLinter::LintProject(projPath, opts);
            ok &= Check(report.Passed() &&
                        HasDiag(report, CookGraphDiagnosticSeverity::Warning, "G002", "VPAG"),
                        "Mesh above threshold with GenerateVirtualGeometryPages=false must emit Warning G002:\n" + report.FormatText());
        }

        return ok;
    }

    bool TestG003PagePoolBudgetDiagnostics() {
        bool ok = true;

        // 3a. Invalid budgets (0, 16, 8192) -> Error G003
        for (const u32 badBudget : { 0u, 16u, 8192u }) {
            ScopedTempDir tmp("G003_Invalid_" + std::to_string(badBudget));
            const std::filesystem::path projPath = tmp.Root / "Project.kiteproj";
            ok &= Check(WriteProjectFile(projPath, true, badBudget), "Write bad budget project");
            ok &= Check(AssetSerializer::SaveToKiteText(tmp.Root / "assets/octa.kiteasset", MakeClosedOctahedronMesh()),
                        "Save octa.kiteasset");
            ok &= Check(WriteSimpleScene(tmp.Root / "assets/Start.kitescene", { "octa.kiteasset" }),
                        "Write scene");

            const AssetLintReport report = AssetLinter::LintProject(projPath);
            ok &= Check(!report.Passed() &&
                        HasDiag(report, CookGraphDiagnosticSeverity::Error, "G003"),
                        "NanitePagePoolBudgetMB=" + std::to_string(badBudget) +
                            " must fail with Error G003:\n" + report.FormatText());
        }

        // 3b. Under-provisioned budget (32 MB = 256 physical slots) with VPAG working set > 32 MB -> Warning G003
        {
            ScopedTempDir tmp("G003_UnderProvisioned");
            const std::filesystem::path projPath = tmp.Root / "Project.kiteproj";
            ok &= Check(WriteProjectFile(projPath, true, 32u), "Write 32 MB budget project");

            // Cook a 48x48 grid (4,608 tris) with small test VPAG page size so it splits into ~45+ VPAG pages.
            const KiteMeshSource grid = MakeDenseGridMesh(48u, "MultiPageGrid");
            GeometryCookRequest cookReq{};
            cookReq.VPAGProfile.TargetPageBytes = 4096u;
            cookReq.VPAGProfile.MaxPageBytes = 8192u;
            cookReq.VPAGProfile.AllowSmallTestPageBudget = true;
            std::vector<uint8_t> ktdcBytes;
            VirtualGeometryPageData vpagData;
            std::string cookErr;
            ok &= Check(GeometryCooker::CookStaticMeshBinary(
                            grid, SHA256Digest{}, cookReq, true, ktdcBytes, cookErr, nullptr,
                            true, nullptr, true, nullptr, true, &vpagData),
                        "Cook multi-page grid .kitebin: " + cookErr);
            const uint32_t pagesPerMesh = (std::max)(1u, vpagData.Directory.PageCount());
            const uint32_t copiesNeeded = (260u / pagesPerMesh) + 1u;

            std::vector<std::string> meshPaths;
            for (uint32_t i = 0; i < copiesNeeded; ++i) {
                const std::string rel = "mesh_" + std::to_string(i) + ".kitebin";
                ok &= Check(FileSystem::WriteBinaryFileAtomically(tmp.Root / "assets" / rel, ktdcBytes.data(), ktdcBytes.size()),
                            "Write " + rel);
                meshPaths.push_back(rel);
            }
            ok &= Check(WriteSimpleScene(tmp.Root / "assets/Start.kitescene", meshPaths),
                        "Write multi-mesh scene");

            const AssetLintReport report = AssetLinter::LintProject(projPath);
            ok &= Check(report.Passed() && report.ErrorCount == 0 &&
                        HasDiag(report, CookGraphDiagnosticSeverity::Warning, "G003", "under-provisioned"),
                        "VPAG working set > 32 MB budget must emit Warning G003:\n" + report.FormatText());
        }

        return ok;
    }

    bool TestG004MaterialGraphVisBufferFallback() {
        bool ok = true;
        ScopedTempDir tmp("G004_Materials");
        const std::filesystem::path projPath = tmp.Root / "Project.kiteproj";
        ok &= Check(WriteProjectFile(projPath, true, 256u), "G004 project write");
        ok &= Check(AssetSerializer::SaveToKiteText(tmp.Root / "assets/octa.kiteasset", MakeClosedOctahedronMesh()),
                    "Save octa.kiteasset");

        // 4a. Subsurface Opaque MaterialGraph -> Warning G004 (MG_VIS_SUBSURFACE)
        {
            MaterialGraphDocument doc = MakeExtendedMaterialGraph("SubsurfaceMat");
            SetOutputPinDefault(doc, "SubsurfaceColor", MaterialValue{ MaterialValueType::Float3, { 0.8f, 0.2f, 0.1f } });
            SetOutputPinDefault(doc, "SubsurfaceRadius", MaterialValue{ MaterialValueType::Float, { 1.5f } });
            ok &= Check(SaveMaterialGraphWithID(tmp.Root / "assets/mat_subsurface.kiteasset", doc, 91001ull),
                        "Save mat_subsurface");
        }

        // 4b. Dual-lobe (Clearcoat + Sheen) Opaque MaterialGraph -> Warning G004 (MG_VIS_DUAL_LOBE)
        {
            MaterialGraphDocument doc = MakeExtendedMaterialGraph("DualLobeMat");
            SetOutputPinDefault(doc, "Clearcoat", MaterialValue{ MaterialValueType::Float, { 0.8f } });
            SetOutputPinDefault(doc, "SheenColor", MaterialValue{ MaterialValueType::Float3, { 0.5f, 0.6f, 0.7f } });
            SetOutputPinDefault(doc, "SheenRoughness", MaterialValue{ MaterialValueType::Float, { 0.35f } });
            ok &= Check(SaveMaterialGraphWithID(tmp.Root / "assets/mat_duallobe.kiteasset", doc, 91002ull),
                        "Save mat_duallobe");
        }

        // 4c. ParticleColor node on Mesh MaterialGraph -> Warning G004 (MG_BINDLESS_PARTICLE_NODE)
        {
            MaterialGraphDocument doc = MaterialGraph::Create("ParticleOnMeshMat");
            MaterialGraphNode pt;
            pt.ID = 2;
            pt.Type = "ParticleColor";
            pt.Outputs = {
                { "rgba", MaterialValueType::Float4, std::nullopt, {} },
                { "rgb", MaterialValueType::Float3, std::nullopt, {} },
                { "a", MaterialValueType::Float, std::nullopt, {} }
            };
            doc.Nodes.push_back(std::move(pt));
            doc.Connections.push_back({ { 2, "rgb" }, { 1, "BaseColor" }, {} });
            ok &= Check(SaveMaterialGraphWithID(tmp.Root / "assets/mat_particle_mesh.kiteasset", doc, 91003ull),
                        "Save mat_particle_mesh");
        }

        // 4d. Cutout MaterialGraph -> VisBuffer-eligible in M36-C1.2 (ZERO G004 warnings)
        {
            MaterialGraphDocument doc = MaterialGraph::Create("CutoutMat");
            doc.SurfaceType = "Cutout";
            ok &= Check(SaveMaterialGraphWithID(tmp.Root / "assets/mat_cutout.kiteasset", doc, 91004ull),
                        "Save mat_cutout");
        }

        // 4d2. Additive MaterialGraph -> Warning G004 (MG_BINDLESS_SURFACE_TYPE)
        {
            MaterialGraphDocument doc = MaterialGraph::Create("AdditiveMat");
            doc.SurfaceType = "Additive";
            doc.DepthWrite = false;
            ok &= Check(SaveMaterialGraphWithID(tmp.Root / "assets/mat_additive.kiteasset", doc, 91008ull),
                        "Save mat_additive");
        }

        // 4e. Intentional Transparent MaterialGraph (no invalid nodes) -> ZERO G004 warnings
        {
            MaterialGraphDocument doc = MaterialGraph::Create("TransparentOkMat");
            doc.SurfaceType = "Transparent";
            doc.DepthWrite = false;
            ok &= Check(SaveMaterialGraphWithID(tmp.Root / "assets/mat_transparent_ok.kiteasset", doc, 91005ull),
                        "Save mat_transparent_ok");
        }

        // 4f. ParticleColor graph referenced ONLY by a ParticleEmitter -> ZERO G004 warnings
        {
            MaterialGraphDocument doc = MaterialGraph::Create("ParticleVFXOnlyMat");
            MaterialGraphNode pt;
            pt.ID = 2;
            pt.Type = "ParticleColor";
            pt.Outputs = {
                { "rgba", MaterialValueType::Float4, std::nullopt, {} },
                { "rgb", MaterialValueType::Float3, std::nullopt, {} },
                { "a", MaterialValueType::Float, std::nullopt, {} }
            };
            doc.Nodes.push_back(std::move(pt));
            doc.Connections.push_back({ { 2, "rgb" }, { 1, "BaseColor" }, {} });
            ok &= Check(SaveMaterialGraphWithID(tmp.Root / "assets/mat_vfx_only.kiteasset", doc, 91006ull),
                        "Save mat_vfx_only");

            ParticleEffectDefinition vfx{};
            vfx.Name = "SparksVFXOnly";
            EmitterDefinition em{};
            em.Id = "sparks";
            em.Name = "Sparks";
            em.Resources.MaterialPath = "mat_vfx_only.kiteasset";
            em.Resources.UseTexture = false;
            em.MaterialAssetUUID = 91006ull;
            vfx.Emitters.push_back(std::move(em));
            uint64_t vfxID = 91007ull;
            ok &= Check(VFXAssetCodec::SaveToFile((tmp.Root / "assets/sparks.kiteasset").string(), vfx, &vfxID),
                        "Save sparks.kiteasset");
        }

        {
            std::ostringstream scene;
            scene << "Scene: G004Scene\nEntities:\n"
                  << "  - Entity: 1\n    MeshInstance3D:\n      AssetPath: \"octa.kiteasset\"\n"
                  << "    MaterialComponent:\n      AssetPath: \"mat_subsurface.kiteasset\"\n"
                  << "  - Entity: 2\n    MaterialComponent:\n      AssetPath: \"mat_duallobe.kiteasset\"\n"
                  << "  - Entity: 3\n    MaterialComponent:\n      AssetPath: \"mat_particle_mesh.kiteasset\"\n"
                  << "  - Entity: 4\n    MaterialComponent:\n      AssetPath: \"mat_cutout.kiteasset\"\n"
                  << "  - Entity: 5\n    MaterialComponent:\n      AssetPath: \"mat_transparent_ok.kiteasset\"\n"
                  << "  - Entity: 6\n    VFXComponent:\n      BindingMode: Reference\n      EffectRef: sparks.kiteasset\n"
                  << "  - Entity: 7\n    MaterialComponent:\n      AssetPath: \"mat_additive.kiteasset\"\n";
            std::string err;
            ok &= Check(FileSystem::WriteTextFileAtomically(tmp.Root / "assets/Start.kitescene", scene.str(), &err),
                        "Write G004 scene");
        }

        const AssetLintReport report = AssetLinter::LintProject(projPath);
        ok &= Check(report.Passed() && report.ErrorCount == 0,
                    "G004 cases should emit warnings (0 errors):\n" + report.FormatText());

        auto hasG004For = [&](std::string_view file, std::string_view reasonCode) {
            for (const auto& d : report.Diagnostics) {
                if (d.Severity == CookGraphDiagnosticSeverity::Warning &&
                    d.Code == "G004" &&
                    d.SourcePath.find(file) != std::string::npos &&
                    d.Message.find(reasonCode) != std::string::npos) {
                    return true;
                }
            }
            return false;
        };
        auto hasAnyG004For = [&](std::string_view file) {
            for (const auto& d : report.Diagnostics) {
                if (d.Code == "G004" && d.SourcePath.find(file) != std::string::npos) return true;
            }
            return false;
        };

        ok &= Check(hasG004For("mat_subsurface.kiteasset", "MG_VIS_SUBSURFACE"),
                    "Subsurface MaterialGraph must emit G004 (MG_VIS_SUBSURFACE)");
        ok &= Check(hasG004For("mat_duallobe.kiteasset", "MG_VIS_DUAL_LOBE"),
                    "Dual-lobe MaterialGraph must emit G004 (MG_VIS_DUAL_LOBE)");
        ok &= Check(hasG004For("mat_particle_mesh.kiteasset", "MG_BINDLESS_PARTICLE_NODE"),
                    "ParticleColor on mesh MaterialGraph must emit G004 (MG_BINDLESS_PARTICLE_NODE)");
        ok &= Check(!hasAnyG004For("mat_cutout.kiteasset"),
                    "Cutout MaterialGraph is VisBuffer-eligible in M36-C1.2 and must NOT emit G004");
        ok &= Check(hasG004For("mat_additive.kiteasset", "MG_BINDLESS_SURFACE_TYPE"),
                    "Additive MaterialGraph must emit G004 (MG_BINDLESS_SURFACE_TYPE)");
        ok &= Check(!hasAnyG004For("mat_transparent_ok.kiteasset"),
                    "Transparent MaterialGraph without unsupported nodes must NOT emit G004");
        ok &= Check(!hasAnyG004For("mat_vfx_only.kiteasset"),
                    "MaterialGraph referenced exclusively by VFXComponent/ParticleEmitter must NOT emit G004");

        const std::string json = report.FormatJsonV1();
        ok &= Check(json.find("\"code\":\"G004\"") != std::string::npos,
                    "FormatJsonV1 must serialize G004 diagnostics");

        AssetLintOptions strictOpts{};
        strictOpts.WarningsAsErrors = true;
        std::string preflightErr;
        ok &= Check(!AssetLinter::RunExportPreflight(projPath, strictOpts, preflightErr),
                    "RunExportPreflight with WarningsAsErrors=true must fail on G004 warnings");
        ok &= Check(preflightErr.find("G004") != std::string::npos,
                    "Preflight error summary must include G004");

        return ok;
    }

    bool WriteProceduralSkeletalAssetPair(const std::filesystem::path& assetsDir,
                                          const std::string& baseName,
                                          uint32_t ringsY,
                                          uint32_t sectors,
                                          bool withSCLU,
                                          uint64_t skeletonIdSeed) {
        SkeletonDefinition skelDef{};
        skelDef.Id = "skel_" + std::to_string(skeletonIdSeed);
        skelDef.Name = baseName + "_Skel";
        Bone root{};
        root.ID = 0;
        root.Name = "Root";
        root.ParentID = -1;
        root.InverseBindMatrix = glm::mat4(1.0f);
        Bone child{};
        child.ID = 1;
        child.Name = "Upper";
        child.ParentID = 0;
        child.InverseBindMatrix = glm::mat4(1.0f);
        skelDef.Bones = { root, child };
        skelDef.CompatibilitySignature = SkeletonDefinition::ComputeSignature(skelDef.Bones);
        std::string ioErr;
        if (!AnimationAssetCodec::SaveSkeleton((assetsDir / (baseName + "_skel.kiteasset")).string(), skelDef, &ioErr)) {
            return false;
        }

        auto skel = std::make_shared<Skeleton>(skelDef.Name);
        skel->AddBone(root);
        skel->AddBone(child);

        SkeletalMeshData meshData{};
        meshData.Name = baseName;
        meshData.SkeletonRef = skel;
        const float height = 2.0f;
        const float radius = 0.25f;
        for (uint32_t iy = 0u; iy <= ringsY; ++iy) {
            const float ty = static_cast<float>(iy) / static_cast<float>(ringsY);
            const float y = ty * height;
            const float w1 = glm::clamp((ty - 0.35f) / 0.30f, 0.0f, 1.0f);
            const float w0 = 1.0f - w1;
            for (uint32_t is = 0u; is <= sectors; ++is) {
                const float ts = static_cast<float>(is) / static_cast<float>(sectors);
                const float ang = ts * 6.28318530718f;
                const float nx = std::cos(ang);
                const float nz = std::sin(ang);
                SkeletalVertex v{};
                v.Position = glm::vec3(nx * radius, y, nz * radius);
                v.SetNormal(glm::vec3(nx, 0.0f, nz));
                v.SetTangent(glm::vec4(-nz, 0.0f, nx, 1.0f));
                v.SetTexCoord(glm::vec2(ts, ty));
                v.SetColor(glm::vec4(1.0f));
                v.SetJointIndices(glm::uvec4(0u, (w1 > 0.0f) ? 1u : 0u, 0u, 0u));
                v.SetJointWeights(glm::vec4(w0, w1, 0.0f, 0.0f));
                meshData.Vertices.push_back(v);
            }
        }
        const uint32_t stride = sectors + 1u;
        for (uint32_t iy = 0u; iy < ringsY; ++iy) {
            for (uint32_t is = 0u; is < sectors; ++is) {
                const uint32_t a = iy * stride + is;
                const uint32_t b = a + 1u;
                const uint32_t c = (iy + 1u) * stride + is;
                const uint32_t d = c + 1u;
                meshData.Indices.insert(meshData.Indices.end(), { a, c, b, b, c, d });
            }
        }
        SkeletalSubmesh sm{};
        sm.FirstIndex = 0u;
        sm.IndexCount = static_cast<uint32_t>(meshData.Indices.size());
        sm.MaterialSlot = 0u;
        meshData.Submeshes.push_back(sm);
        meshData.MaterialSlots.push_back({ "body", "Body", "" });
        meshData.BoundsMin = { -radius, 0.0f, -radius };
        meshData.BoundsMax = { radius, height, radius };

        const SHA256Digest prodKey = SHA256Hasher::ComputeString(baseName + "_geom");
        const std::filesystem::path skelGeomPath = assetsDir / (baseName + ".skelgeom");
        SkeletalMeshLODProfile lodProf{};
        if (!AnimationAssetCodec::BakeSkeletalMeshGeometryWithLODs(
                skelGeomPath.string(),
                meshData,
                skelDef.CompatibilitySignature,
                prodKey,
                lodProf,
                false,
                &ioErr,
                nullptr,
                withSCLU,
                nullptr)) {
            return false;
        }

        SkeletalMeshDefinition meshDef{};
        meshDef.Id = "mesh_" + std::to_string(skeletonIdSeed + 100ull);
        meshDef.Name = baseName;
        meshDef.SkeletonRef = baseName + "_skel.kiteasset";
        meshDef.GeometryRef = baseName + ".skelgeom";
        meshDef.MaterialSlots = meshData.MaterialSlots;
        return AnimationAssetCodec::SaveSkeletalMesh((assetsDir / (baseName + ".kiteasset")).string(), meshDef, &ioErr);
    }

    bool TestG005AndG006VSMAndSkeletalNaniteLint() {
        bool ok = true;
        ScopedTempDir tmp("G005_G006");
        const std::filesystem::path projPath = tmp.Root / "LintFixture.kiteproj";
        const std::filesystem::path scenePath = tmp.Root / "assets/Start.kitescene";

        ok &= Check(AssetSerializer::SaveToKiteText(tmp.Root / "assets/floor.kiteasset", MakeClosedOctahedronMesh("Floor")),
                    "Save floor.kiteasset for G005/G006 test");
        ok &= Check(WriteProceduralSkeletalAssetPair(tmp.Root / "assets", "rig_sclu", 16u, 12u, true, 71001ull),
                    "Bake rig_sclu with SCLU section");
        ok &= Check(WriteProceduralSkeletalAssetPair(tmp.Root / "assets", "rig_nosclu", 16u, 12u, false, 72001ull),
                    "Bake rig_nosclu without SCLU section");
        ok &= Check(WriteProceduralSkeletalAssetPair(tmp.Root / "assets", "rig_heavy", 80u, 80u, true, 73001ull),
                    "Bake heavy rig_heavy with SCLU section");

        auto writeSkeletalScene = [&](const std::vector<std::pair<std::string, bool>>& rigs) {
            std::ostringstream oss;
            oss << "Scene: LintScene\nEntities:\n"
                << "  - Entity: 100\n"
                << "    TagComponent:\n      Tag: Floor\n"
                << "    MeshInstance3D:\n      AssetPath: \"floor.kiteasset\"\n";
            uint64_t nextID = 200ull;
            for (size_t i = 0; i < rigs.size(); ++i) {
                oss << "  - Entity: " << (nextID++) << "\n"
                    << "    TagComponent:\n      Tag: Rig_" << i << "\n"
                    << "    SkeletalMeshComponent:\n"
                    << "      AssetPath: \"" << rigs[i].first << "\"\n"
                    << "      EnableNaniteDeformation: " << (rigs[i].second ? "true" : "false") << "\n";
            }
            std::string err;
            return FileSystem::WriteTextFileAtomically(scenePath, oss.str(), &err);
        };

        auto writeProjectWithM29Budgets = [&](u32 vsmBudgetMB, u32 skelArenaBudgetMB) {
            auto project = std::make_shared<Project>();
            auto& cfg = project->GetConfig();
            cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
            cfg.Name = "LintFixtureM29";
            cfg.StartScene = "Start.kitescene";
            cfg.AssetDirectory = "assets";
            cfg.DefaultCookProfile = "Development";
            cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
            for (auto& prof : cfg.CookProfiles) {
                prof.VSMPhysicalPoolBudgetMB = vsmBudgetMB;
                prof.SkeletalDeformedArenaBudgetMB = skelArenaBudgetMB;
            }
            ProjectSerializer serializer(project);
            return serializer.Serialize(projPath);
        };

        auto hasDiag = [](const AssetLintReport& r, CookGraphDiagnosticSeverity sev, const char* code) {
            for (const auto& d : r.Diagnostics) {
                if (d.Severity == sev && d.Code == code) return true;
            }
            return false;
        };

        // 1. Clean baseline: opt-in with SCLU + non-opt-in without SCLU, default 64 MB VSM & 32 MB Arena
        ok &= Check(writeSkeletalScene({ { "rig_sclu.kiteasset", true }, { "rig_nosclu.kiteasset", false } }),
                    "Write clean M29 baseline scene");
        ok &= Check(writeProjectWithM29Budgets(64u, 32u), "Write clean M29 project");
        {
            const AssetLintReport rep = AssetLinter::LintProject(projPath);
            ok &= Check(rep.Passed(), "Clean M29 baseline must pass AssetLinter");
            ok &= Check(!hasDiag(rep, CookGraphDiagnosticSeverity::Error, "G005") &&
                        !hasDiag(rep, CookGraphDiagnosticSeverity::Warning, "G005"),
                        "Default 64 MB VSM budget must emit 0 G005 diagnostics");
            ok &= Check(!hasDiag(rep, CookGraphDiagnosticSeverity::Error, "G006") &&
                        !hasDiag(rep, CookGraphDiagnosticSeverity::Warning, "G006"),
                        "Valid SCLU opt-in + non-opt-in space6 rig within 32 MB must emit 0 G006 diagnostics");
        }

        // 2. G005 out-of-range errors & under-provisioned warning
        ok &= Check(writeProjectWithM29Budgets(8u, 32u), "Write low out-of-range VSM budget");
        ok &= Check(hasDiag(AssetLinter::LintProject(projPath), CookGraphDiagnosticSeverity::Error, "G005"),
                    "VSMPhysicalPoolBudgetMB=8 must emit Error G005");
        ok &= Check(writeProjectWithM29Budgets(512u, 32u), "Write high out-of-range VSM budget");
        ok &= Check(hasDiag(AssetLinter::LintProject(projPath), CookGraphDiagnosticSeverity::Error, "G005"),
                    "VSMPhysicalPoolBudgetMB=512 must emit Error G005");
        ok &= Check(writeProjectWithM29Budgets(32u, 32u), "Write under-provisioned VSM budget");
        {
            const AssetLintReport rep = AssetLinter::LintProject(projPath);
            ok &= Check(rep.Passed() && hasDiag(rep, CookGraphDiagnosticSeverity::Warning, "G005"),
                        "VSMPhysicalPoolBudgetMB=32 must emit Warning G005");
        }

        // 3. G006 out-of-range errors
        ok &= Check(writeProjectWithM29Budgets(64u, 4u), "Write low out-of-range Skeletal arena budget");
        ok &= Check(hasDiag(AssetLinter::LintProject(projPath), CookGraphDiagnosticSeverity::Error, "G006"),
                    "SkeletalDeformedArenaBudgetMB=4 must emit Error G006");
        ok &= Check(writeProjectWithM29Budgets(64u, 1024u), "Write high out-of-range Skeletal arena budget");
        ok &= Check(hasDiag(AssetLinter::LintProject(projPath), CookGraphDiagnosticSeverity::Error, "G006"),
                    "SkeletalDeformedArenaBudgetMB=1024 must emit Error G006");

        // 4. G006 warning when opt-in rig lacks SCLU section
        ok &= Check(writeProjectWithM29Budgets(64u, 32u), "Restore valid budgets for missing SCLU check");
        ok &= Check(writeSkeletalScene({ { "rig_nosclu.kiteasset", true } }),
                    "Write opt-in rig without SCLU scene");
        {
            const AssetLintReport rep = AssetLinter::LintProject(projPath);
            ok &= Check(hasDiag(rep, CookGraphDiagnosticSeverity::Warning, "G006"),
                        "Opt-in SkeletalMeshComponent missing SCLU must emit Warning G006");
        }

        // 5. G006 warning when opt-in 3-slot deformed footprint exceeds SkeletalDeformedArenaBudgetMB
        ok &= Check(writeProjectWithM29Budgets(64u, 8u), "Write 8 MB arena budget for over-budget test");
        std::vector<std::pair<std::string, bool>> heavyCrowd(8u, { "rig_heavy.kiteasset", true });
        ok &= Check(writeSkeletalScene(heavyCrowd), "Write 8x heavy opt-in crowd scene");
        {
            const AssetLintReport rep = AssetLinter::LintProject(projPath);
            ok &= Check(hasDiag(rep, CookGraphDiagnosticSeverity::Warning, "G006"),
                        "Opt-in skeletal crowd exceeding 3-slot arena budget must emit Warning G006");
        }

        return ok;
    }

    bool TestL005AndL006AtmosphereLint() {
        bool ok = true;
        ScopedTempDir tmp("L005_L006_Atmosphere");
        const std::filesystem::path projPath = tmp.Root / "atmo.kiteproj";
        const std::filesystem::path scenePath = tmp.Root / "assets/AtmoTest.kitescene";

        ok &= Check(AssetSerializer::SaveToKiteText(tmp.Root / "assets/floor.kiteasset", MakeClosedOctahedronMesh("Floor")),
                    "Save floor.kiteasset for L005/L006 test");

        auto writeProject = [&]() -> bool {
            auto project = std::make_shared<Project>();
            auto& cfg = project->GetConfig();
            cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
            cfg.Name = "AtmoLintTest";
            cfg.StartScene = "AtmoTest.kitescene";
            cfg.AssetDirectory = "assets";
            cfg.DefaultCookProfile = "Development";
            cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
            ProjectSerializer serializer(project);
            return serializer.Serialize(projPath);
        };
        auto writeScene = [&](const std::string& content) -> bool {
            std::string err;
            return FileSystem::WriteTextFileAtomically(scenePath, content, &err);
        };
        auto hasDiag = [](const AssetLintReport& r, CookGraphDiagnosticSeverity sev, const char* code) {
            for (const auto& d : r.Diagnostics) {
                if (d.Severity == sev && d.Code == code) return true;
            }
            return false;
        };

        ok &= Check(writeProject(), "Write M46 lint test project");

        // 1. Clean PhysicalAtmosphere + AtmosphereSunLight=true scene passes L005/L006
        ok &= Check(writeScene(
            "Scene: AtmoClean\nEntities:\n"
            "  - Entity: 1\n    TagComponent:\n      Tag: Floor\n    MeshInstance3D:\n      AssetPath: \"floor.kiteasset\"\n"
            "  - Entity: 2\n    TagComponent:\n      Tag: Sky\n    SkyboxComponent:\n"
            "      Enabled: true\n      SkyboxType: 2\n      SyncWithSun: true\n"
            "      PlanetRadiusKm: 6360.0\n      AtmosphereHeightKm: 60.0\n"
            "      AerialPerspectiveDistanceKm: 32.0\n      AerialPerspectiveStartDistanceKm: 0.5\n"
            "  - Entity: 3\n    TagComponent:\n      Tag: Sun\n    DirectionalLightComponent:\n"
            "      AtmosphereSunLight: true\n      UseTemperature: true\n      TemperatureK: 5800.0\n"
            "      SourceAngleDeg: 0.53\n      Intensity: 1.0\n"), "Write clean atmosphere scene");
        {
            AssetLintOptions shipOpts;
            shipOpts.ProfileName = "Shipping";
            const AssetLintReport rep = AssetLinter::LintProject(projPath, shipOpts);
            ok &= Check(!hasDiag(rep, CookGraphDiagnosticSeverity::Error, "L005") &&
                        !hasDiag(rep, CookGraphDiagnosticSeverity::Warning, "L006"),
                        "Valid PhysicalAtmosphere + Sun scene must emit 0 L005/L006 diagnostics");
        }

        // 2. Invalid PlanetRadiusKm and StartDistance >= Distance emit L005 Error
        ok &= Check(writeScene(
            "Scene: AtmoBad\nEntities:\n"
            "  - Entity: 1\n    TagComponent:\n      Tag: BadSky\n    SkyboxComponent:\n"
            "      Enabled: true\n      SkyboxType: 2\n"
            "      PlanetRadiusKm: 12.0\n      AerialPerspectiveDistanceKm: 10.0\n      AerialPerspectiveStartDistanceKm: 15.0\n"
            "      MieAbsorptionCoeff: [ -0.01 , 0.001 , 0.001 ]\n"), "Write invalid atmosphere bounds scene");
        {
            const AssetLintReport rep = AssetLinter::LintProject(projPath);
            ok &= Check(!rep.Passed() && hasDiag(rep, CookGraphDiagnosticSeverity::Error, "L005"),
                        "Out-of-range atmosphere parameters must emit Error L005");
        }

        // 3. Shipping PhysicalAtmosphere (SyncWithSun=true) lacking AtmosphereSunLight emits L006 Warning
        ok &= Check(writeScene(
            "Scene: AtmoNoSunShip\nEntities:\n"
            "  - Entity: 1\n    TagComponent:\n      Tag: SkyNoSun\n    SkyboxComponent:\n"
            "      Enabled: true\n      SkyboxType: 2\n      SyncWithSun: true\n"), "Write Shipping Sky without Sun");
        {
            AssetLintOptions shipOpts;
            shipOpts.ProfileName = "Shipping";
            const AssetLintReport rep = AssetLinter::LintProject(projPath, shipOpts);
            ok &= Check(hasDiag(rep, CookGraphDiagnosticSeverity::Warning, "L006"),
                        "Shipping PhysicalAtmosphere missing AtmosphereSunLight must emit Warning L006");
        }
        return ok;
    }

    bool TestUnifiedKiteAssetMeshAndSamples() {
        bool ok = true;

        // 1. AssetDSL::PeekAssetKind on Mesh { ... } and AssetType: ModelPackage -> AssetKind::Mesh
        ok &= Check(AssetDSL::PeekAssetKind("Mesh {\n  name: \"Inline\"\n}\n") == AssetKind::Mesh,
                    "AssetDSL::PeekAssetKind must map 'Mesh { ... }' to AssetKind::Mesh");
        ok &= Check(AssetDSL::PeekAssetKind("AssetType: ModelPackage\nVersion: 1\n") == AssetKind::Mesh,
                    "AssetDSL::PeekAssetKind must map 'AssetType: ModelPackage' to AssetKind::Mesh");

        // 2. SaveToKiteText -> CompileAssetDirectory -> LoadFromKiteText / LoadMesh / CookProject / LintProject on .kiteasset
        {
            ScopedTempDir tmp("UnifiedKiteAssetMesh");
            const std::filesystem::path projPath = tmp.Root / "Unified.kiteproj";
            ok &= Check(WriteProjectFile(projPath, false, 256u), "Unified.kiteproj write");

            const KiteMeshSource src = MakeClosedOctahedronMesh("UnifiedOcta");
            const std::filesystem::path meshPath = tmp.Root / "assets/unified_octa.kiteasset";
            ok &= Check(AssetSerializer::SaveToKiteText(meshPath, src),
                        "Save unified_octa.kiteasset");
            ok &= Check(GetAssetTypeFromPath(meshPath) == AssetType::Mesh,
                        "GetAssetTypeFromPath(.kiteasset mesh) must return AssetType::Mesh");

            // Remove .cache and verify CompileAssetDirectory compiles .kiteasset -> .cache/*.kitebin
            std::error_code ec;
            std::filesystem::remove_all(tmp.Root / "assets/.cache", ec);
            const auto compileRes = AssetSerializer::CompileAssetDirectory(tmp.Root / "assets", true);
            ok &= Check(compileRes.RecompiledCount >= 1u &&
                        compileRes.FailedCount == 0u &&
                        std::filesystem::exists(tmp.Root / "assets/.cache/unified_octa.kitebin"),
                        "CompileAssetDirectory must compile .kiteasset AssetKind::Mesh to .cache/*.kitebin");

            // Verify LoadFromKiteText (no cache bypass) & LoadMesh preserve geometry
            std::filesystem::remove_all(tmp.Root / "assets/.cache", ec);
            KiteMeshSource textLoaded;
            ok &= Check(AssetSerializer::LoadFromKiteText(meshPath, textLoaded) &&
                        textLoaded.Vertices.size() == src.Vertices.size() &&
                        textLoaded.Indices.size() == src.Indices.size(),
                        "LoadFromKiteText on .kiteasset must preserve vertices and indices");

            const KiteLoadedMesh loaded = AssetSerializer::LoadMesh(meshPath);
            ok &= Check(loaded.Success &&
                        loaded.SourceData.Vertices.size() == src.Vertices.size() &&
                        loaded.SourceData.Indices.size() == src.Indices.size(),
                        "LoadMesh on .kiteasset must succeed");

            ok &= Check(WriteSimpleScene(tmp.Root / "assets/Start.kitescene", { "unified_octa.kiteasset" }),
                        "Write unified Start.kitescene");
            const AssetLintReport cleanRep = AssetLinter::LintProject(projPath);
            ok &= Check(cleanRep.Passed(),
                        "Valid .kiteasset mesh must pass AssetLinter cleanly:\n" + cleanRep.FormatText());

            CookSettings cs{};
            cs.ProjectPath = projPath;
            cs.AssetDirectory = tmp.Root / "assets";
            cs.OutputDirectory = tmp.Root / "export";
            cs.BakeMeshesToBinary = true;
            cs.CopyExecutables = false;
            cs.IncludeShaders = false;
            cs.PrewarmShaders = false;
            cs.CookPhysicsShapes = false;
            cs.CookNavMeshes = false;
            cs.CookTextures = false;
            cs.EnableDerivedCache = false;
            cs.RunAssetLintPreflight = true;
            cs.VerifyStagedPackageIntegrity = true;
            cs.VerifyStagedRuntimeContent = false;
            cs.ValidatePluginDocument = [](const std::filesystem::path&, std::string&) { return true; };

            const CookResult cookRes = ProjectCooker::CookProject(cs);
            ok &= Check(cookRes.Success && cookRes.VerifiedPackageIntegrity,
                        "ProjectCooker::CookProject must cook .kiteasset mesh cleanly: " + cookRes.ErrorMessage);
            if (cookRes.Success) {
                Package pkg;
                std::string pkgErr;
                ok &= Check(pkg.Open(cookRes.PackagePath, &pkgErr), "Open cooked KTPK for .kiteasset test: " + pkgErr);
                if (pkg.IsOpen()) {
                    bool foundKiteAsset = false;
                    bool foundKiteBin = false;
                    for (const auto& [entryPath, entryInfo] : pkg.GetEntries()) {
                        (void)entryInfo;
                        if (entryPath.find("unified_octa.kiteasset") != std::string::npos) foundKiteAsset = true;
                        if (entryPath.find("unified_octa.kitebin") != std::string::npos) foundKiteBin = true;
                    }
                    ok &= Check(foundKiteAsset && foundKiteBin,
                                "Cooked KTPK must contain unified_octa.kiteasset and baked unified_octa.kitebin");
                    pkg.Close();
                }
            }
        }

        // 3. Lint diagnostics G001 / G002 also trigger on .kiteasset meshes
        {
            ScopedTempDir tmp("UnifiedKiteAssetLint");
            const std::filesystem::path projPath = tmp.Root / "Project.kiteproj";
            ok &= Check(WriteProjectFile(projPath, false, 256u), "UnifiedLint project write");

            KiteMeshSource badMesh = MakeClosedOctahedronMesh("BadUnified");
            badMesh.Indices.push_back(0u);
            badMesh.Indices.push_back(2u);
            badMesh.Indices.push_back(3u); // non-manifold edge
            ok &= Check(AssetSerializer::SaveToKiteText(tmp.Root / "assets/bad_unified.kiteasset", badMesh),
                        "Save bad_unified.kiteasset");
            ok &= Check(AssetSerializer::SaveToKiteText(tmp.Root / "assets/big_unified.kiteasset",
                                                        MakeDenseGridMesh(20u, "BigUnified")),
                        "Save big_unified.kiteasset");
            ok &= Check(WriteSimpleScene(tmp.Root / "assets/Start.kitescene",
                                         { "bad_unified.kiteasset", "big_unified.kiteasset" }),
                        "Write lint scene for .kiteasset");

            AssetLintOptions opts{};
            opts.NaniteStreamingWarningTriangleThreshold = 500u;
            const AssetLintReport report = AssetLinter::LintProject(projPath, opts);
            ok &= Check(!report.Passed() &&
                        HasDiag(report, CookGraphDiagnosticSeverity::Error, "G001") &&
                        HasDiag(report, CookGraphDiagnosticSeverity::Warning, "G002", "VPAG"),
                        ".kiteasset meshes must trigger G001/G002 lint diagnostics:\n" + report.FormatText());
        }

        // 4. Migrated Samples/ meshes exist as .kiteasset and load cleanly
#ifdef KITE_SOURCE_DIR
        {
            const std::filesystem::path srcRoot(KITE_SOURCE_DIR);
            const std::filesystem::path rockNew = srcRoot / "Samples/Sandbox/Content/models/Granite_Rock_pjEr1_High.kiteasset";
            const std::filesystem::path rockOld = srcRoot / "Samples/Sandbox/Content/models/Granite_Rock_pjEr1_High.kite";
            const std::filesystem::path shardNew = srcRoot / "Samples/VFXDemo/assets/meshes/debris_shard.kiteasset";
            const std::filesystem::path shardOld = srcRoot / "Samples/VFXDemo/assets/meshes/debris_shard.kitemesh";

            ok &= Check(std::filesystem::exists(rockNew) && !std::filesystem::exists(rockOld),
                        "Granite_Rock sample must exist only as .kiteasset");
            ok &= Check(AssetDSL::PeekAssetKindFromFile(rockNew) == AssetKind::Mesh,
                        "Granite_Rock .kiteasset must peek as AssetKind::Mesh");
            const KiteLoadedMesh rockLoaded = AssetSerializer::LoadMesh(rockNew);
            ok &= Check(rockLoaded.Success && !rockLoaded.SourceData.Vertices.empty() && !rockLoaded.SourceData.Indices.empty(),
                        "Granite_Rock .kiteasset must load via LoadMesh");

            ok &= Check(std::filesystem::exists(shardNew) && !std::filesystem::exists(shardOld),
                        "debris_shard sample must exist only as .kiteasset");
            ok &= Check(AssetDSL::PeekAssetKindFromFile(shardNew) == AssetKind::Mesh,
                        "debris_shard .kiteasset must peek as AssetKind::Mesh");
            const KiteLoadedMesh shardLoaded = AssetSerializer::LoadMesh(shardNew);
            ok &= Check(shardLoaded.Success && !shardLoaded.SourceData.Vertices.empty() && !shardLoaded.SourceData.Indices.empty(),
                        "debris_shard .kiteasset must load via LoadMesh");
        }
#endif

        return ok;
    }

    bool WriteValid4x4TGA(const std::filesystem::path& path, uint8_t r = 200u, uint8_t g = 180u, uint8_t b = 160u) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        uint8_t header[18] = {
            0, 0, 2, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 4, 0, 4, 0,
            24, 0
        };
        ofs.write(reinterpret_cast<const char*>(header), sizeof(header));
        for (int i = 0; i < 16; ++i) {
            const uint8_t bgr[3] = { b, g, r };
            ofs.write(reinterpret_cast<const char*>(bgr), 3);
        }
        return ofs.good();
    }

    bool WriteClosedOctahedronOBJ(const std::filesystem::path& path) {
        std::string err;
        const std::string obj =
            "# Manifold Octahedron\n"
            "v  1.0  0.0  0.0\n"
            "v -1.0  0.0  0.0\n"
            "v  0.0  1.0  0.0\n"
            "v  0.0 -1.0  0.0\n"
            "v  0.0  0.0  1.0\n"
            "v  0.0  0.0 -1.0\n"
            "vt 0.0 0.0\n"
            "vt 1.0 0.0\n"
            "vt 0.5 1.0\n"
            "f 1/1 3/2 5/3\n"
            "f 5/1 3/2 2/3\n"
            "f 2/1 3/2 6/3\n"
            "f 6/1 3/2 1/3\n"
            "f 5/1 4/2 1/3\n"
            "f 2/1 4/2 5/3\n"
            "f 6/1 4/2 2/3\n"
            "f 1/1 4/2 6/3\n";
        return FileSystem::WriteTextFileAtomically(path, obj, &err);
    }

    bool TestAssetImporterWorkflow() {
        bool ok = true;
        ScopedTempDir tmp("AssetImporterWorkflow");
        const std::filesystem::path projPath = tmp.Root / "ImporterFixture.kiteproj";
        ok &= Check(WriteProjectFile(projPath, false, 256u), "ImporterFixture project write");

        const std::filesystem::path scenePath = tmp.Root / "assets/Start.kitescene";
        {
            std::string ioErr;
            const std::string initialScene =
                "Scene: Start\nEntities:\n"
                "  - Entity: 1001\n"
                "    TagComponent:\n"
                "      Tag: ExistingNode\n"
                "    TransformComponent:\n"
                "      Translation: [ 0 , 0 , 0 ]\n"
                "      Rotation: [ 1 , 0 , 0 , 0 ]\n"
                "      Scale: [ 1 , 1 , 1 ]\n"
                "    StubExtensionComponent:\n"
                "      CustomField: preserved\n";
            ok &= Check(FileSystem::WriteTextFileAtomically(scenePath, initialScene, &ioErr),
                        "Write Start.kitescene with passive extension");
        }

        const std::filesystem::path extPack = tmp.Root / "ExternalPack";
        const std::filesystem::path modelDir = extPack / "fbx/high/extracted";
        ok &= Check(WriteClosedOctahedronOBJ(modelDir / "Boulder_High.obj"), "Write test OBJ");
        ok &= Check(WriteValid4x4TGA(modelDir / "Boulder_2K_BaseColor.tga", 180, 170, 150), "Write BaseColor TGA");
        ok &= Check(WriteValid4x4TGA(modelDir / "Boulder_2K_Normal.tga", 128, 128, 255), "Write Normal TGA");
        ok &= Check(WriteValid4x4TGA(modelDir / "Boulder_2K_Roughness.tga", 200, 200, 200), "Write Roughness TGA");
        ok &= Check(WriteValid4x4TGA(modelDir / "Boulder_2K_AO.tga", 255, 255, 255), "Write AO TGA");
        ok &= Check(WriteValid4x4TGA(modelDir / "Boulder_2K_Cavity.tga", 128, 128, 128), "Write ignored Cavity TGA");
        ok &= Check(WriteValid4x4TGA(extPack / "thumbnail.tga", 10, 20, 30), "Write ignored thumbnail TGA");

        // 1. Dry-run discovers model + 4 PBR slots without writing anything to Content/
        {
            AssetImportRequest dryReq{};
            dryReq.ProjectPath = projPath;
            dryReq.SourcePath = extPack;
            dryReq.AssetName = "TestBoulder";
            dryReq.CreatePrefab = true;
            dryReq.ScenePath = "Start.kitescene";
            dryReq.DryRun = true;
            const AssetImportResult dryRes = AssetImporter::Import(dryReq);
            ok &= Check(dryRes.Success && dryRes.DryRun &&
                        dryRes.Textures.size() == 4u &&
                        dryRes.IgnoredTextures.size() == 2u &&
                        dryRes.MeshVfsReference == "models/TestBoulder.kiteasset" &&
                        dryRes.PrefabVfsReference == "prefabs/TestBoulder.kiteasset",
                        "AssetImporter DryRun must plan 4 PBR slots and ignore Cavity/thumbnail: " + dryRes.ErrorMessage);
            ok &= Check(!std::filesystem::exists(dryRes.MeshDestinationPath) &&
                        !std::filesystem::exists(dryRes.PrefabDestinationPath),
                        "AssetImporter DryRun must not write files to disk");
            const std::string dryJson = dryRes.FormatJsonV1();
            ok &= Check(dryJson.find("\"schemaVersion\":1") != std::string::npos &&
                        dryJson.find("\"dryRun\":true") != std::string::npos &&
                        dryJson.find("\"status\":\"pass\"") != std::string::npos,
                        "AssetImportResult::FormatJsonV1 must emit valid dry-run metadata");
        }

        // 2. Full import: convert mesh -> .kiteasset, copy textures, author Prefab, place in Scene, run AssetLinter
        {
            AssetImportRequest req{};
            req.ProjectPath = projPath;
            req.SourcePath = extPack;
            req.AssetName = "TestBoulder";
            req.CreatePrefab = true;
            req.ScenePath = "Start.kitescene";
            req.EntityTag = "PlacedBoulder";
            req.Position = { 2.5f, 0.74f, -1.0f };
            req.RotationEulerDeg = { 0.0f, 90.0f, 0.0f };
            req.Scale = { 2.0f, 2.0f, 2.0f };
            const AssetImportResult res = AssetImporter::Import(req);

            ok &= Check(res.Success && !res.DryRun &&
                        std::filesystem::exists(res.MeshDestinationPath) &&
                        std::filesystem::exists(tmp.Root / "assets/models/.cache/TestBoulder.kitebin") &&
                        std::filesystem::exists(res.PrefabDestinationPath) &&
                        res.LintExecuted && res.LintPassed && res.LintErrorCount == 0u,
                        "AssetImporter real import must convert mesh, author prefab, place in scene, and pass lint: " + res.ErrorMessage);

            ok &= Check(AssetDSL::PeekAssetKindFromFile(res.MeshDestinationPath) == AssetKind::Mesh &&
                        AssetDSL::PeekAssetKindFromFile(res.PrefabDestinationPath) == AssetKind::Prefab,
                        "Imported mesh & prefab must both use .kiteasset with distinct AssetKind");
            ok &= Check(!std::filesystem::exists(tmp.Root / "assets/textures/TestBoulder/Boulder_2K_Cavity.tga") &&
                        !std::filesystem::exists(tmp.Root / "assets/textures/TestBoulder/thumbnail.tga"),
                        "Auxiliary Cavity & thumbnail textures must not be copied unless requested");

            const KiteLoadedMesh meshCheck = AssetSerializer::LoadMesh(res.MeshDestinationPath);
            ok &= Check(meshCheck.Success && meshCheck.SourceData.Vertices.size() >= 6u && !meshCheck.SourceData.Indices.empty(),
                        "Imported TestBoulder.kiteasset must load cleanly via LoadMesh");

            // Deserialize prefab to confirm shader-safe PBR multiplier defaults
            const auto prevDir = FileSystem::GetAssetDirectory();
            FileSystem::SetAssetDirectory(tmp.Root / "assets");
            {
                Scene prefabVerify;
                std::string pfErr;
                Entity pfEnt = PrefabSerializer::Deserialize(res.PrefabDestinationPath, &prefabVerify, nullptr, glm::vec3(0.0f), nullptr, &pfErr);
                ok &= Check(static_cast<bool>(pfEnt) &&
                            pfEnt.HasComponent<MeshInstance3D>() &&
                            pfEnt.HasComponent<MaterialComponent>(),
                            "Imported prefab must instantiate MeshInstance3D + MaterialComponent: " + pfErr);
                if (pfEnt && pfEnt.HasComponent<MeshInstance3D>() && pfEnt.HasComponent<MaterialComponent>()) {
                    const auto& mi = pfEnt.GetComponent<MeshInstance3D>();
                    const auto& mc = pfEnt.GetComponent<MaterialComponent>();
                    ok &= Check(mi.AssetPath == "models/TestBoulder.kiteasset" && mi.PatternMode == 0 &&
                                mc.UseAlbedoMap && mc.UseNormalMap && mc.UseRoughnessMap && mc.UseAOMap &&
                                std::abs(mc.Roughness - 1.0f) < 1e-4f && std::abs(mc.AOStrength - 1.0f) < 1e-4f,
                                "Imported prefab must wire PBR maps with Roughness=1.0 multiplier");
                }
            }

            // Re-run with --replace at new position and verify no duplicate entity + ExistingNode & PassiveSection preserved
            AssetImportRequest replaceReq = req;
            replaceReq.ReplaceExistingEntity = true;
            replaceReq.SkipExisting = true;
            replaceReq.Position = { 5.0f, 1.0f, -2.0f };
            const AssetImportResult repRes = AssetImporter::Import(replaceReq);
            ok &= Check(repRes.Success, "ReplaceExistingEntity import must succeed: " + repRes.ErrorMessage);

            Scene verifyScene;
            SceneSerializer verifySer(&verifyScene);
            ok &= Check(verifySer.Deserialize(scenePath), "Deserialize updated Start.kitescene");
            size_t boulderCount = 0;
            bool foundExisting = false;
            bool placedAtUpdatedPos = false;
            for (const auto id : verifyScene.GetRegistry().view<TagComponent>()) {
                Entity e{ id, &verifyScene };
                const std::string& tag = e.GetComponent<TagComponent>().Tag;
                if (tag == "ExistingNode") {
                    foundExisting = e.HasComponent<PassiveExtensionComponent>() &&
                                    !e.GetComponent<PassiveExtensionComponent>().Sections.empty();
                } else if (tag == "PlacedBoulder") {
                    ++boulderCount;
                    const auto& tr = e.GetComponent<TransformComponent>();
                    placedAtUpdatedPos = std::abs(tr.Translation.x - 5.0f) < 1e-3f &&
                                         std::abs(tr.Scale.x - 2.0f) < 1e-3f;
                }
            }
            ok &= Check(foundExisting && boulderCount == 1u && placedAtUpdatedPos,
                        "Scene update must preserve ExistingNode + PassiveExtensionComponent and replace PlacedBoulder cleanly");
            FileSystem::SetAssetDirectory(prevDir);
        }

        // 3. Packed ORM + Emissive + path-escape rejection
        {
            const std::filesystem::path ormPack = tmp.Root / "OrmPack";
            ok &= Check(WriteClosedOctahedronOBJ(ormPack / "TrimProp.obj"), "Write TrimProp.obj");
            ok &= Check(WriteValid4x4TGA(ormPack / "TrimProp_BaseColor.tga"), "Write TrimProp_BaseColor.tga");
            ok &= Check(WriteValid4x4TGA(ormPack / "TrimProp_ORM.tga"), "Write TrimProp_ORM.tga");
            ok &= Check(WriteValid4x4TGA(ormPack / "TrimProp_Emissive.tga"), "Write TrimProp_Emissive.tga");

            AssetImportRequest ormReq{};
            ormReq.ProjectPath = projPath;
            ormReq.SourcePath = ormPack;
            ormReq.CreatePrefab = true;
            ormReq.RunLint = false;
            const AssetImportResult ormRes = AssetImporter::Import(ormReq);
            ok &= Check(ormRes.Success && ormRes.Textures.size() == 3u,
                        "Packed ORM + Emissive import must succeed: " + ormRes.ErrorMessage);

            const auto prevDir = FileSystem::GetAssetDirectory();
            FileSystem::SetAssetDirectory(tmp.Root / "assets");
            Scene ormScene;
            Entity ormEnt = PrefabSerializer::Deserialize(ormRes.PrefabDestinationPath, &ormScene);
            ok &= Check(static_cast<bool>(ormEnt) && ormEnt.HasComponent<MaterialComponent>(),
                        "ORM prefab must deserialize cleanly");
            if (ormEnt && ormEnt.HasComponent<MaterialComponent>()) {
                const auto& mc = ormEnt.GetComponent<MaterialComponent>();
                ok &= Check(mc.TextureMode == TextureMode::PackedORM && mc.UseORMMap &&
                            mc.UseEmissiveMap &&
                            std::abs(mc.Roughness - 1.0f) < 1e-4f &&
                            std::abs(mc.Metallic - 1.0f) < 1e-4f &&
                            std::abs(mc.EmissionIntensity - 1.0f) < 1e-4f,
                            "PackedORM import must set Roughness=1, Metallic=1, EmissionIntensity=1");
            }
            FileSystem::SetAssetDirectory(prevDir);

            AssetImportRequest badEscape = ormReq;
            badEscape.MeshRelativePath = "../escape.kiteasset";
            const AssetImportResult badRes = AssetImporter::Import(badEscape);
            ok &= Check(!badRes.Success && badRes.ErrorMessage.find("escapes") != std::string::npos,
                        "AssetImporter must reject output path escaping AssetDirectory");
        }

        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool ok = true;
    ok &= TestCleanBaselineAndProjectRoundTrip();
    ok &= TestG001InvalidAndNonManifoldGeometry();
    ok &= TestG002OversizedUnstreamedMeshWarning();
    ok &= TestG003PagePoolBudgetDiagnostics();
    ok &= TestG004MaterialGraphVisBufferFallback();
    ok &= TestG005AndG006VSMAndSkeletalNaniteLint();
    ok &= TestL005AndL006AtmosphereLint();
    ok &= TestUnifiedKiteAssetMeshAndSamples();
    ok &= TestAssetImporterWorkflow();
    extern bool RunM47CookerAndLintTests();
    ok &= RunM47CookerAndLintTests();
    extern bool RunM48CookerAndLintTests();
    ok &= RunM48CookerAndLintTests();
    extern bool RunM49CookerAndLintTests();
    ok &= RunM49CookerAndLintTests();
    extern bool RunOpenWorldLintTests();
    ok &= RunOpenWorldLintTests();
    extern bool RunM51CookerAndLintTests();
    ok &= RunM51CookerAndLintTests();
    extern bool RunModularImporterTests();
    ok &= RunModularImporterTests();

    // A cache miss can leave a DXC worker alive until DLL teardown.
    // Keep the comparison explicit, including the selected order in the log.
    const bool defer = argc == 2 && std::string(argv[1]) == "--diagnose-deferred-dxc-exit";
    std::cout << "[CookerLint] DXC shutdown=" << (defer ? "deferred" : "explicit") << std::endl;
    if (!defer) {
        auto& compiler = Kite::RHI::RHIShaderCompiler::Get();
        if (compiler.IsInitialized()) compiler.Shutdown();
        ok &= !compiler.IsInitialized();
    }
    ok &= !Kite::ScriptHotReloadManager::Get().IsLoaded();
    Kite::Log::Shutdown();

    if (!ok) {
        std::cerr << "[FAIL] KiteCookerLintTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] All KiteCookerLintTests checks passed.\n";
    return 0;
}
