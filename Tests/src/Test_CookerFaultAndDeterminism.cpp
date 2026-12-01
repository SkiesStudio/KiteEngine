#include <Kite/AssetLinter.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/DerivedCacheStore.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Package.hpp>
#include <Kite/Path.hpp>
#include <Kite/ProjectCooker.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#define FD_CHECK(cond, msg)                                                            \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::cerr << "[FAULT/DET FAIL] " << (msg) << " (" << __FILE__ << ":"       \
                      << __LINE__ << ")\n";                                            \
            return false;                                                              \
        }                                                                              \
    } while (0)

namespace {

    struct ScopedTempDir {
        std::filesystem::path PrevAssetDir;
        std::filesystem::path Root;

        explicit ScopedTempDir(const std::string& tag)
            : PrevAssetDir(Kite::FileSystem::GetAssetDirectory()) {
            const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
            Root = std::filesystem::temp_directory_path() / (tag + "_" + std::to_string(tick));
            std::filesystem::create_directories(Root);
        }

        ~ScopedTempDir() {
            Kite::FileSystem::UnmountPackage();
            Kite::FileSystem::SetAssetDirectory(PrevAssetDir);
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    struct JobGuard {
        explicit JobGuard(uint32_t threads = 2u) { Kite::JobSystem::Init(threads); }
        ~JobGuard() { Kite::JobSystem::Shutdown(); }
    };

    struct ProcessResult {
        bool Launched = false;
        int ExitCode = -1;
        std::string StdOut;
        std::string StdErr;
    };

    std::wstring QuoteArgW(const std::wstring& arg) {
        if (arg.find_first_of(L" \t\"") == std::wstring::npos && !arg.empty()) {
            return arg;
        }
        std::wstring out = L"\"";
        for (wchar_t c : arg) {
            if (c == L'"') out += L"\\\"";
            else out += c;
        }
        out += L"\"";
        return out;
    }

    ProcessResult RunProcess(const std::filesystem::path& exe,
                             const std::vector<std::string>& args,
                             const std::filesystem::path& cwd) {
        ProcessResult res;
#ifdef _WIN32
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;

        HANDLE outRead = nullptr, outWrite = nullptr;
        HANDLE errRead = nullptr, errWrite = nullptr;
        if (!CreatePipe(&outRead, &outWrite, &sa, 0)) return res;
        if (!CreatePipe(&errRead, &errWrite, &sa, 0)) {
            CloseHandle(outRead);
            CloseHandle(outWrite);
            return res;
        }
        SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(errRead, HANDLE_FLAG_INHERIT, 0);

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = outWrite;
        si.hStdError = errWrite;
        si.hStdInput = nullptr;

        std::wstring cmdLine = QuoteArgW(exe.wstring());
        for (const auto& a : args) {
            cmdLine += L" ";
            cmdLine += QuoteArgW(Kite::PathFromUtf8(a).wstring());
        }

        PROCESS_INFORMATION pi{};
        const std::wstring cwdW = cwd.empty() ? std::filesystem::current_path().wstring() : cwd.wstring();
        std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
        cmdBuf.push_back(L'\0');

        BOOL ok = CreateProcessW(
            exe.wstring().c_str(),
            cmdBuf.data(),
            nullptr,
            nullptr,
            TRUE,
            CREATE_NO_WINDOW,
            nullptr,
            cwdW.c_str(),
            &si,
            &pi);
        CloseHandle(outWrite);
        CloseHandle(errWrite);
        if (!ok) {
            CloseHandle(outRead);
            CloseHandle(errRead);
            return res;
        }

        res.Launched = true;
        auto drainPipe = [](HANDLE h, std::string& dst) {
            char buffer[4096];
            DWORD bytesRead = 0;
            while (ReadFile(h, buffer, sizeof(buffer), &bytesRead, nullptr) && bytesRead > 0) {
                dst.append(buffer, bytesRead);
            }
        };
        drainPipe(outRead, res.StdOut);
        drainPipe(errRead, res.StdErr);
        CloseHandle(outRead);
        CloseHandle(errRead);

        WaitForSingleObject(pi.hProcess, 60000);
        DWORD exitCode = 1;
        GetExitCodeProcess(pi.hProcess, &exitCode);
        res.ExitCode = static_cast<int>(exitCode);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
#endif
        return res;
    }

    bool WriteValidTga(const std::filesystem::path& path, uint16_t width, uint16_t height,
                       uint8_t r = 64, uint8_t g = 180, uint8_t b = 220, uint8_t a = 255) {
        std::vector<uint8_t> bytes(18 + static_cast<size_t>(width) * height * 4, 0);
        bytes[2] = 2; // uncompressed RGBA TGA
        bytes[12] = static_cast<uint8_t>(width & 0xFF);
        bytes[13] = static_cast<uint8_t>((width >> 8) & 0xFF);
        bytes[14] = static_cast<uint8_t>(height & 0xFF);
        bytes[15] = static_cast<uint8_t>((height >> 8) & 0xFF);
        bytes[16] = 32;
        bytes[17] = 8;
        for (size_t i = 0; i < static_cast<size_t>(width) * height; ++i) {
            bytes[18 + i * 4 + 0] = b;
            bytes[18 + i * 4 + 1] = g;
            bytes[18 + i * 4 + 2] = r;
            bytes[18 + i * 4 + 3] = a;
        }
        return Kite::FileSystem::WriteBinaryFileAtomically(path, bytes.data(), bytes.size());
    }

    bool CopyDirectoryRecursiveClean(const std::filesystem::path& src, const std::filesystem::path& dst) {
        std::error_code ec;
        std::filesystem::remove_all(dst, ec);
        std::filesystem::create_directories(dst, ec);
        if (ec) return false;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(src)) {
            const auto rel = std::filesystem::relative(entry.path(), src);
            const auto norm = rel.generic_string();
            if (norm.rfind("Intermediate", 0) == 0 || norm.rfind("Export", 0) == 0) continue;
            const auto target = dst / rel;
            if (entry.is_directory()) {
                std::filesystem::create_directories(target, ec);
            } else if (entry.is_regular_file()) {
                std::filesystem::create_directories(target.parent_path(), ec);
                std::filesystem::copy_file(entry.path(), target, std::filesystem::copy_options::overwrite_existing, ec);
            }
            if (ec) return false;
        }
        return true;
    }

