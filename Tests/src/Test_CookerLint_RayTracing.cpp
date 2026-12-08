#include <Kite/AssetLinter.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GeometryCooker.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/StaticRTFallbackProxy.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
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

    struct ScopedTempDirRT {
        std::filesystem::path Root;

        explicit ScopedTempDirRT(const std::string& tag) {
            std::error_code ec;
            Root = std::filesystem::temp_directory_path(ec) / ("KiteM47Lint_" + tag);
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root / "assets", ec);
        }

        ~ScopedTempDirRT() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    KiteMeshSource MakeDenseGrid(uint32_t gridN, const std::string& name) {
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
                const float wy = 0.25f * std::sin(wx) * std::cos(wz);
                const size_t idx = static_cast<size_t>(z) * stride + x;
                src.Vertices[idx] = { wx, wy, wz };
                src.Normals[idx] = { 0.0f, 1.0f, 0.0f };
                src.UVs[idx] = { u, v };
            }
        }
        src.Indices.reserve(static_cast<size_t>(gridN) * gridN * 6u);
        for (uint32_t z = 0u; z < gridN; ++z) {
            for (uint32_t x = 0u; x < gridN; ++x) {
                const uint32_t i0 = z * stride + x;
                const uint32_t i1 = i0 + 1u;
                const uint32_t i2 = (z + 1u) * stride + x;
                const uint32_t i3 = i2 + 1u;
                src.Indices.push_back(i0);
                src.Indices.push_back(i2);
                src.Indices.push_back(i1);
                src.Indices.push_back(i1);
                src.Indices.push_back(i2);
                src.Indices.push_back(i3);
            }
        }
        src.BoundingSize = { 10.0f, 1.0f, 10.0f };
        src.HalfExtent = { 5.0f, 0.5f, 5.0f };
        return src;
    }

    bool WriteRTScene(const std::filesystem::path& scenePath,
                      const std::string& meshRel,
                      const std::string& extraMeshFields = {}) {
        std::ostringstream oss;
        oss << "Scene: RTScene\nEntities:\n"
            << "  - Entity: 100\n"
            << "    TagComponent:\n      Tag: MeshEnt\n"
            << "    MeshInstance3D:\n"
            << "      AssetPath: \"" << meshRel << "\"\n"
            << extraMeshFields;
        std::string err;
        return FileSystem::WriteTextFileAtomically(scenePath, oss.str(), &err);
    }

    bool HasDiag(const AssetLintReport& r, CookGraphDiagnosticSeverity sev, const char* code) {
        for (const auto& d : r.Diagnostics) {
            if (d.Severity == sev && d.Code == code) return true;
        }
        return false;
    }

} // namespace

