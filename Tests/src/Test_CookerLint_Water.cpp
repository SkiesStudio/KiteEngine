#include <Kite/AssetLinter.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/CookGraph.hpp>
#include <Kite/DerivedCacheStore.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/Package.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/TerrainCooker.hpp>
#include <Kite/WaterCooker.hpp>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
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

bool HasDiag(const AssetLintReport& r, CookGraphDiagnosticSeverity sev, const char* code) {
    for (const auto& d : r.Diagnostics) {
        if (d.Severity == sev && d.Code == code) return true;
    }
    return false;
}

struct ScopedTempDirWater {
    std::filesystem::path Root;
    explicit ScopedTempDirWater(const std::string& tag) {
        std::error_code ec;
        Root = std::filesystem::temp_directory_path(ec) / ("KiteM48Lint_" + tag);
        std::filesystem::remove_all(Root, ec);
        std::filesystem::create_directories(Root / "assets", ec);
    }
    ~ScopedTempDirWater() {
        std::error_code ec;
        std::filesystem::remove_all(Root, ec);
    }
};

std::string HexEncodeAscii(std::string_view src) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(src.size() * 2u);
    for (unsigned char c : src) {
        out.push_back(kHex[(c >> 4) & 0xF]);
        out.push_back(kHex[c & 0xF]);
    }
    return out;
}

bool WriteProjectFile(const std::filesystem::path& projPath) {
    auto proj = std::make_shared<Project>();
    auto& cfg = proj->GetConfig();
    cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
    cfg.Name = "LintFixtureWater";
    cfg.StartScene = "Start.kitescene";
    cfg.AssetDirectory = "assets";
    cfg.DefaultCookProfile = "Shipping";
    cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
    cfg.RenderSettings.EnableWater = true;
    cfg.RenderSettings.WaterQuality = 2;
    ProjectSerializer ser(proj);
    return ser.Serialize(projPath);
}

bool WriteWaterScene(const std::filesystem::path& scenePath, const std::string& extraEntitiesYaml) {
    std::ostringstream oss;
    oss << "Scene: WaterLintScene\n"
        << "Entities:\n"
        << extraEntitiesYaml;
    std::string err;
    return FileSystem::WriteTextFileAtomically(scenePath, oss.str(), &err);
}

std::string MakePluginEntityYaml(uint64_t uuid, const std::string& name, float yPos, const std::string& extraSections) {
    std::ostringstream oss;
    oss << "  - Entity: " << uuid << "\n"
        << "    TagComponent:\n"
        << "      Tag: \"" << name << "\"\n"
        << "    TransformComponent:\n"
        << "      Translation: [0.0, " << yPos << ", 0.0]\n"
        << "      Rotation: [1.0, 0.0, 0.0, 0.0]\n"
        << "      Scale: [1.0, 1.0, 1.0]\n"
        << extraSections;
    return oss.str();
}

} // namespace