    void WriteBaseValidProject(const std::filesystem::path& root,
                               uint32_t shipMaxTex = 64,
                               bool shipRejectOversized = true) {
        using namespace Kite;
        const auto assets = root / "assets";
        std::filesystem::create_directories(assets / "scenes");
        std::filesystem::create_directories(assets / "prefabs");
        std::filesystem::create_directories(assets / "materials");
        std::filesystem::create_directories(assets / "textures");
        std::filesystem::create_directories(assets / "meshes");
        std::filesystem::create_directories(assets / "ui");
        std::filesystem::create_directories(assets / "fonts");

        FileSystem::WriteTextFile(root / "Game.kiteproj",
            "Project:\n"
            "  SchemaVersion: 2\n"
            "  Name: FaultDetGame\n"
            "  AssetDirectory: assets\n"
            "  StartScene: scenes/Start.kitescene\n"
            "  RHIBackend: Direct3D12\n"
            "  DefaultCookProfile: Shipping\n"
            "  CookProfiles:\n"
            "    - Name: Development\n"
            "      MaxTextureResolution: 2048\n"
            "      TextureCompressionPolicy: BCn\n"
            "      CompressionLevel: 3\n"
            "      RejectOversizedTextures: false\n"
            "    - Name: Shipping\n"
            "      MaxTextureResolution: " + std::to_string(shipMaxTex) + "\n"
            "      TextureCompressionPolicy: BCn\n"
            "      CompressionLevel: 9\n"
            "      RejectOversizedTextures: " + std::string(shipRejectOversized ? "true" : "false") + "\n");

        WriteValidTga(assets / "textures" / "albedo.tga", 16, 16);

        FileSystem::WriteTextFile(assets / "meshes" / "tri.kitemesh",
            "Mesh {\n"
            "  name: \"SampleTri\"\n"
            "  vertices: [[0,0,0], [1,0,0], [0,1,0]]\n"
            "  normals: [[0,0,1], [0,0,1], [0,0,1]]\n"
            "  uvs: [[0,0], [1,0], [0,1]]\n"
            "  indices: [0, 1, 2]\n"
            "}\n");

        FileSystem::WriteTextFile(assets / "materials" / "M_Prop.kiteasset",
            "# KiteFileIdentity: 1 3001\n"
            "Material {\n"
            "  schemaVersion: 1\n"
            "  name: \"M_Prop\"\n"
            "  albedoMap: \"textures/albedo.tga\"\n"
            "}\n");

        FileSystem::WriteTextFile(assets / "prefabs" / "BaseProp.kiteasset",
            "# KiteFileIdentity: 1 6001\n"
            "Prefab {\n"
            "  schemaVersion: 1\n"
            "  name: \"BaseProp\"\n"
            "  rootNodeUUID: 1\n"
            "  Node {\n"
            "    nodeUUID: 1\n"
            "    parentUUID: 0\n"
            "    tag: \"PropRoot\"\n"
            "    Component {\n"
            "      type: \"MaterialComponent\"\n"
            "      Property { path: \"AssetPath\" kind: \"string\" value: \"materials/M_Prop.kiteasset\" }\n"
            "    }\n"
            "    Component {\n"
            "      type: \"MeshInstance3D\"\n"
            "      Property { path: \"AssetPath\" kind: \"string\" value: \"meshes/tri.kitemesh\" }\n"
            "    }\n"
            "  }\n"
            "}\n");

        FileSystem::WriteTextFile(assets / "scenes" / "Start.kitescene",
            "# KiteFileIdentity: 1 1001\n"
            "Scene: Start\n"
            "Entities:\n"
            "  - Entity: 100\n"
            "    TagComponent:\n"
            "      Tag: PropInstance\n"
            "    TransformComponent:\n"
            "      Translation: [0, 0, 0]\n"
            "      Rotation: [1, 0, 0, 0]\n"
            "      Scale: [1, 1, 1]\n"
            "    PrefabInstanceComponent:\n"
            "      SourceUUID: 6001\n"
            "      SourceAssetPath: prefabs/BaseProp.kiteasset\n"
            "      InstanceNodeUUID: 1\n"
            "      IsRoot: true\n");
    }

