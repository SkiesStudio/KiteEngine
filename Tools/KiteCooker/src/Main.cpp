#include <Kite/AssetImporter.hpp>
#include <Kite/AssetLinter.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/ProjectSerializer.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <csignal>
#include <filesystem>
#include <future>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

    std::atomic_bool g_CookerCancelRequested{ false };

    void SignalCancelHandler(int) {
        g_CookerCancelRequested.store(true);
    }

#ifdef _WIN32
    BOOL WINAPI ConsoleCtrlCancelHandler(DWORD ctrlType) {
        if (ctrlType == CTRL_C_EVENT || ctrlType == CTRL_BREAK_EVENT || ctrlType == CTRL_CLOSE_EVENT) {
            g_CookerCancelRequested.store(true);
            return TRUE;
        }
        return FALSE;
    }
#endif

    void PrintUsage() {
        std::cout
            << "KiteCooker 0.1.0 (M21 Headless Asset & Project Cooker CLI)\n"
            << "Usage:\n"
            << "  KiteCooker --help | -h | help\n"
            << "  KiteCooker --version\n"
            << "  KiteCooker pack --project <path.kiteproj> [options]\n"
            << "  KiteCooker lint --project <path.kiteproj> [options]\n"
            << "  KiteCooker import --project <path.kiteproj> --source <file_or_dir> [options]\n\n"
            << "Pack Options:\n"
            << "  --project <path>            Required path to .kiteproj file\n"
            << "  --output <dir>              Output directory (default: <projectDir>/Export)\n"
            << "  --package <filename>        Package archive filename (default: Data.kitepak)\n"
            << "  --profile <Dev|Shipping>    Development or Shipping cook profile\n"
            << "  --backends <list>           Target shader backends (default: dx12,vulkan)\n"
            << "  --no-bake-meshes            Skip baking text .kiteasset/.kite/.kitemesh into .kitebin\n"
            << "  --no-shaders                Skip bundling engine shader sources\n"
            << "  --no-prewarm-shaders        Skip offline DXIL/SPIR-V .kiteshader prewarming\n"
            << "  --shaders-dir <dir>         Explicit shader directory\n"
            << "  --derived-cache <dir>       Explicit derived cache directory\n"
            << "  --copy-executables          Copy standalone player binaries when available\n"
            << "  --executable-dir <dir>      Explicit executable directory for standalone binaries\n"
            << "  --require-scripts-dll       Require KiteScripts.dll alongside KiteRuntime.exe\n"
            << "  --no-verify-runtime         Skip staged KiteRuntime --check-content verification\n"
            << "  --no-lint                   Skip pre-cook AssetLinter preflight\n\n"
            << "Lint Options:\n"
            << "  --project <path>            Required path to .kiteproj file\n"
            << "  --profile <name>            Target cook profile (Development, Shipping, or custom)\n"
            << "  --format <text|json>        Diagnostic output format (default: text)\n"
            << "  --engine-plugins <dir>      Optional Engine/Plugins root for overlay discovery\n"
            << "  --warnings-as-errors        Treat warnings as failures (exit 1)\n\n"
            << "Import Options:\n"
            << "  --project <path>            Required path to .kiteproj file\n"
            << "  --source <path>             Required source model (.fbx/.gltf/.glb/.obj/.kiteasset) or pack folder\n"
            << "  --model <filter>            Optional filename/path substring selector in pack folder\n"
            << "  --name <name>               Override clean asset base name\n"
            << "  --prefer-res <res>          Preferred resolution token for PBR maps (default: 2k)\n"
            << "  --mesh <relPath>            Override output mesh .kiteasset relative to AssetDir\n"
            << "  --texture-dir <relDir>      Override copied texture dir relative to AssetDir\n"
            << "  --albedo <file>             Explicit Albedo/BaseColor texture override\n"
            << "  --normal <file>             Explicit Normal texture override\n"
            << "  --roughness <file>          Explicit Roughness texture override\n"
            << "  --metallic <file>           Explicit Metallic texture override\n"
            << "  --ao <file>                 Explicit Ambient Occlusion texture override\n"
            << "  --emissive <file>           Explicit Emissive texture override\n"
            << "  --orm <file>                Explicit Packed ORM texture override\n"
            << "  --no-textures               Skip auto texture discovery and copy\n"
            << "  --copy-all-textures         Copy unmapped extra textures too (excluding thumbnails)\n"
            << "  --no-split-submeshes        Convert multi-submesh models into a single Mesh\n"
            << "  --skip-existing             Reuse existing destination mesh/textures if present\n"
            << "  --prefab [relPath]          Create reusable Prefab .kiteasset (default: prefabs/<Name>.kiteasset)\n"
            << "  --create-prefab             Same as --prefab with default path\n"
            << "  --scene <path.kitescene>    Instantiate imported asset/prefab into target scene\n"
            << "  --create-scene              Create target scene if it does not exist\n"
            << "  --replace                   Replace existing root entity matching --tag in target scene\n"
            << "  --tag <name>                Override entity tag in scene\n"
            << "  --pos <x,y,z>               Scene translation (default: 0,0,0)\n"
            << "  --rot <rx,ry,rz>            Scene Euler rotation in degrees (default: 0,0,0)\n"
            << "  --scale <s|sx,sy,sz>        Scene uniform or XYZ scale (default: 1,1,1)\n"
            << "  --engine-plugins <dir>      Optional Engine/Plugins root for post-import lint\n"
            << "  --no-lint                   Skip post-import AssetLinter check\n"
            << "  --dry-run                   Discover and validate without modifying disk\n"
            << "  --format <text|json>        Output format (default: text)\n";
    }

    std::string ToLowerAscii(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return s;
    }

    bool ParseProfileArg(const std::string& raw, Kite::CookProfile& outProfile, std::string& outName) {
        const std::string lower = ToLowerAscii(raw);
        if (lower == "development" || lower == "dev") {
            outProfile = Kite::CookProfile::Development;
            outName = "Development";
            return true;
        }
        if (lower == "shipping" || lower == "ship") {
            outProfile = Kite::CookProfile::Shipping;
            outName = "Shipping";
            return true;
        }
        return false;
    }

    int HandlePack(const std::vector<std::string>& args) {
        Kite::CookSettings settings;
        settings.CopyExecutables = false;
        settings.RequireScriptsDll = false;
        settings.RunAssetLintPreflight = true;

        std::filesystem::path projectPath;
        std::filesystem::path outputDir;
        bool hasOutputDir = false;
        std::string profileName = "Development";

        for (size_t i = 0; i < args.size(); ++i) {
            const std::string& arg = args[i];
            const auto needValue = [&](const std::string& flag, std::string& outVal) -> bool {
                if (i + 1 >= args.size()) {
                    std::cerr << "KiteCooker error: Missing value for argument '" << flag << "'\n";
                    return false;
                }
                outVal = args[++i];
                return true;
            };

            if (arg == "--project") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                projectPath = Kite::PathFromUtf8(val);
            } else if (arg == "--output") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                outputDir = Kite::PathFromUtf8(val);
                hasOutputDir = true;
            } else if (arg == "--package") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                settings.PackageName = val;
            } else if (arg == "--profile") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                if (!ParseProfileArg(val, settings.Profile, profileName)) {
                    std::cerr << "KiteCooker error: Invalid --profile '" << val << "' (expected Development or Shipping)\n";
                    return 2;
                }
                settings.StripRawCookedTextures = (settings.Profile == Kite::CookProfile::Shipping);
            } else if (arg == "--backends") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                settings.TargetBackends = val;
            } else if (arg == "--no-bake-meshes") {
                settings.BakeMeshesToBinary = false;
            } else if (arg == "--no-shaders") {
                settings.IncludeShaders = false;
            } else if (arg == "--no-prewarm-shaders") {
                settings.PrewarmShaders = false;
            } else if (arg == "--shaders-dir") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                settings.ShaderDirectory = Kite::PathFromUtf8(val);
            } else if (arg == "--derived-cache") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                settings.DerivedCacheDirectory = Kite::PathFromUtf8(val);
            } else if (arg == "--copy-executables") {
                settings.CopyExecutables = true;
            } else if (arg == "--executable-dir") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                settings.ExecutableDirectory = Kite::PathFromUtf8(val);
            } else if (arg == "--require-scripts-dll") {
                settings.RequireScriptsDll = true;
            } else if (arg == "--no-verify-runtime") {
                settings.VerifyStagedRuntimeContent = false;
            } else if (arg == "--no-lint") {
                settings.RunAssetLintPreflight = false;
            } else if (arg == "--help" || arg == "-h") {
                PrintUsage();
                return 0;
            } else {
                std::cerr << "KiteCooker error: Unknown pack option '" << arg << "'\n";
                return 2;
            }
        }

        if (projectPath.empty()) {
            std::cerr << "KiteCooker error: 'pack' requires --project <path.kiteproj>\n";
            return 2;
        }

        std::error_code ec;
        if (!std::filesystem::is_regular_file(projectPath, ec)) {
            std::cerr << "KiteCooker error: Project file does not exist: " << Kite::PathToUtf8(projectPath) << "\n";
            return 2;
        }

        auto project = std::make_shared<Kite::Project>();
        Kite::ProjectSerializer serializer(project);
        if (!serializer.Deserialize(projectPath)) {
            std::cerr << "KiteCooker error: Failed to parse project file: " << Kite::PathToUtf8(projectPath) << "\n";
            return 2;
        }

        const auto canonicalProj = std::filesystem::weakly_canonical(projectPath, ec);
        if (!ec && !canonicalProj.empty()) projectPath = canonicalProj;
        const auto projectRoot = projectPath.parent_path();

        auto assetDir = project->GetConfig().AssetDirectory;
        if (assetDir.empty()) assetDir = "Content";
        if (assetDir.is_relative()) assetDir = projectRoot / assetDir;

        settings.ProjectPath = projectPath;
        settings.AssetDirectory = assetDir;
        settings.OutputDirectory = hasOutputDir
            ? (outputDir.is_relative() ? (std::filesystem::current_path() / outputDir) : outputDir)
            : (projectRoot / "Export");

        g_CookerCancelRequested.store(false);
        settings.CancelFlag = &g_CookerCancelRequested;
        std::signal(SIGINT, SignalCancelHandler);
        std::signal(SIGTERM, SignalCancelHandler);
