#include <Axle/AssetLinter.hpp>
#include <Axle/Log.hpp>
#include <Axle/Path.hpp>
#include <Axle/Project.hpp>
#include <Axle/ProjectCooker.hpp>
#include <Axle/ProjectSerializer.hpp>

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
            << "AxleCooker 0.1.0 (M21 Headless Asset & Project Cooker CLI)\n"
            << "Usage:\n"
            << "  AxleCooker --help | -h | help\n"
            << "  AxleCooker --version\n"
            << "  AxleCooker pack --project <path.axleproj> [options]\n"
            << "  AxleCooker lint --project <path.axleproj> [options]\n\n"
            << "Pack Options:\n"
            << "  --project <path>            Required path to .axleproj file\n"
            << "  --output <dir>              Output directory (default: <projectDir>/Export)\n"
            << "  --package <filename>        Package archive filename (default: Data.axlepak)\n"
            << "  --profile <Dev|Shipping>    Development or Shipping cook profile\n"
            << "  --backends <list>           Target shader backends (default: dx12,vulkan)\n"
            << "  --no-bake-meshes            Skip baking text .axle/.axlemesh into .axlebin\n"
            << "  --no-shaders                Skip bundling engine shader sources\n"
            << "  --no-prewarm-shaders        Skip offline DXIL/SPIR-V .axleshader prewarming\n"
            << "  --shaders-dir <dir>         Explicit shader directory\n"
            << "  --copy-executables          Copy standalone player binaries when available\n"
            << "  --executable-dir <dir>      Explicit executable directory for standalone binaries\n"
            << "  --require-scripts-dll       Require AxleScripts.dll alongside AxleRuntime.exe\n"
            << "  --no-verify-runtime         Skip staged AxleRuntime --check-content verification\n"
            << "  --no-lint                   Skip pre-cook AssetLinter preflight\n\n"
            << "Lint Options:\n"
            << "  --project <path>            Required path to .axleproj file\n"
            << "  --profile <name>            Target cook profile (Development, Shipping, or custom)\n"
            << "  --format <text|json>        Diagnostic output format (default: text)\n"
            << "  --engine-plugins <dir>      Optional Engine/Plugins root for overlay discovery\n"
            << "  --warnings-as-errors        Treat warnings as failures (exit 1)\n";
    }

    std::string ToLowerAscii(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return s;
    }

    bool ParseProfileArg(const std::string& raw, Axle::CookProfile& outProfile, std::string& outName) {
        const std::string lower = ToLowerAscii(raw);
        if (lower == "development" || lower == "dev") {
            outProfile = Axle::CookProfile::Development;
            outName = "Development";
            return true;
        }
        if (lower == "shipping" || lower == "ship") {
            outProfile = Axle::CookProfile::Shipping;
            outName = "Shipping";
            return true;
        }
        return false;
    }

    int HandlePack(const std::vector<std::string>& args) {
        Axle::CookSettings settings;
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
                    std::cerr << "AxleCooker error: Missing value for argument '" << flag << "'\n";
                    return false;
                }
                outVal = args[++i];
                return true;
            };

            if (arg == "--project") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                projectPath = Axle::PathFromUtf8(val);
            } else if (arg == "--output") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                outputDir = Axle::PathFromUtf8(val);
                hasOutputDir = true;
            } else if (arg == "--package") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                settings.PackageName = val;
            } else if (arg == "--profile") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                if (!ParseProfileArg(val, settings.Profile, profileName)) {
                    std::cerr << "AxleCooker error: Invalid --profile '" << val << "' (expected Development or Shipping)\n";
                    return 2;
                }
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
                settings.ShaderDirectory = Axle::PathFromUtf8(val);
            } else if (arg == "--copy-executables") {
                settings.CopyExecutables = true;
            } else if (arg == "--executable-dir") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                settings.ExecutableDirectory = Axle::PathFromUtf8(val);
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
                std::cerr << "AxleCooker error: Unknown pack option '" << arg << "'\n";
                return 2;
            }
        }

        if (projectPath.empty()) {
            std::cerr << "AxleCooker error: 'pack' requires --project <path.axleproj>\n";
            return 2;
        }

        std::error_code ec;
        if (!std::filesystem::is_regular_file(projectPath, ec)) {
            std::cerr << "AxleCooker error: Project file does not exist: " << Axle::PathToUtf8(projectPath) << "\n";
            return 2;
        }

        auto project = std::make_shared<Axle::Project>();
        Axle::ProjectSerializer serializer(project);
        if (!serializer.Deserialize(projectPath)) {
            std::cerr << "AxleCooker error: Failed to parse project file: " << Axle::PathToUtf8(projectPath) << "\n";
            return 2;
        }

        const auto canonicalProj = std::filesystem::weakly_canonical(projectPath, ec);
        if (!ec && !canonicalProj.empty()) projectPath = canonicalProj;
        const auto projectRoot = projectPath.parent_path();

        auto assetDir = project->GetConfig().AssetDirectory;
        if (assetDir.empty()) assetDir = "assets";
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
            return Axle::ProjectCooker::PackProject(settings);
        });
        const auto res = worker.get();