bool RunM47CookerAndLintTests() {
    bool ok = true;

    // 1. ShaderPrewarmer SM 6_6 + SPV_KHR_ray_query dual-backend audit & <= 64 DWORD check
    {
        const std::filesystem::path shaderDir = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";
        std::vector<M37ShaderAuditIssue> issues;
        const bool clean = ShaderPrewarmer::AuditM47RTShaders(shaderDir, issues, nullptr);
        for (const auto& iss : issues) {
            std::cerr << "[FAIL] AuditM47RTShaders issue: " << iss.Filename << ":" << iss.EntryPoint
                      << " [" << iss.ReasonCode << "] " << iss.Message << " (" << iss.RootSignatureDwords
                      << " DWORDs)\n";
        }
        ok &= Check(clean && issues.empty(),
                    "M47-D1.2: ShaderPrewarmer::AuditM47RTShaders must pass DXIL + SPIRV SM 6_6 <= 64 DWORDs");
    }

    // 2. AssetLinter R001 (missing RTPR warning under RT, stale/corrupt RTPR error, valid RTPR clean)
    {
        ScopedTempDirRT tmp("R001_RTPR");
        const std::filesystem::path projPath = tmp.Root / "rt_r001.kiteproj";

        auto writeProj = [&](bool enableRT) {
            auto proj = std::make_shared<Project>();
            auto& cfg = proj->GetConfig();
            cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
            cfg.Name = "LintFixtureRT";
            cfg.StartScene = "Start.kitescene";
            cfg.AssetDirectory = "assets";
            cfg.DefaultCookProfile = "Shipping";
            cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
            cfg.RenderSettings.EnableRayTracing = enableRT;
            cfg.RenderSettings.RTQualityPreset = static_cast<int>(enableRT ? RayTracingQualityPreset::High : RayTracingQualityPreset::Off);
            cfg.RenderSettings.EnableRTShadows = enableRT;
            cfg.RenderSettings.EnableRTReflections = enableRT;
            ProjectSerializer ser(proj);
            return ser.Serialize(projPath);
        };

        const KiteMeshSource gridA = MakeDenseGrid(24u, "DenseGridA"); // 1152 tris (>= 512)
        const KiteMeshSource gridB = MakeDenseGrid(20u, "DenseGridB"); // different geometry hash
        GeometryCookRequest cookReq{};
        cookReq.VPAGProfile.TargetPageBytes = 1024u;
        cookReq.VPAGProfile.MaxPageBytes = 8192u;
        cookReq.VPAGProfile.AllowSmallTestPageBudget = true;

        std::vector<uint8_t> noRtprBytes;
        std::string cookErr;
        ok &= Check(GeometryCooker::CookStaticMeshBinary(
                        gridA, SHA256Digest{}, cookReq, true, noRtprBytes, cookErr, nullptr,
                        false, nullptr, false, nullptr, true, nullptr),
                    "Cook dense mesh without RTPR: " + cookErr);
        std::string ioErr;
        ok &= Check(FileSystem::WriteBinaryFileAtomically(tmp.Root / "assets/dense_no_rtpr.kitemesh",
                                                          noRtprBytes.data(), noRtprBytes.size(), &ioErr),
                    "Write dense_no_rtpr.kitemesh");
        ok &= Check(writeProj(true), "Write RT-enabled project");
        ok &= Check(WriteRTScene(tmp.Root / "assets/Start.kitescene", "dense_no_rtpr.kitemesh"), "Write R001 scene");

        AssetLintOptions opts{};
        opts.ProfileName = "Shipping";
        opts.ValidateM37ShaderPrewarm = false;
        {
            const AssetLintReport rep = AssetLinter::LintProject(projPath, opts);
            ok &= Check(HasDiag(rep, CookGraphDiagnosticSeverity::Warning, "R001"),
                        "M47-D1.2: High-density mesh lacking RTPR under EnableRayTracing=true must emit Warning R001");
        }

        // Now cook gridA with GenerateRTFallbackProxy = true -> 0 R001 diagnostics
        GeometryCookRequest rtprCookReq = cookReq;
        rtprCookReq.GenerateRTFallbackProxy = true;
        std::vector<uint8_t> validWithRtpr;
        ok &= Check(GeometryCooker::CookStaticMeshBinary(
                        gridA, SHA256Digest{}, rtprCookReq, true, validWithRtpr, cookErr, nullptr,
                        false, nullptr, false, nullptr, true, nullptr),
                    "Cook dense mesh with valid RTPR: " + cookErr);
        ok &= Check(FileSystem::WriteBinaryFileAtomically(tmp.Root / "assets/dense_no_rtpr.kitemesh",
                                                          validWithRtpr.data(), validWithRtpr.size(), &ioErr),
                    "Overwrite dense_no_rtpr.kitemesh with valid RTPR");
        {
            const AssetLintReport rep = AssetLinter::LintProject(projPath, opts);
            ok &= Check(!HasDiag(rep, CookGraphDiagnosticSeverity::Error, "R001") &&
                        !HasDiag(rep, CookGraphDiagnosticSeverity::Warning, "R001"),
                        "M47-D1.2: Mesh with matching RTPR proxy must emit 0 R001 diagnostics");
        }

        // Stale RTPR built from gridB injected onto gridA -> Error R001
        const auto staleBuilt = StaticRTFallbackProxyBuilder::Build(gridB, rtprCookReq.RTProxyProfile);
        SectionedBinaryWriter::SectionInput staleRtprSec{};
        ok &= Check(staleBuilt.Success &&
                    StaticRTFallbackProxyBuilder::MakeKTDCSection(staleBuilt.Data, staleRtprSec, &cookErr),
                    "Build stale RTPR section");
        SectionedBinaryReader reader;
        ok &= Check(reader.Parse(noRtprBytes, "MESH"), "Parse cooked mesh sections");
        std::vector<SectionedBinaryWriter::SectionInput> sections;
        for (const auto& sec : reader.Sections()) {
            std::span<const uint8_t> pl;
            ok &= Check(reader.ReadSection(sec.SectionFourCC, sec.SectionSchemaVersion, pl) ==
                        SectionedBinaryReader::SectionReadStatus::Ok, "Copy cooked section");
            SectionedBinaryWriter::SectionInput copySec{};
            std::memcpy(copySec.FourCC, sec.SectionFourCC, 4);
            copySec.SchemaVersion = sec.SectionSchemaVersion;
            copySec.Flags = sec.SectionFlags;
            copySec.UncompressedSizeOrFlags = sec.UncompressedSizeOrFlags;
            copySec.Data.assign(pl.begin(), pl.end());
            sections.push_back(std::move(copySec));
        }
        sections.push_back(std::move(staleRtprSec));
        std::vector<uint8_t> staleBytes;
        ok &= Check(SectionedBinaryWriter::Serialize("MESH", SHA256Digest{}, sections, staleBytes, 0u, &cookErr),
                    "Serialize stale RTPR container");
        ok &= Check(FileSystem::WriteBinaryFileAtomically(tmp.Root / "assets/dense_no_rtpr.kitemesh",
                                                          staleBytes.data(), staleBytes.size(), &ioErr),
                    "Overwrite dense_no_rtpr.kitemesh with stale RTPR");
        {
            const AssetLintReport rep = AssetLinter::LintProject(projPath, opts);
            ok &= Check(!rep.Passed() && HasDiag(rep, CookGraphDiagnosticSeverity::Error, "R001"),
                        "M47-D1.2: Stale RTPR SourceGeometryHash mismatch must emit Error R001");
        }
    }

    // 3. AssetLinter R002 (invalid RT preset/budgets, Shipping fallback mismatch, invalid RTParticipation)
    {
        ScopedTempDirRT tmp("R002_Config");
        const std::filesystem::path projPath = tmp.Root / "rt_r002.kiteproj";
        const std::string shaderDir = (std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders").string();

        auto meshSrc = MakeDenseGrid(4u, "SmallCleanMesh");
        std::vector<uint8_t> meshBytes;
        std::string cookErr;
        ok &= Check(GeometryCooker::CookStaticMeshBinary(
                        meshSrc, SHA256Digest{}, GeometryCookRequest{}, true, meshBytes, cookErr, nullptr,
                        false, nullptr, false, nullptr, false, nullptr),
                    "Cook clean small mesh");
        std::string ioErr;
        ok &= Check(FileSystem::WriteBinaryFileAtomically(tmp.Root / "assets/small.kitebin",
                                                          meshBytes.data(), meshBytes.size(), &ioErr),
                    "Write small.kitebin");

        auto proj = std::make_shared<Project>();
        auto& cfg = proj->GetConfig();
        cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
        cfg.Name = "LintFixtureR002";
        cfg.StartScene = "Start.kitescene";
        cfg.AssetDirectory = "assets";
        cfg.DefaultCookProfile = "Shipping";
        cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
        cfg.RenderSettings.EnableRayTracing = true;
        cfg.RenderSettings.RTQualityPreset = static_cast<int>(RayTracingQualityPreset::Ultra);
        cfg.RenderSettings.EnableRTShadows = true;
        cfg.RenderSettings.EnableRTReflections = true;
        cfg.RenderSettings.RTShadowSamplesPerPixel = 2u;
        cfg.RenderSettings.RayTracingMaxDistance = 150.0f;
        ProjectSerializer ser(proj);
        ok &= Check(ser.Serialize(projPath), "Serialize valid R002 project");
        ok &= Check(WriteRTScene(tmp.Root / "assets/Start.kitescene", "small.kitebin"), "Write clean R002 scene");

        AssetLintOptions opts{};
        opts.ProfileName = "Shipping";
        opts.ShaderDirectory = shaderDir;
        opts.ValidateM37ShaderPrewarm = true;
        {
            const AssetLintReport rep = AssetLinter::LintProject(projPath, opts);
            ok &= Check(rep.Passed() && !HasDiag(rep, CookGraphDiagnosticSeverity::Error, "R002") &&
                        !HasDiag(rep, CookGraphDiagnosticSeverity::Warning, "R002"),
                        "M47-D1.2: Valid RT Shipping project + SM 6_6 prewarm check must emit 0 R002 diagnostics");
        }

        // Invalid RT configuration: EnableRTShadows with 0 samples & non-positive max distance
        cfg.RenderSettings.RTShadowSamplesPerPixel = 0u;
        cfg.RenderSettings.RayTracingMaxDistance = -5.0f;
        ok &= Check(ser.Serialize(projPath), "Serialize invalid R002 budget project");
        opts.ValidateM37ShaderPrewarm = false;
        {
            const AssetLintReport rep = AssetLinter::LintProject(projPath, opts);
            ok &= Check(!rep.Passed() && HasDiag(rep, CookGraphDiagnosticSeverity::Error, "R002"),
                        "M47-D1.2: Out-of-range RTShadowSamplesPerPixel / RayTracingMaxDistance must emit Error R002");
        }

        // Conflicting Shipping fallback: EnableRayTracing=false while SSRBackend=RTReflection -> Error R002 in Shipping
        cfg.RenderSettings.EnableRayTracing = false;
        cfg.RenderSettings.SSRBackend = static_cast<int>(SSRBackendMode::RTReflection);
        cfg.RenderSettings.RTShadowSamplesPerPixel = 1u;
        cfg.RenderSettings.RayTracingMaxDistance = 100.0f;
        ok &= Check(ser.Serialize(projPath), "Serialize Shipping RT mismatch project");
        {
            const AssetLintReport rep = AssetLinter::LintProject(projPath, opts);
            ok &= Check(!rep.Passed() && HasDiag(rep, CookGraphDiagnosticSeverity::Error, "R002"),
                        "M47-D1.2: EnableRayTracing=false with SSRBackend=RTReflection in Shipping must emit Error R002");
        }
        cfg.RenderSettings.SSRBackend = static_cast<int>(SSRBackendMode::StochasticHiZ);

        // Scene-level invalid RTParticipation + ForceInclude conflict
        cfg.RenderSettings.EnableRayTracing = true;
        ok &= Check(ser.Serialize(projPath), "Restore valid RT project for scene R002 check");
        ok &= Check(WriteRTScene(tmp.Root / "assets/Start.kitescene", "small.kitebin",
                                 "      RTParticipation: 99\n"),
                    "Write invalid RTParticipation scene");
        {
            const AssetLintReport rep = AssetLinter::LintProject(projPath, opts);
            ok &= Check(!rep.Passed() && HasDiag(rep, CookGraphDiagnosticSeverity::Error, "R002"),
                        "M47-D1.2: Invalid entity RTParticipation enum must emit Error R002");
        }
    }

    if (ok) {
        std::cout << "[PASS] M47-D1.2 ShaderPrewarmer SM 6_6 & AssetLinter R001-R002 tests passed.\n";
    }
    return ok;
}
