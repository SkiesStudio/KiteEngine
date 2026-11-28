#include <Axle/ProjectCooker.hpp>
#include <Axle/Components.hpp>
#include <Axle/UIComponents.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Log.hpp>
#include <Axle/Package.hpp>
#include <Axle/Path.hpp>
#include <Axle/SceneUISystem.hpp>
#include <Axle/UI/UIParser.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#define CHECK(cond, msg)                                                                   \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::cerr << "[FAIL] " << msg << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            return false;                                                                  \
        }                                                                                  \
    } while (0)

namespace {

    struct ScopedTempDir {
        std::filesystem::path PreviousAssetDir;
        std::filesystem::path Root;

        explicit ScopedTempDir(const std::string& tag)
            : PreviousAssetDir(Axle::FileSystem::GetAssetDirectory()) {
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            Root = std::filesystem::temp_directory_path() / ("axle_" + tag + "_" + std::to_string(stamp));
            std::filesystem::create_directories(Root);
        }

        ~ScopedTempDir() {
            Axle::FileSystem::UnmountPackage();
            Axle::FileSystem::SetAssetDirectory(PreviousAssetDir);
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    std::filesystem::path LocateM18FixtureRoot() {
        std::filesystem::path probe = std::filesystem::current_path();
        for (int i = 0; i < 6; ++i) {
            const auto candidate = probe / "Tests" / "Fixtures" / "M18";
            if (std::filesystem::exists(candidate / "M18_HUDShowcase.axleproj")) {
                return candidate;
            }
            if (!probe.has_parent_path()) break;
            probe = probe.parent_path();
        }
        return {};
    }

    bool TestCanonicalM18CookAndPackagedValidation() {
        const auto fixtureRoot = LocateM18FixtureRoot();
        CHECK(!fixtureRoot.empty(), "Located Tests/Fixtures/M18 showcase project");

        // Validate loose asset tree directly first
        std::string err;
        std::vector<Axle::UIValidationDiagnostic> diags;
        CHECK(Axle::SceneUISystem::ValidateProjectCanvasAssets(fixtureRoot / "assets", err, &diags),
              "Loose M18 HUD fixture passes ValidateProjectCanvasAssets: " + err);
        CHECK(diags.empty(), "Valid M18 HUD fixture emits zero missing-resource diagnostics");

        // Cook loose M18 project into an isolated .axlepak without executables
        ScopedTempDir sandbox("m18_cook_ok");
        const auto exportDir = sandbox.Root / "CookOut";
        Axle::CookSettings settings;
        settings.ProjectPath = fixtureRoot / "M18_HUDShowcase.axleproj";
        settings.AssetDirectory = fixtureRoot / "assets";
        settings.OutputDirectory = exportDir;
        settings.BakeMeshesToBinary = false;
        settings.IncludeShaders = false;
        settings.CopyExecutables = false;
        settings.RequireScriptsDll = false;
        settings.Preflight = [&](std::string& preflightErr) {
            return Axle::SceneUISystem::ValidateProjectCanvasAssets(settings.AssetDirectory, preflightErr);
        };

        const auto result = Axle::ProjectCooker::CookProject(settings);
        CHECK(result.Success && std::filesystem::exists(result.PackagePath),
              "AssetCooker packages canonical M18 HUD fixture: " + result.ErrorMessage);

        // Mount packaged Data.axlepak cleanly with an empty physical asset dir (proves zero disk fallback!)
        const auto emptyDisk = sandbox.Root / "EmptyDisk";
        std::filesystem::create_directories(emptyDisk);
        Axle::FileSystem::SetAssetDirectory(emptyDisk);
        CHECK(Axle::FileSystem::MountPackage(result.PackagePath), "Mount cooked M18 Data.axlepak");

        const auto* pkg = Axle::FileSystem::GetMountedPackage();
        CHECK(pkg != nullptr && pkg->HasEntry("ui/TacticalHUD.axleasset") &&
              pkg->HasEntry("fonts/HudRoboto.ttf") && pkg->HasEntry("textures/HudBadge.png") &&
              pkg->HasEntry("scenes/HudShowcase.axlescene"),
              "Cooked Data.axlepak bundles Canvas, custom TTF, PNG badge, and scene");

        std::vector<Axle::UIValidationDiagnostic> packedDiags;
        CHECK(Axle::SceneUISystem::ValidateProjectCanvasAssets(emptyDisk, err, &packedDiags),
              "Mounted Data.axlepak passes SceneUISystem::ValidateProjectCanvasAssets: " + err);
        CHECK(packedDiags.empty(), "Packaged M18 HUD has zero missing required/optional dependencies");
        return true;
    }

    bool TestMissingRequiredVsOptionalCanvasExportPreflight() {
        const auto fixtureRoot = LocateM18FixtureRoot();
        CHECK(!fixtureRoot.empty(), "Located Tests/Fixtures/M18 showcase project");

        // 1. Missing REQUIRED font -> preflight & ValidateProjectCanvasAssets fail explicitly
        {
            ScopedTempDir sandbox("m18_req_font_fail");
            std::filesystem::create_directories(sandbox.Root / "assets" / "ui");
            const std::string brokenFont = R"(
                Canvas {
                    id: "root"
                    Text { id: "t" text: "Missing" font: "fonts/MissingRequired.ttf" fontSize: 20 }
                }
            )";
            CHECK(Axle::FileSystem::WriteTextFile(sandbox.Root / "assets" / "ui" / "BrokenFont.axleasset", brokenFont),
                  "Write broken font canvas");
            CHECK(Axle::FileSystem::WriteTextFile(sandbox.Root / "Test.axleproj",
                  "Project:\n  SchemaVersion: 1\n  Name: Broken\n  AssetDirectory: assets\n"), "Write proj");

            std::string err;
            CHECK(!Axle::SceneUISystem::ValidateProjectCanvasAssets(sandbox.Root / "assets", err),
                  "Missing required font must fail ValidateProjectCanvasAssets");
            CHECK(err.find("MissingRequired.ttf") != std::string::npos,
                  "Error diagnostic names exact missing required font path");

            Axle::CookSettings settings;
            settings.ProjectPath = sandbox.Root / "Test.axleproj";
            settings.AssetDirectory = sandbox.Root / "assets";
            settings.OutputDirectory = sandbox.Root / "Export";
            settings.BakeMeshesToBinary = false;
            settings.IncludeShaders = false;
            settings.CopyExecutables = false;
            settings.RequireScriptsDll = false;
            settings.Preflight = [&](std::string& preErr) {
                return Axle::SceneUISystem::ValidateProjectCanvasAssets(settings.AssetDirectory, preErr);
            };
            const auto res = Axle::ProjectCooker::CookProject(settings);
            CHECK(!res.Success, "AssetCooker preflight refuses export when required UI font is missing");
        }

        // 2. Missing REQUIRED image -> fails explicitly
        {
            ScopedTempDir sandbox("m18_req_img_fail");
            std::filesystem::create_directories(sandbox.Root / "assets" / "ui");
            const std::string brokenImg = R"(
                Canvas {
                    id: "root"
                    Image { id: "img" texture: "textures/MissingBadge.png" }
                }
            )";
            CHECK(Axle::FileSystem::WriteTextFile(sandbox.Root / "assets" / "ui" / "BrokenImg.axleasset", brokenImg),
                  "Write broken image canvas");
            std::string err;
            CHECK(!Axle::SceneUISystem::ValidateProjectCanvasAssets(sandbox.Root / "assets", err),
                  "Missing required image must fail ValidateProjectCanvasAssets");
            CHECK(err.find("MissingBadge.png") != std::string::npos,
                  "Error diagnostic names exact missing required image path");
        }