#ifdef _WIN32
        SetConsoleCtrlHandler(ConsoleCtrlCancelHandler, FALSE);
#endif

        if (res.Cancelled) {
            std::cerr << "AxleCooker pack CANCELLED [" << profileName << "]: " << res.ErrorMessage << "\n";
            return 1;
        }
        if (!res.Success) {
            std::cerr << "AxleCooker pack FAIL [" << profileName << "]: " << res.ErrorMessage << "\n";
            return 1;
        }

        std::cout << "AxleCooker pack PASS [" << profileName << "]: "
                  << Axle::PathToUtf8(res.PackagePath)
                  << " (" << res.TotalAssetsCooked << " assets, "
                  << res.ShadersPrewarmed << " shaders, "
                  << res.PackageSizeBytes << " bytes, receipt="
                  << Axle::PathToUtf8(res.ReceiptPath)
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
                    std::cerr << "AxleCooker error: Missing value for argument '" << flag << "'\n";
                    return false;
                }
                outVal = args[++i];
                return true;
            };

            if (arg == "--project") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                projectPath = Axle::PathFromUtf8(val);
            } else if (arg == "--profile") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                requestedProfile = val;
            } else if (arg == "--format") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                const std::string lower = ToLowerAscii(val);
                if (lower != "text" && lower != "json") {
                    std::cerr << "AxleCooker error: Invalid --format '" << val << "' (expected text or json)\n";
                    return 2;
                }
                format = lower;
            } else if (arg == "--engine-plugins") {
                std::string val;
                if (!needValue(arg, val)) return 2;
                enginePluginRoot = Axle::PathFromUtf8(val);
            } else if (arg == "--warnings-as-errors") {
                warningsAsErrors = true;
            } else if (arg == "--help" || arg == "-h") {
                PrintUsage();
                return 0;
            } else {
                std::cerr << "AxleCooker error: Unknown lint option '" << arg << "'\n";
                return 2;
            }
        }

        if (projectPath.empty()) {
            std::cerr << "AxleCooker error: 'lint' requires --project <path.axleproj>\n";
            return 2;
        }

        // Silence stdout logger output so --format json emits pure RFC 8259 JSON cleanly.
        if (auto& core = Axle::Log::GetCoreLogger()) core->set_level(spdlog::level::off);
        if (auto& client = Axle::Log::GetClientLogger()) client->set_level(spdlog::level::off);

        std::error_code ec;
        if (!std::filesystem::is_regular_file(projectPath, ec)) {
            std::cerr << "AxleCooker error: Project file does not exist: " << Axle::PathToUtf8(projectPath) << "\n";
            return 2;
        }

        auto project = std::make_shared<Axle::Project>();
        Axle::ProjectSerializer serializer(project);
        if (!serializer.Deserialize(projectPath)) {
            std::cerr << "AxleCooker error: Failed to parse project file: " << Axle::PathToUtf8(projectPath) << "\n";
            return 2;
        }

        if (!requestedProfile.empty()) {
            Axle::ProjectCookProfileConfig resolvedProfile{};
            std::string resolvedName;
            if (!Axle::AssetLinter::ResolveProfile(project->GetConfig(), requestedProfile, resolvedProfile, resolvedName)) {
                std::cerr << "AxleCooker error: Unknown --profile '" << requestedProfile
                          << "' (not defined in ProjectConfig CookProfiles)\n";
                return 2;
            }
        }

        Axle::AssetLintOptions lintOptions;
        lintOptions.ProfileName = requestedProfile;
        lintOptions.WarningsAsErrors = warningsAsErrors;
        lintOptions.ValidateTextures = true;
        lintOptions.GraphOptions.EnginePluginRoot = enginePluginRoot;

        const Axle::AssetLintReport report = Axle::AssetLinter::LintProject(projectPath, lintOptions);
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

} // namespace

int main(int argc, char** argv) {
    try {
        Axle::Log::Init();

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
            std::cout << "AxleCooker 0.1.0 (M21)\n";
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

        std::cerr << "AxleCooker error: Unknown command '" << cmd << "'\n";
        PrintUsage();
        return 2;
    } catch (const std::exception& ex) {
        std::cerr << "AxleCooker internal error: " << ex.what() << "\n";
        return 3;
    }
}