#ifdef _WIN32
        SetConsoleCtrlHandler(ConsoleCtrlCancelHandler, TRUE);
#endif

        auto worker = std::async(std::launch::async, [settings]() {
            return Kite::ProjectCooker::PackProject(settings);
        });
        const auto res = worker.get();

#ifdef _WIN32
        SetConsoleCtrlHandler(ConsoleCtrlCancelHandler, FALSE);
#endif

        if (res.Cancelled) {
            std::cerr << "KiteCooker pack CANCELLED [" << profileName << "]: " << res.ErrorMessage << "\n";
            return 1;
        }
        if (!res.Success) {
            std::cerr << "KiteCooker pack FAIL [" << profileName << "]: " << res.ErrorMessage << "\n";
            return 1;
        }

        std::cout << "KiteCooker pack PASS [" << profileName << "]: "
                  << Kite::PathToUtf8(res.PackagePath)
                  << " (" << res.TotalAssetsCooked << " assets, "
                  << res.ShadersPrewarmed << " shaders, "
                  << res.PackageSizeBytes << " bytes, receipt="
                  << Kite::PathToUtf8(res.ReceiptPath)
                  << ", sha256=" << res.PackageSHA256 << ")\n";
        return 0;
    }

    int HandleLint(const std::vector<std::string>& args) {
        std::filesystem::path projectPath;
        std::filesystem::path enginePluginRoot;
        std::string requestedProfile;
        std::string format = "text";
        bool warningsAsErrors = false;

        for (size_t i = 0; i < args.size(); ++i) {
            const std::string& arg = args[i];
            const auto needValue = [&](const std::string& flag, std::string& outVal) -> bool {
                if (i + 1 >= args.size()) {
                    std::cerr << "KiteCooker error: Missing value for argument '" << flag << "'\n";
                    return false;
                }
                outVal = args[++i];
                return true;
            };

            if (arg == "--project") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                projectPath = Kite::PathFromUtf8(val);
            } else if (arg == "--profile") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                requestedProfile = val;
            } else if (arg == "--format") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                const std::string lower = ToLowerAscii(val);
                if (lower != "text" && lower != "json") {
                    std::cerr << "KiteCooker error: Invalid --format '" << val << "' (expected text or json)\n";
                    return 2;
                }
                format = lower;
            } else if (arg == "--engine-plugins") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                enginePluginRoot = Kite::PathFromUtf8(val);
            } else if (arg == "--warnings-as-errors") {
                warningsAsErrors = true;
            } else if (arg == "--help" || arg == "-h") {
                PrintUsage();
                return 0;
            } else {
                std::cerr << "KiteCooker error: Unknown lint option '" << arg << "'\n";
                return 2;
            }
        }

        if (projectPath.empty()) {
            std::cerr << "KiteCooker error: 'lint' requires --project <path.kiteproj>\n";
            return 2;
        }

        // Silence stdout logger output so --format json emits pure RFC 8259 JSON cleanly.
        Kite::Log::SetCoreLevel(Kite::LogLevel::Off);
        Kite::Log::SetClientLevel(Kite::LogLevel::Off);

        std::error_code ec;
        if (!std::filesystem::is_regular_file(projectPath, ec)) {
            std::cerr << "KiteCooker error: Project file does not exist: " << Kite::PathToUtf8(projectPath) << "\n";
            return 2;
        }

        auto project = std::make_shared<Kite::Project>();
        Kite::ProjectSerializer serializer(project);
        if (!serializer.Deserialize(projectPath)) {
            std::cerr << "KiteCooker error: Failed to parse project file: " << Kite::PathToUtf8(projectPath) << "\n";
            return 2;
        }

        if (!requestedProfile.empty()) {
            Kite::ProjectCookProfileConfig resolvedProfile{};
            std::string resolvedName;
            if (!Kite::AssetLinter::ResolveProfile(project->GetConfig(), requestedProfile, resolvedProfile, resolvedName)) {
                std::cerr << "KiteCooker error: Unknown --profile '" << requestedProfile
                          << "' (not defined in ProjectConfig CookProfiles)\n";
                return 2;
            }
        }

        Kite::AssetLintOptions lintOptions;
        lintOptions.ProfileName = requestedProfile;
        lintOptions.WarningsAsErrors = warningsAsErrors;
        lintOptions.ValidateTextures = true;
        lintOptions.GraphOptions.EnginePluginRoot = enginePluginRoot;

        const Kite::AssetLintReport report = Kite::AssetLinter::LintProject(projectPath, lintOptions);
        if (format == "json") {
            std::cout << report.FormatJsonV1() << "\n";
        } else {
            if (report.Passed()) {
                std::cout << report.FormatText();
            } else {
                std::cerr << report.FormatText();
            }
        }
        return static_cast<int>(report.ExitCode);
    }

    bool ParseVec3Arg(const std::string& raw, glm::vec3& outVec, bool allowScalar = false) {
        std::vector<float> vals;
        std::string token;
        std::istringstream iss(raw);
        while (std::getline(iss, token, ',')) {
            if (token.empty()) return false;
            try {
                size_t idx = 0;
                const float v = std::stof(token, &idx);
                if (idx != token.size()) return false;
                vals.push_back(v);
            } catch (...) {
                return false;
            }
        }
        if (allowScalar && vals.size() == 1u) {
            outVec = glm::vec3(vals[0]);
            return true;
        }
        if (vals.size() == 3u) {
            outVec = glm::vec3(vals[0], vals[1], vals[2]);
            return true;
        }
        return false;
    }

    int HandleImport(const std::vector<std::string>& args) {
        Kite::AssetImportRequest req;
        std::string format = "text";

        for (size_t i = 0; i < args.size(); ++i) {
            const std::string& arg = args[i];
            const auto needValue = [&](const std::string& flag, std::string& outVal) -> bool {
                if (i + 1 >= args.size()) {
                    std::cerr << "KiteCooker error: Missing value for argument '" << flag << "'\n";
                    return false;
                }
                outVal = args[++i];
                return true;
            };

            if (arg == "--project") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                req.ProjectPath = Kite::PathFromUtf8(val);
            } else if (arg == "--source") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                req.SourcePath = Kite::PathFromUtf8(val);
            } else if (arg == "--model") {
                if (!needValue(arg, req.ModelSelector)) return 2;
            } else if (arg == "--name") {
                if (!needValue(arg, req.AssetName)) return 2;
            } else if (arg == "--prefer-res") {
                if (!needValue(arg, req.PreferredResolution)) return 2;
            } else if (arg == "--mesh") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                req.MeshRelativePath = Kite::PathFromUtf8(val);
            } else if (arg == "--texture-dir") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                req.TextureRelativeDir = Kite::PathFromUtf8(val);
            } else if (arg == "--albedo") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                req.ExplicitTextures.Albedo = Kite::PathFromUtf8(val);
            } else if (arg == "--normal") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                req.ExplicitTextures.Normal = Kite::PathFromUtf8(val);
            } else if (arg == "--roughness") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                req.ExplicitTextures.Roughness = Kite::PathFromUtf8(val);
            } else if (arg == "--metallic") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                req.ExplicitTextures.Metallic = Kite::PathFromUtf8(val);
            } else if (arg == "--ao") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                req.ExplicitTextures.AO = Kite::PathFromUtf8(val);
            } else if (arg == "--emissive") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                req.ExplicitTextures.Emissive = Kite::PathFromUtf8(val);
            } else if (arg == "--orm") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                req.ExplicitTextures.ORM = Kite::PathFromUtf8(val);
            } else if (arg == "--no-textures") {
                req.ImportTextures = false;
            } else if (arg == "--copy-all-textures") {
                req.CopyAllTextures = true;
            } else if (arg == "--no-split-submeshes") {
                req.SplitSubmeshes = false;
            } else if (arg == "--split-submeshes") {
                req.SplitSubmeshes = true;
            } else if (arg == "--skip-existing") {
                req.SkipExisting = true;
            } else if (arg == "--create-prefab") {
                req.CreatePrefab = true;
            } else if (arg == "--prefab") {
                req.CreatePrefab = true;
                if (i + 1 < args.size() && args[i + 1].rfind("--", 0) != 0) {
                    req.PrefabRelativePath = Kite::PathFromUtf8(args[++i]);
                }
            } else if (arg == "--scene") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                req.ScenePath = Kite::PathFromUtf8(val);
            } else if (arg == "--create-scene") {
                req.CreateSceneIfMissing = true;
            } else if (arg == "--replace") {
                req.ReplaceExistingEntity = true;
            } else if (arg == "--tag") {
                if (!needValue(arg, req.EntityTag)) return 2;
            } else if (arg == "--pos" || arg == "--position") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                if (!ParseVec3Arg(val, req.Position, false)) {
                    std::cerr << "KiteCooker error: Invalid --pos '" << val << "' (expected x,y,z)\n";
                    return 2;
                }
            } else if (arg == "--rot" || arg == "--rotation") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                if (!ParseVec3Arg(val, req.RotationEulerDeg, false)) {
                    std::cerr << "KiteCooker error: Invalid --rot '" << val << "' (expected rx,ry,rz)\n";
                    return 2;
                }
            } else if (arg == "--scale") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                if (!ParseVec3Arg(val, req.Scale, true)) {
                    std::cerr << "KiteCooker error: Invalid --scale '" << val << "' (expected s or sx,sy,sz)\n";
                    return 2;
                }
            } else if (arg == "--engine-plugins") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                req.EnginePluginRoot = Kite::PathFromUtf8(val);
            } else if (arg == "--no-lint") {
                req.RunLint = false;
            } else if (arg == "--dry-run") {
                req.DryRun = true;
            } else if (arg == "--format") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                const std::string lower = ToLowerAscii(val);
                if (lower != "text" && lower != "json") {
                    std::cerr << "KiteCooker error: Invalid --format '" << val << "' (expected text or json)\n";
                    return 2;
                }
                format = lower;
            } else if (arg == "--help" || arg == "-h") {
                PrintUsage();
                return 0;
            } else {
                std::cerr << "KiteCooker error: Unknown import option '" << arg << "'\n";
                return 2;
            }
        }

        if (req.ProjectPath.empty() || req.SourcePath.empty()) {
            std::cerr << "KiteCooker error: 'import' requires --project <path.kiteproj> and --source <file_or_dir>\n";
            return 2;
        }

        if (format == "json") {
            Kite::Log::SetCoreLevel(Kite::LogLevel::Off);
            Kite::Log::SetClientLevel(Kite::LogLevel::Off);
        }

        const Kite::AssetImportResult res = Kite::AssetImporter::Import(req);
        if (format == "json") {
            std::cout << res.FormatJsonV1() << "\n";
        } else if (res.Success) {
            std::cout << res.FormatText();
        } else {
            std::cerr << res.FormatText();
        }
        return res.Success ? 0 : 1;
    }

} // namespace

int main(int argc, char** argv) {
    try {
        Kite::Log::Init();

        if (argc <= 1) {
            PrintUsage();
            return 2;
        }

        const std::string cmd = argv[1];
        if (cmd == "--help" || cmd == "-h" || cmd == "help") {
            PrintUsage();
            return 0;
        }
        if (cmd == "--version") {
            std::cout << "KiteCooker 0.1.0 (M21)\n";
            return 0;
        }

        std::vector<std::string> subArgs;
        for (int i = 2; i < argc; ++i) {
            subArgs.emplace_back(argv[i]);
        }

        if (cmd == "pack") {
            return HandlePack(subArgs);
        }
        if (cmd == "lint") {
            return HandleLint(subArgs);
        }
        if (cmd == "import") {
            return HandleImport(subArgs);
        }

        std::cerr << "KiteCooker error: Unknown command '" << cmd << "'\n";
        PrintUsage();
        return 2;
    } catch (const std::exception& ex) {
        std::cerr << "KiteCooker internal error: " << ex.what() << "\n";
        return 3;
    }
}