    // 1. Broken & cyclic prefab variants
    bool TestBrokenAndCyclicPrefabVariants() {
        using namespace Kite;
        const std::filesystem::path cooker = KITE_COOKER_EXE;

        // 1A. Cyclic prefab variants A -> B -> A
        {
            ScopedTempDir sandbox("kite_fd_prefab_cycle");
            WriteBaseValidProject(sandbox.Root);
            const auto assets = sandbox.Root / "assets";
            FileSystem::WriteTextFile(assets / "prefabs" / "A.kiteasset",
                "# KiteFileIdentity: 1 7001\nPrefab {\n  schemaVersion: 1\n  name: \"A\"\n  basePrefabRef: \"prefabs/B.kiteasset\"\n}\n");
            FileSystem::WriteTextFile(assets / "prefabs" / "B.kiteasset",
                "# KiteFileIdentity: 1 7002\nPrefab {\n  schemaVersion: 1\n  name: \"B\"\n  basePrefabRef: \"prefabs/A.kiteasset\"\n}\n");
            FileSystem::WriteTextFile(assets / "scenes" / "Start.kitescene",
                "# KiteFileIdentity: 1 1001\nScene: Start\nEntities:\n  - Entity: 10\n    PrefabInstanceComponent:\n      SourceUUID: 7001\n      SourceAssetPath: prefabs/A.kiteasset\n      InstanceNodeUUID: 1\n      IsRoot: true\n");

            const auto lintRes = RunProcess(cooker, { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--format", "json" }, sandbox.Root);
            FD_CHECK(lintRes.Launched && lintRes.ExitCode == 1 && lintRes.StdOut.find("LINT_PREFAB_CYCLE") != std::string::npos,
                     "Cyclic prefab variant triggers LINT_PREFAB_CYCLE and exit 1");

            const auto outDir = sandbox.Root / "Export";
            const auto packRes = RunProcess(cooker, { "pack", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--output", PathToUtf8(outDir), "--no-verify-runtime" }, sandbox.Root);
            FD_CHECK(packRes.Launched && packRes.ExitCode == 1 && !std::filesystem::exists(outDir),
                     "Cyclic prefab variant blocks KiteCooker pack cleanly with exit 1");
        }

        // 1B. Broken prefab variant referencing missing base prefab
        {
            ScopedTempDir sandbox("kite_fd_prefab_broken");
            WriteBaseValidProject(sandbox.Root);
            const auto assets = sandbox.Root / "assets";
            FileSystem::WriteTextFile(assets / "prefabs" / "Variant.kiteasset",
                "# KiteFileIdentity: 1 7003\nPrefab {\n  schemaVersion: 1\n  name: \"Variant\"\n  basePrefabRef: \"prefabs/MissingBase.kiteasset\"\n}\n");
            FileSystem::WriteTextFile(assets / "scenes" / "Start.kitescene",
                "# KiteFileIdentity: 1 1001\nScene: Start\nEntities:\n  - Entity: 10\n    PrefabInstanceComponent:\n      SourceUUID: 7003\n      SourceAssetPath: prefabs/Variant.kiteasset\n      InstanceNodeUUID: 1\n      IsRoot: true\n");

            const auto lintRes = RunProcess(cooker, { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--format", "json" }, sandbox.Root);
            FD_CHECK(lintRes.Launched && lintRes.ExitCode == 1 && lintRes.StdOut.find("LINT_MISSING_REQUIRED") != std::string::npos,
                     "Broken prefab variant triggers LINT_MISSING_REQUIRED and exit 1");

            const auto outDir = sandbox.Root / "Export";
            const auto packRes = RunProcess(cooker, { "pack", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--output", PathToUtf8(outDir), "--no-verify-runtime" }, sandbox.Root);
            FD_CHECK(packRes.Launched && packRes.ExitCode == 1 && !std::filesystem::exists(outDir),
                     "Broken prefab variant blocks KiteCooker pack cleanly with exit 1");
        }
        return true;
    }

    // 2. Missing required vs optional fallback references
    bool TestMissingRequiredVsOptionalRefs() {
        using namespace Kite;
        const std::filesystem::path cooker = KITE_COOKER_EXE;

        // 2A. Missing required canvas texture
        {
            ScopedTempDir sandbox("kite_fd_req_ref");
            WriteBaseValidProject(sandbox.Root);
            const auto assets = sandbox.Root / "assets";
            FileSystem::WriteTextFile(assets / "ui" / "HUD.kiteasset",
                "# KiteFileIdentity: 1 8001\nCanvas {\n  id: \"hud\"\n  Image {\n    id: \"req_img\"\n    texture: \"textures/missing_req.png\"\n  }\n}\n");
            FileSystem::WriteTextFile(assets / "scenes" / "Start.kitescene",
                "# KiteFileIdentity: 1 1001\nScene: Start\nEntities:\n  - Entity: 10\n    UICanvasComponent:\n      AssetPath: ui/HUD.kiteasset\n");

            const auto lintRes = RunProcess(cooker, { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--format", "json" }, sandbox.Root);
            FD_CHECK(lintRes.Launched && lintRes.ExitCode == 1 && lintRes.StdOut.find("LINT_MISSING_REQUIRED") != std::string::npos,
                     "Missing required Canvas ref fails lint with exit 1");
        }

        // 2B. Missing optional fallback ref warns (exit 0), --warnings-as-errors fails (exit 1)
        {
            ScopedTempDir sandbox("kite_fd_opt_ref");
            WriteBaseValidProject(sandbox.Root);
            const auto assets = sandbox.Root / "assets";
            FileSystem::WriteTextFile(assets / "ui" / "HUD.kiteasset",
                "# KiteFileIdentity: 1 8001\nCanvas {\n  id: \"hud\"\n  Image {\n    id: \"opt_img\"\n    texture: \"textures/missing_opt.png\"\n    optional: true\n  }\n}\n");
            FileSystem::WriteTextFile(assets / "scenes" / "Start.kitescene",
                "# KiteFileIdentity: 1 1001\nScene: Start\nEntities:\n  - Entity: 10\n    UICanvasComponent:\n      AssetPath: ui/HUD.kiteasset\n");

            const auto warnRes = RunProcess(cooker, { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--format", "json" }, sandbox.Root);
            FD_CHECK(warnRes.Launched && warnRes.ExitCode == 0 &&
                     warnRes.StdOut.find("\"status\":\"pass\"") != std::string::npos &&
                     warnRes.StdOut.find("\"errorCount\":0") != std::string::npos &&
                     warnRes.StdOut.find("\"warningCount\":1") != std::string::npos &&
                     warnRes.StdOut.find("LINT_MISSING_OPTIONAL_REF") != std::string::npos,
                     "Missing optional fallback ref emits warning cleanly with exit 0");

            const auto strictRes = RunProcess(cooker, { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--warnings-as-errors", "--format", "json" }, sandbox.Root);
            FD_CHECK(strictRes.Launched && strictRes.ExitCode == 1 &&
                     strictRes.StdOut.find("\"status\":\"fail\"") != std::string::npos,
                     "Missing optional fallback ref fails under --warnings-as-errors (exit 1)");
        }
        return true;
    }

    // 3. Conflicting raw texture color spaces
    bool TestConflictingTextureColorSpaces() {
        using namespace Kite;
        const std::filesystem::path cooker = KITE_COOKER_EXE;
        ScopedTempDir sandbox("kite_fd_tex_conflict");
        WriteBaseValidProject(sandbox.Root);

        FileSystem::WriteTextFile(sandbox.Root / "assets" / "materials" / "M_Prop.kiteasset",
            "# KiteFileIdentity: 1 3001\n"
            "Material {\n"
            "  schemaVersion: 1\n"
            "  name: \"M_Prop\"\n"
            "  albedoMap: \"textures/albedo.tga\"\n"
            "  normalMap: \"textures/albedo.tga\"\n"
            "}\n");

        const auto lintRes = RunProcess(cooker, { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--format", "json" }, sandbox.Root);
        FD_CHECK(lintRes.Launched && lintRes.ExitCode == 1 && lintRes.StdOut.find("LINT_CONFLICTING_TEXTURE_USAGE") != std::string::npos,
                 "Conflicting raw texture color spaces fail lint with LINT_CONFLICTING_TEXTURE_USAGE");

        const auto outDir = sandbox.Root / "Export";
        const auto packRes = RunProcess(cooker, { "pack", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--output", PathToUtf8(outDir), "--no-verify-runtime" }, sandbox.Root);
        FD_CHECK(packRes.Launched && packRes.ExitCode == 1 && !std::filesystem::exists(outDir),
                 "Conflicting raw texture color spaces block KiteCooker pack");
        return true;
    }

    // 4. Oversized & corrupt textures per Shipping profile
    bool TestOversizedAndCorruptTextures() {
        using namespace Kite;
        const std::filesystem::path cooker = KITE_COOKER_EXE;

        // 4A. Oversized (128x128 > Shipping MaxTextureResolution 64 with RejectOversizedTextures=true)
        {
            ScopedTempDir sandbox("kite_fd_oversized_tex");
            WriteBaseValidProject(sandbox.Root, 64, true);
            FD_CHECK(WriteValidTga(sandbox.Root / "assets" / "textures" / "albedo.tga", 128, 128), "Wrote 128x128 TGA");

            const auto lintRes = RunProcess(cooker, { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--profile", "Shipping", "--format", "json" }, sandbox.Root);
            FD_CHECK(lintRes.Launched && lintRes.ExitCode == 1 && lintRes.StdOut.find("LINT_INVALID_PROFILE_TEXTURE") != std::string::npos,
                     "Shipping profile rejects oversized 128x128 texture with LINT_INVALID_PROFILE_TEXTURE");

            const auto outDir = sandbox.Root / "Export";
            const auto packRes = RunProcess(cooker, { "pack", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--profile", "Shipping", "--output", PathToUtf8(outDir), "--no-verify-runtime" }, sandbox.Root);
            FD_CHECK(packRes.Launched && packRes.ExitCode == 1 && !std::filesystem::exists(outDir),
                     "Shipping profile blocks KiteCooker pack on oversized texture");
        }

        // 4B. Corrupt image bytes
        {
            ScopedTempDir sandbox("kite_fd_corrupt_tex");
            WriteBaseValidProject(sandbox.Root, 64, true);
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "textures" / "albedo.tga", "NOT_A_VALID_IMAGE_HEADER_BYTES");

            const auto lintRes = RunProcess(cooker, { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--profile", "Shipping", "--format", "json" }, sandbox.Root);
            FD_CHECK(lintRes.Launched && lintRes.ExitCode == 1 && lintRes.StdOut.find("LINT_INVALID_PROFILE_TEXTURE") != std::string::npos,
                     "Corrupt texture header fails lint cleanly with exit 1");

            const auto outDir = sandbox.Root / "Export";
            const auto packRes = RunProcess(cooker, { "pack", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--profile", "Shipping", "--output", PathToUtf8(outDir), "--no-verify-runtime" }, sandbox.Root);
            FD_CHECK(packRes.Launched && packRes.ExitCode == 1 && !std::filesystem::exists(outDir),
                     "Corrupt texture header blocks KiteCooker pack cleanly with exit 1");
        }
        return true;
    }

    // 5. Corrupt DerivedCacheStore auto-recovery
    bool TestCorruptDerivedCacheAutoRecovery() {
        using namespace Kite;
        ScopedTempDir sandbox("kite_fd_cache_recover");
        WriteBaseValidProject(sandbox.Root);
        FileSystem::SetAssetDirectory(sandbox.Root / "assets");

        const auto cacheDir = sandbox.Root / "Intermediate" / "DerivedCache";
        const auto exp1 = sandbox.Root / "Export1";
        const auto exp2 = sandbox.Root / "Export2";

        CookSettings cook;
        cook.ProjectPath = sandbox.Root / "Game.kiteproj";
        cook.AssetDirectory = sandbox.Root / "assets";
        cook.OutputDirectory = exp1;
        cook.Profile = CookProfile::Shipping;
        cook.BakeMeshesToBinary = true;
        cook.CookTextures = true;
        cook.StripRawCookedTextures = true;
        cook.IncludeShaders = false;
        cook.PrewarmShaders = false;
        cook.CopyExecutables = false;
        cook.EnableDerivedCache = true;
        cook.DerivedCacheDirectory = cacheDir;
        cook.RunAssetLintPreflight = true;

        const CookResult r1 = ProjectCooker::CookProject(cook);
        FD_CHECK(r1.Success && r1.VerifiedPackageIntegrity && !r1.PackageSHA256.empty(),
                 ("Initial clean cook succeeded: " + r1.ErrorMessage).c_str());

        size_t corruptedFiles = 0;
        const std::vector<uint8_t> garbage = { 0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04 };
        for (const auto& entry : std::filesystem::recursive_directory_iterator(cacheDir)) {
            if (!entry.is_regular_file()) continue;
            FD_CHECK(FileSystem::WriteBinaryFileAtomically(entry.path(), garbage.data(), garbage.size()),
                     "Overwrote DerivedCache entry with corrupt payload");
            ++corruptedFiles;
        }
        FD_CHECK(corruptedFiles > 0, "At least 1 DerivedCache entry existed to corrupt");

        cook.OutputDirectory = exp2;
        const CookResult r2 = ProjectCooker::CookProject(cook);
        FD_CHECK(r2.Success && r2.VerifiedPackageIntegrity,
                 ("Re-cook recovered automatically from corrupt DerivedCache: " + r2.ErrorMessage).c_str());
        FD_CHECK(r2.PackageSHA256 == r1.PackageSHA256,
                 "Recovered Data.kitepak SHA-256 is bit-identical to initial clean cook");

        Package pkg;
        FD_CHECK(pkg.Open(r2.PackagePath) && pkg.VerifyIntegrity(),
                 "Recovered Data.kitepak passes full Package::VerifyIntegrity");
        pkg.Close();
        return true;
    }

    // 6. Truncated & tampered Data.kitepak hard rejection
    bool TestTruncatedAndTamperedPakRejection() {
        using namespace Kite;
        ScopedTempDir sandbox("kite_fd_bad_pak");
        WriteBaseValidProject(sandbox.Root);
        FileSystem::SetAssetDirectory(sandbox.Root / "assets");

        const auto goodDir = sandbox.Root / "GoodExport";
        CookSettings cook;
        cook.ProjectPath = sandbox.Root / "Game.kiteproj";
        cook.AssetDirectory = sandbox.Root / "assets";
        cook.OutputDirectory = goodDir;
        cook.Profile = CookProfile::Shipping;
        cook.BakeMeshesToBinary = true;
        cook.CookTextures = true;
        cook.StripRawCookedTextures = true;
        cook.IncludeShaders = false;
        cook.PrewarmShaders = false;
        cook.ShaderDirectory = KITE_SHADER_DIR;
        cook.ExecutableDirectory = KITE_RUNTIME_DIR;
        cook.CopyExecutables = true;
        cook.RequireScriptsDll = false;
        cook.EnableDerivedCache = false;
        cook.RunAssetLintPreflight = true;

        const CookResult res = ProjectCooker::CookProject(cook);
        FD_CHECK(res.Success && res.VerifiedPackageIntegrity && res.VerifiedRuntimeContent,
                 ("Baseline package + KiteRuntime export succeeded: " + res.ErrorMessage).c_str());

        uint64_t scenePayloadOffset = 0;
        {
            Package pkg;
            FD_CHECK(pkg.Open(goodDir / "Data.kitepak") && pkg.VerifyIntegrity(), "Good Data.kitepak verifies");
            const PackageEntry* sceneEntry = pkg.GetEntry("scenes/Start.kitescene");
            FD_CHECK(sceneEntry != nullptr && sceneEntry->CompressedSize > 8u, "Found scenes/Start.kitescene entry in package");
            scenePayloadOffset = sceneEntry->Offset + 4u;
            pkg.Close();
        }

        const auto goodPreflight = RunProcess(goodDir / "KiteRuntime.exe", { "--check-content" }, goodDir);
        FD_CHECK(goodPreflight.Launched && goodPreflight.ExitCode == 0,
                 "Valid Data.kitepak passes detached KiteRuntime --check-content");

        // 6A. Truncate Data.kitepak
        const auto truncDir = sandbox.Root / "TruncExport";
        FD_CHECK(CopyDirectoryRecursiveClean(goodDir, truncDir), "Copied GoodExport -> TruncExport");
        {
            const auto pakPath = truncDir / "Data.kitepak";
            const uint64_t origSize = std::filesystem::file_size(pakPath);
            FD_CHECK(origSize > 128u, "Package size sufficient for truncation");
            std::filesystem::resize_file(pakPath, origSize - 64u);

            Package badPkg;
            const bool opened = badPkg.Open(pakPath);
            FD_CHECK(!opened || !badPkg.VerifyIntegrity(), "Truncated Data.kitepak rejected by Package::Open/VerifyIntegrity");
            badPkg.Close();
        }
        const auto truncPreflight = RunProcess(truncDir / "KiteRuntime.exe", { "--check-content" }, truncDir);
        FD_CHECK(truncPreflight.Launched && truncPreflight.ExitCode != 0,
                 "Truncated Data.kitepak causes detached KiteRuntime --check-content failure");

        // 6B. Tamper payload byte inside Data.kitepak
        const auto tamperDir = sandbox.Root / "TamperExport";
        FD_CHECK(CopyDirectoryRecursiveClean(goodDir, tamperDir), "Copied GoodExport -> TamperExport");
        {
            const auto pakPath = tamperDir / "Data.kitepak";
            std::fstream fs(pakPath, std::ios::binary | std::ios::in | std::ios::out);
            FD_CHECK(fs.is_open(), "Opened TamperExport/Data.kitepak for single-byte corruption");
            fs.seekg(static_cast<std::streamoff>(scenePayloadOffset));
            char b = 0;
            fs.read(&b, 1);
            FD_CHECK(fs.good(), "Read original payload byte");
            b = static_cast<char>(b ^ 0x5Au);
            fs.seekp(static_cast<std::streamoff>(scenePayloadOffset));
            fs.write(&b, 1);
            fs.flush();
            fs.close();

            Package badPkg;
            const bool opened = badPkg.Open(pakPath);
            FD_CHECK(!opened || !badPkg.VerifyIntegrity(), "Single-byte tampered Data.kitepak rejected by VerifyIntegrity");
            badPkg.Close();
        }
        const auto tamperPreflight = RunProcess(tamperDir / "KiteRuntime.exe", { "--check-content" }, tamperDir);
        FD_CHECK(tamperPreflight.Launched && tamperPreflight.ExitCode != 0,
                 "Single-byte tampered Data.kitepak causes detached KiteRuntime --check-content failure");
        return true;
    }

    // 7. Mid-publish failure preservation
    bool TestMidPublishFailurePreservation() {
        using namespace Kite;
        ScopedTempDir sandbox("kite_fd_midpublish");
        WriteBaseValidProject(sandbox.Root);
        FileSystem::SetAssetDirectory(sandbox.Root / "assets");

        const auto exportDir = sandbox.Root / "Export";
        CookSettings cook;
        cook.ProjectPath = sandbox.Root / "Game.kiteproj";
        cook.AssetDirectory = sandbox.Root / "assets";
        cook.OutputDirectory = exportDir;
        cook.Profile = CookProfile::Shipping;
        cook.BakeMeshesToBinary = true;
        cook.CookTextures = true;
        cook.StripRawCookedTextures = true;
        cook.IncludeShaders = false;
        cook.PrewarmShaders = false;
        cook.CopyExecutables = false;
        cook.EnableDerivedCache = false;
        cook.RunAssetLintPreflight = true;

        const CookResult r1 = ProjectCooker::CookProject(cook);
        FD_CHECK(r1.Success && std::filesystem::exists(r1.PackagePath) && std::filesystem::exists(r1.ReceiptPath),
                 ("Initial Export succeeded: " + r1.ErrorMessage).c_str());

        const std::string pakShaV1 = SHA256Hasher::ComputeFile(exportDir / "Data.kitepak").ToHex();
        const std::string receiptShaV1 = SHA256Hasher::ComputeFile(exportDir / "ExportReceipt.json").ToHex();

        auto checkNoTempSiblings = [&]() {
            for (const auto& entry : std::filesystem::directory_iterator(sandbox.Root)) {
                const std::string name = entry.path().filename().string();
                if (name.rfind("Export.staging-", 0) == 0 || name.rfind("Export.previous-", 0) == 0) {
                    return false;
                }
            }
            return true;
        };

        // 7A. Lint preflight failure keeps prior export untouched
        FileSystem::WriteTextFile(sandbox.Root / "assets" / "materials" / "M_Prop.kiteasset",
            "# KiteFileIdentity: 1 3001\nMaterial {\n  schemaVersion: 1\n  name: \"M_Prop\"\n  albedoMap: \"textures/missing_v2.tga\"\n}\n");
        const CookResult rFailLint = ProjectCooker::CookProject(cook);
        FD_CHECK(!rFailLint.Success, "Lint failure aborts re-export cleanly");
        FD_CHECK(SHA256Hasher::ComputeFile(exportDir / "Data.kitepak").ToHex() == pakShaV1 &&
                 SHA256Hasher::ComputeFile(exportDir / "ExportReceipt.json").ToHex() == receiptShaV1 &&
                 checkNoTempSiblings(),
                 "Prior valid export and receipt remain intact after preflight failure");

        // 7B. Mid-staging cancellation preserves prior export and cleans staging dirs
        FileSystem::WriteTextFile(sandbox.Root / "assets" / "materials" / "M_Prop.kiteasset",
            "# KiteFileIdentity: 1 3001\nMaterial {\n  schemaVersion: 1\n  name: \"M_Prop\"\n  albedoMap: \"textures/albedo.tga\"\n}\n");
        std::atomic_bool cancel{ false };
        cook.CancelFlag = &cancel;
        bool triggeredCancel = false;
        const CookResult rCancel = ProjectCooker::CookProject(cook, [&](const std::string&, float progress) {
            if (progress > 0.0f) {
                triggeredCancel = true;
                cancel.store(true);
            }
        });
        FD_CHECK(triggeredCancel && !rCancel.Success && rCancel.Cancelled,
                 "Worker cancellation triggered mid-cook during staging");
        FD_CHECK(SHA256Hasher::ComputeFile(exportDir / "Data.kitepak").ToHex() == pakShaV1 &&
                 SHA256Hasher::ComputeFile(exportDir / "ExportReceipt.json").ToHex() == receiptShaV1 &&
                 checkNoTempSiblings(),
                 "Prior valid export and receipt remain intact with zero leftover staging/previous directories");
        return true;
    }

    // 8. Two independent clean cooks -> bit-identical Data.kitepak SHA-256
    bool TestCleanRecookBitwiseDeterminism() {
        using namespace Kite;
        const std::filesystem::path fixtureSrc =
            std::filesystem::path(KITE_TEST_SOURCE_DIR) / "Tests/Fixtures/M21/IntegratedShowcase";
        FD_CHECK(std::filesystem::is_directory(fixtureSrc), "M21 IntegratedShowcase fixture directory exists");

        // 8A. IntegratedShowcase Shipping cook (meshes + BCn textures + CookManifest + shaders) across two clean trees
        {
            ScopedTempDir sandboxA("kite_fd_det_a");
            ScopedTempDir sandboxB("kite_fd_det_b");
            FD_CHECK(CopyDirectoryRecursiveClean(fixtureSrc, sandboxA.Root / "proj"), "Copied fixture to cleanA");
            FD_CHECK(CopyDirectoryRecursiveClean(fixtureSrc, sandboxB.Root / "proj"), "Copied fixture to cleanB");

            auto runIntegratedCook = [&](const std::filesystem::path& root, CookResult& outRes) -> bool {
                FileSystem::UnmountPackage();
                FileSystem::SetAssetDirectory(root / "proj/assets");
                CookSettings cook;
                cook.ProjectPath = root / "proj/M21_IntegratedShowcase.kiteproj";
                cook.AssetDirectory = root / "proj/assets";
                cook.OutputDirectory = root / "Export";
                cook.Profile = CookProfile::Shipping;
                cook.TargetBackends = "dx12,vulkan";
                cook.BakeMeshesToBinary = true;
                cook.CookTextures = true;
                cook.StripRawCookedTextures = true;
                cook.IncludeShaders = true;
                cook.PrewarmShaders = false;
                cook.ShaderDirectory = KITE_SHADER_DIR;
                cook.CopyExecutables = false;
                cook.EnableDerivedCache = true;
                cook.DerivedCacheDirectory = root / "Intermediate/DerivedCache";
                cook.RunAssetLintPreflight = true;
                outRes = ProjectCooker::CookProject(cook);
                return outRes.Success && outRes.VerifiedPackageIntegrity;
            };

            CookResult rA, rB;
            FD_CHECK(runIntegratedCook(sandboxA.Root, rA), ("Clean cook A failed: " + rA.ErrorMessage).c_str());
            FD_CHECK(runIntegratedCook(sandboxB.Root, rB), ("Clean cook B failed: " + rB.ErrorMessage).c_str());

            const std::string fileShaA = SHA256Hasher::ComputeFile(rA.PackagePath).ToHex();
            const std::string fileShaB = SHA256Hasher::ComputeFile(rB.PackagePath).ToHex();
            std::cout << "  [Determinism Integrated] sizeA=" << rA.PackageSizeBytes
                      << " sizeB=" << rB.PackageSizeBytes
                      << " shaA=" << fileShaA << "\n";
            FD_CHECK(!fileShaA.empty() && rA.PackageSHA256 == rB.PackageSHA256 && fileShaA == fileShaB &&
                     rA.PackageSizeBytes == rB.PackageSizeBytes && rA.PackageEntryCount == rB.PackageEntryCount,
                     "Two independent clean IntegratedShowcase cooks produced bit-identical Data.kitepak SHA-256");
        }

        // 8B. Prewarmed DXIL shader determinism across two completely clean sandboxes (no shared DerivedCache)
        {
            ScopedTempDir sandboxA("kite_fd_shdr_det_a");
            ScopedTempDir sandboxB("kite_fd_shdr_det_b");
            WriteBaseValidProject(sandboxA.Root / "proj");
            WriteBaseValidProject(sandboxB.Root / "proj");

            auto runShaderCook = [&](const std::filesystem::path& root, CookResult& outRes) -> bool {
                FileSystem::UnmountPackage();
                FileSystem::SetAssetDirectory(root / "proj/assets");
                CookSettings cook;
                cook.ProjectPath = root / "proj/Game.kiteproj";
                cook.AssetDirectory = root / "proj/assets";
                cook.OutputDirectory = root / "Export";
                cook.Profile = CookProfile::Shipping;
                cook.TargetBackends = "dx12";
                cook.BakeMeshesToBinary = true;
                cook.CookTextures = true;
                cook.StripRawCookedTextures = true;
                cook.IncludeShaders = true;
                cook.PrewarmShaders = true;
                cook.ShaderDirectory = KITE_SHADER_DIR;
                cook.CopyExecutables = false;
                cook.EnableDerivedCache = true;
                cook.DerivedCacheDirectory = root / "Intermediate/DerivedCache";
                cook.RunAssetLintPreflight = true;
                outRes = ProjectCooker::CookProject(cook);
                return outRes.Success && outRes.VerifiedPackageIntegrity && outRes.ShadersPrewarmed > 0;
            };

            CookResult rA, rB;
            FD_CHECK(runShaderCook(sandboxA.Root, rA), ("Clean DX12 prewarm cook A failed: " + rA.ErrorMessage).c_str());
            FD_CHECK(runShaderCook(sandboxB.Root, rB), ("Clean DX12 prewarm cook B failed: " + rB.ErrorMessage).c_str());

            const std::string fileShaA = SHA256Hasher::ComputeFile(rA.PackagePath).ToHex();
            const std::string fileShaB = SHA256Hasher::ComputeFile(rB.PackagePath).ToHex();
            std::cout << "  [Determinism Prewarm+DX12] shaders=" << rA.ShadersPrewarmed
                      << " size=" << rA.PackageSizeBytes << " sha=" << fileShaA << "\n";
            FD_CHECK(rA.PackageSHA256 == rB.PackageSHA256 && fileShaA == fileShaB &&
                     rA.PackageSizeBytes == rB.PackageSizeBytes &&
                     rA.ShadersPrewarmed == rB.ShadersPrewarmed,
                     "Two independent clean cooks with DX12 shader prewarming produced bit-identical Data.kitepak SHA-256");
        }
        return true;
    }

} // namespace

int main() {
    Kite::Log::Init();
    JobGuard jobGuard(2u);

    bool ok = true;
    ok &= TestBrokenAndCyclicPrefabVariants();
    ok &= TestMissingRequiredVsOptionalRefs();
    ok &= TestConflictingTextureColorSpaces();
    ok &= TestOversizedAndCorruptTextures();
    ok &= TestCorruptDerivedCacheAutoRecovery();
    ok &= TestTruncatedAndTamperedPakRejection();
    ok &= TestMidPublishFailurePreservation();
    ok &= TestCleanRecookBitwiseDeterminism();

    if (!ok) {
        std::cerr << "CookerFaultAndDeterminismTests FAILED\n";
        return 1;
    }
    std::cout << "CookerFaultAndDeterminismTests PASSED\n";
    return 0;
}