bool RunM48CookerAndLintTests() {
    bool ok = true;

    // 1. ShaderPrewarmer DXIL + SPIR-V + <= 64 DWORD audit across all M48 shaders
    {
        const std::filesystem::path shaderDir = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";
        std::vector<M37ShaderAuditIssue> issues;
        const bool clean = ShaderPrewarmer::AuditM48WaterShaders(shaderDir, issues, nullptr);
        for (const auto& iss : issues) {
            std::cerr << "[FAIL] AuditM48WaterShaders: " << iss.Filename << ":" << iss.EntryPoint
                      << " [" << iss.ReasonCode << "] " << iss.Message << " (" << iss.RootSignatureDwords << " DWORDs)\n";
        }
        ok &= Check(clean && issues.empty(),
                    "M48-D1.2: ShaderPrewarmer::AuditM48WaterShaders must pass DXIL + SPIRV <= 64 DWORDs");
    }

    // 2. WaterCooker KTDC WATR round-trip & polygon validation
    {
        ParsedPassiveLakeWater lake{};
        lake.ElevationY = 5.0;
        lake.DepthMeters = 8.0f;
        lake.BoundaryPoints = {
            {-20.0f, -20.0f, 2.0f},
            { 20.0f, -20.0f, 2.0f},
            { 20.0f,  20.0f, 2.0f},
            {-20.0f,  20.0f, 2.0f}
        };
        const SHA256Digest key = WaterCooker::ComputeLakeWaterProductKey(101ull, 202ull, lake, SHA256Digest{});
        WaterCookResult cookRes{};
        ok &= Check(WaterCooker::CookLakeWaterBinary(lake, key, cookRes) && cookRes.Success,
                    "M48-D1.2: WaterCooker::CookLakeWaterBinary must succeed");
        std::string valErr;
        ok &= Check(WaterCooker::ValidateCookedWaterBinary(cookRes.CookedBytes, key, &valErr),
                    "M48-D1.2: WaterCooker::ValidateCookedWaterBinary must verify ProductKey and WATR payload: " + valErr);
    }

    // 3. AssetLinter W007 (missing/invalid water material & optical coefficients)
    {
        ScopedTempDirWater tmp("W007");
        const auto projPath = tmp.Root / "water_w007.kiteproj";
        ok &= Check(WriteProjectFile(projPath), "Write W007 project");

        const std::string badOpticsOcean =
            "water-native-v1 ocean 0 0.85 42 0.55 0.65 1 35 6 32768 0.15 10 1 1 1 1 1 "
            "\"MissingWaterMat.kiteasset\" -0.5 0.09 0.05 0.02 0.14 0.18 0.18 0.65 1.333 0.35 1 0.04 1.2 0.55 1 0.45";
        std::ostringstream sec;
        sec << "    " << kWaterOceanPassiveSection << ":\n"
            << "      Payload: " << HexEncodeAscii(badOpticsOcean) << "\n";
        ok &= Check(WriteWaterScene(tmp.Root / "assets/Start.kitescene",
                                    MakePluginEntityYaml(1001ull, "OceanBody", 0.0f, sec.str())),
                    "Write W007 scene");

        AssetLintOptions opts{};
        opts.ProfileName = "Shipping";
        opts.ValidateM37ShaderPrewarm = false;
        const AssetLintReport rep = AssetLinter::LintProject(projPath, opts);
        ok &= Check(!rep.Passed() && HasDiag(rep, CookGraphDiagnosticSeverity::Error, "W007"),
                    "M48-D1.2: Missing water material + negative absorption must emit Error W007");
    }

    // 4. AssetLinter W008 (uncarved terrain overlap warning + self-intersecting lake polygon error)
    {
        ScopedTempDirWater tmp("W008");
        const auto projPath = tmp.Root / "water_w008.kiteproj";
        ok &= Check(WriteProjectFile(projPath), "Write W008 project");

        // Self-intersecting bowtie lake polygon -> Error W008
        const std::string bowtieLake =
            "water-native-v1 lake 0 10 0.2 8 0.35 1.5 0 8 4 1 1 1 1 \"\" \"Water\" "
            "0.35 0.09 0.05 0.02 0.14 0.18 0.18 0.65 1.333 0.35 1 0.04 1.2 0.55 1 0.45 "
            "4 -10 -10 2 10 10 2 10 -10 2 -10 10 2";
        std::ostringstream sec;
        sec << "    " << kWaterLakePassiveSection << ":\n"
            << "      Payload: " << HexEncodeAscii(bowtieLake) << "\n";
        ok &= Check(WriteWaterScene(tmp.Root / "assets/Start.kitescene",
                                    MakePluginEntityYaml(1002ull, "BowtieLake", 0.0f, sec.str())),
                    "Write W008 scene");

        AssetLintOptions opts{};
        opts.ProfileName = "Shipping";
        opts.ValidateM37ShaderPrewarm = false;
        const AssetLintReport rep = AssetLinter::LintProject(projPath, opts);
        ok &= Check(!rep.Passed() && HasDiag(rep, CookGraphDiagnosticSeverity::Error, "W008"),
                    "M48-D1.2: Self-intersecting Lake boundary polygon must emit Error W008");
    }

    // 5. AssetLinter W009 (invalid Buoyancy pontoon/mass config -> Error W009)
    {
        ScopedTempDirWater tmp("W009");
        const auto projPath = tmp.Root / "water_w009.kiteproj";
        ok &= Check(WriteProjectFile(projPath), "Write W009 project");

        const std::string badBuoy =
            "water-native-v1 buoyancy 0 0 1 1 1 1 1000 2 1 1 1 0 0 0 0.001 1 1";
        std::ostringstream sec;
        sec << "    RigidBody3D:\n"
            << "      MotionType: Dynamic\n"
            << "      AutoMassFromDensity: false\n"
            << "      Mass: 0.0\n"
            << "    " << kWaterBuoyancyPassiveSection << ":\n"
            << "      Payload: " << HexEncodeAscii(badBuoy) << "\n";
        ok &= Check(WriteWaterScene(tmp.Root / "assets/Start.kitescene",
                                    MakePluginEntityYaml(1003ull, "BadBoat", 0.0f, sec.str())),
                    "Write W009 scene");

        AssetLintOptions opts{};
        opts.ProfileName = "Shipping";
        opts.ValidateM37ShaderPrewarm = false;
        const AssetLintReport rep = AssetLinter::LintProject(projPath, opts);
        ok &= Check(!rep.Passed() && HasDiag(rep, CookGraphDiagnosticSeverity::Error, "W009"),
                    "M48-D1.2: Tiny pontoon radius & zero Dynamic RigidBody mass must emit Error W009");
    }

    // 6. AssetLinter W010 (unprewarmed Shipping water shaders -> Error W010, prewarmed -> clean pass)
    {
        ScopedTempDirWater tmp("W010");
        const auto projPath = tmp.Root / "water_w010.kiteproj";
        ok &= Check(WriteProjectFile(projPath), "Write W010 project");

        const std::string cleanOcean =
            "water-native-v1 ocean 0 0.85 42 0.55 0.65 1 35 6 32768 0.15 10 1 1 1 1 1 \"\" "
            "0.35 0.09 0.05 0.02 0.14 0.18 0.18 0.65 1.333 0.35 1 0.04 1.2 0.55 1 0.45";
        std::ostringstream sec;
        sec << "    " << kWaterOceanPassiveSection << ":\n"
            << "      Payload: " << HexEncodeAscii(cleanOcean) << "\n";
        ok &= Check(WriteWaterScene(tmp.Root / "assets/Start.kitescene",
                                    MakePluginEntityYaml(1004ull, "CleanOcean", 0.0f, sec.str())),
                    "Write W010 scene");

        AssetLintOptions opts{};
        opts.ProfileName = "Shipping";
        opts.ShaderDirectory = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";
        opts.ValidateM37ShaderPrewarm = true;
        opts.PrewarmedShaderVirtualPaths.insert("shaders/compiled/dummy_nonexistent.kiteshader");
        const AssetLintReport missingPrewarm = AssetLinter::LintProject(projPath, opts);
        ok &= Check(!missingPrewarm.Passed() && HasDiag(missingPrewarm, CookGraphDiagnosticSeverity::Error, "W010"),
                    "M48-D1.2: Unprewarmed M48 Shipping water shaders must emit Error W010");

        opts.PrewarmedShaderVirtualPaths.clear();
        const AssetLintReport liveAudit = AssetLinter::LintProject(projPath, opts);
        ok &= Check(liveAudit.Passed() && !HasDiag(liveAudit, CookGraphDiagnosticSeverity::Error, "W010"),
                    "M48-D1.2: Valid water Shipping project + live shader prewarm audit must emit 0 W010 errors");
    }

    std::cout << (ok ? "[PASS]" : "[FAIL]") << " M48-D1.2 WaterCooker, ShaderPrewarmer & AssetLinter W007-W010 checks finished.\n";
    return ok;
}