        // 3. Missing OPTIONAL font & image -> succeeds with warning diagnostics
        {
            ScopedTempDir sandbox("m18_opt_warn_ok");
            std::filesystem::create_directories(sandbox.Root / "assets" / "ui");
            const std::string optCanvas = R"(
                Canvas {
                    id: "root"
                    Text { id: "t" text: "Optional Font" font: "fonts/OptionalMissing.ttf" optional: true fontSize: 20 }
                    Image { id: "img" texture: "textures/OptionalMissing.png" optional: true }
                    Image { id: "rt_img" texture: "rt://minimap" }
                }
            )";
            CHECK(Axle::FileSystem::WriteTextFile(sandbox.Root / "assets" / "ui" / "OptionalOk.axleasset", optCanvas),
                  "Write optional canvas");
            std::string err;
            std::vector<Axle::UIValidationDiagnostic> diags;
            CHECK(Axle::SceneUISystem::ValidateProjectCanvasAssets(sandbox.Root / "assets", err, &diags),
                  "Optional missing font/image and rt:// target pass ValidateProjectCanvasAssets");
            CHECK(diags.size() == 2 && diags[0].IsWarning && diags[1].IsWarning,
                  "Optional missing resources record warning diagnostics cleanly");
        }

        // 4. Scene referencing missing Canvas asset -> fails explicitly
        {
            ScopedTempDir sandbox("m18_scene_missing_canvas");
            std::filesystem::create_directories(sandbox.Root / "assets" / "scenes");
            const std::string badScene =
                "Scene: MissingCanvas\nEntities:\n  - Entity: 99\n    TagComponent:\n      Tag: BadHUD\n"
                "    UICanvasComponent:\n      AssetPath: ui/NonExistentHUD.axleasset\n      Visible: true\n";
            CHECK(Axle::FileSystem::WriteTextFile(sandbox.Root / "assets" / "scenes" / "Bad.axlescene", badScene),
                  "Write bad scene");
            std::string err;
            CHECK(!Axle::SceneUISystem::ValidateProjectCanvasAssets(sandbox.Root / "assets", err),
                  "Scene referencing missing Canvas .axleasset must fail preflight");
        }

        return true;
    }

} // namespace

int main() {
    Axle::Log::Init();

    struct NamedTest {
        const char* Name;
        bool (*Fn)();
    };

    const NamedTest tests[] = {
        { "CanonicalM18CookAndPackagedValidation", TestCanonicalM18CookAndPackagedValidation },
        { "MissingRequiredVsOptionalCanvasExportPreflight", TestMissingRequiredVsOptionalCanvasExportPreflight },
    };

    int passed = 0;
    const int total = static_cast<int>(sizeof(tests) / sizeof(tests[0]));
    for (const auto& t : tests) {
        if (!t.Fn()) {
            std::cerr << "[Test_Canvas2DExportValidationUnit] FAILED: " << t.Name << "\n";
            return 1;
        }
        std::cout << "[PASS] " << t.Name << "\n";
        ++passed;
    }

    std::cout << "[Test_Canvas2DExportValidationUnit] ALL " << passed << "/" << total << " PASSED\n";
    return 0;
}
