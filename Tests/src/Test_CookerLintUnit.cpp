#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/AssetLinter.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/Path.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/VFXAssetCodec.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#define LINT_CHECK(cond, msg)                                                         \
    do {                                                                              \
        if (!(cond)) {                                                                \
            std::cerr << "[FAIL] " << (msg) << " (" << __FILE__ << ":" << __LINE__    \
                      << ")\n";                                                       \
            return false;                                                             \
        }                                                                             \
    } while (0)

namespace {

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const std::string& tag) {
            const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
            Root = std::filesystem::temp_directory_path() / (tag + "_" + std::to_string(tick));
            std::filesystem::create_directories(Root);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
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

    ProcessResult RunCookerProcess(const std::vector<std::string>& args,
                                   const std::filesystem::path& cwd) {
        ProcessResult res;
#ifdef _WIN32
        const std::filesystem::path exe = KITE_COOKER_EXE;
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

    bool WriteValidTga(const std::filesystem::path& path, uint16_t width, uint16_t height) {
        std::vector<uint8_t> bytes(18 + static_cast<size_t>(width) * height * 4, 0);
        std::fill(bytes.begin() + 18, bytes.end(), static_cast<uint8_t>(255));
        bytes[2] = 2; // uncompressed true-color image
        bytes[12] = static_cast<uint8_t>(width & 0xFF);
        bytes[13] = static_cast<uint8_t>((width >> 8) & 0xFF);
        bytes[14] = static_cast<uint8_t>(height & 0xFF);
        bytes[15] = static_cast<uint8_t>((height >> 8) & 0xFF);
        bytes[16] = 32; // 32 bpp
        bytes[17] = 8;  // 8 alpha bits
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return out.good();
    }

    void WriteBaseValidProject(const std::filesystem::path& root,
                               uint32_t devMaxRes = 2048,
                               bool devRejectOversized = false,
                               uint32_t shipMaxRes = 2048,
                               bool shipRejectOversized = false) {
        using namespace Kite;
        const auto assets = root / "assets";
        const auto scripts = root / "Scripts";
        std::filesystem::create_directories(assets / "scenes");
        std::filesystem::create_directories(assets / "materials");
        std::filesystem::create_directories(assets / "textures");
        std::filesystem::create_directories(assets / "prefabs");
        std::filesystem::create_directories(assets / "ui");
        std::filesystem::create_directories(assets / "vfx");
        std::filesystem::create_directories(scripts);

        std::string projYaml =
            "Project:\n"
            "  SchemaVersion: 2\n"
            "  Name: LintFixture\n"
            "  StartScene: scenes/Start.kitescene\n"
            "  AssetDirectory: assets\n"
            "  ScriptDirectory: Scripts\n"
            "  DefaultCookProfile: Development\n"
            "  CookProfiles:\n"
            "    - Name: Development\n"
            "      MaxTextureResolution: " + std::to_string(devMaxRes) + "\n"
            "      TextureCompressionPolicy: BCn\n"
            "      CompressionLevel: 3\n"
            "      RejectOversizedTextures: " + std::string(devRejectOversized ? "true" : "false") + "\n"
            "    - Name: Shipping\n"
            "      MaxTextureResolution: " + std::to_string(shipMaxRes) + "\n"
            "      TextureCompressionPolicy: BCn\n"
            "      CompressionLevel: 9\n"
            "      RejectOversizedTextures: " + std::string(shipRejectOversized ? "true" : "false") + "\n";
        FileSystem::WriteTextFile(root / "Game.kiteproj", projYaml);

        WriteValidTga(assets / "textures" / "albedo.tga", 8, 8);
        WriteValidTga(assets / "textures" / "normal.tga", 8, 8);
        WriteValidTga(assets / "textures" / "vfx_spark.tga", 8, 8);

        FileSystem::WriteTextFile(assets / "materials" / "M_Prop.kiteasset",
            "# KiteFileIdentity: 1 3001\n"
            "Material {\n"
            "  schemaVersion: 1\n"
            "  albedoMap: \"textures/albedo.tga\"\n"
            "  normalMap: \"textures/normal.tga\"\n"
            "}\n");

        ParticleEffectDefinition vfxDef;
        vfxDef.Name = "Spark";
        EmitterDefinition emitter;
        emitter.Id = "Main";
        emitter.Name = "Main";
        emitter.Resources.UseTexture = true;
        emitter.Resources.TexturePath = "textures/vfx_spark.tga";
        vfxDef.Emitters.push_back(emitter);
        VFXAssetCodec::SaveToFile((assets / "vfx" / "Spark.kiteasset").string(), vfxDef);

        FileSystem::WriteTextFile(assets / "ui" / "HUD.kiteasset",
            "# KiteFileIdentity: 1 4001\n"
            "Canvas {\n"
            "  id: \"root\"\n"
            "  Image { id: \"rtPrev\" texture: \"rt://minimap\" }\n"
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
            "      name: \"MaterialComponent\"\n"
            "      Property { path: \"AssetPath\" type: \"string\" value: \"materials/M_Prop.kiteasset\" }\n"
            "    }\n"
            "    Component {\n"
            "      name: \"VFXComponent\"\n"
            "      Property { path: \"EffectRef\" type: \"string\" value: \"vfx/Spark.kiteasset\" }\n"
            "    }\n"
            "    Component {\n"
            "      name: \"ScriptStackComponent\"\n"
            "      Property { path: \"Slots[0].ScriptName\" type: \"string\" value: \"PlayerScript\" }\n"
            "    }\n"
            "  }\n"
            "}\n");

        FileSystem::WriteTextFile(scripts / "PlayerScript.cpp",
            "class PlayerScript {};\n"
            "KITE_REGISTER_SCRIPT(PlayerScript)\n");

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
            "    SimulationPolicyComponent:\n"
            "      OptIn: true\n"
            "      AllowThrottle: true\n"
            "      TierOverride: Far\n"
            "      MaxDeferralTicks: 9\n"
            "      Priority: -3\n"
            "    PrefabInstanceComponent:\n"
            "      SourceUUID: 6001\n"
            "      SourceAssetPath: prefabs/BaseProp.kiteasset\n"
            "      InstanceNodeUUID: 1\n"
            "      IsRoot: true\n"
            "    UICanvasComponent:\n"
            "      AssetPath: ui/HUD.kiteasset\n");
    }

    bool TestPositiveAndDeterminism() {
        ScopedTempDir sandbox("kite_lint_pass");
        WriteBaseValidProject(sandbox.Root);
        const auto projPath = sandbox.Root / "Game.kiteproj";
        Kite::SceneData scene;
        LINT_CHECK(Kite::SceneDataDocument::Deserialize(Kite::FileSystem::ReadTextFile(
                   sandbox.Root / "assets/scenes/Start.kitescene"), scene), "Pure-CPU policy scene is loadable");
        auto actor = scene.GetEntityByUUID(Kite::UUID(100));
        LINT_CHECK(actor && actor.HasComponent<Kite::SimulationPolicyComponent>(), "Headless SceneData reads authored policy");
        const auto& policy = actor.GetComponent<Kite::SimulationPolicyComponent>();
        LINT_CHECK(policy.OptIn && policy.TierOverride == Kite::SimulationTierOverride::Far &&
                   policy.Priority == -3 && policy.MaxDeferralTicks == 9, "Headless policy values match scene input");
        Kite::SceneData resaved;
        LINT_CHECK(Kite::SceneDataDocument::Deserialize(Kite::SceneDataDocument::Serialize(scene), resaved),
                   "Cooker scene rewrite preserves a valid policy document");
        auto resavedActor = resaved.GetEntityByUUID(Kite::UUID(100));
        LINT_CHECK(resavedActor && resavedActor.HasComponent<Kite::SimulationPolicyComponent>() &&
                   resavedActor.GetComponent<Kite::SimulationPolicyComponent>() == policy,
                   "Cooker scene rewrite preserves authored simulation policy");

        const auto res1 = RunCookerProcess(
            { "lint", "--project", Kite::PathToUtf8(projPath), "--format", "json" },
            sandbox.Root);
        const auto res2 = RunCookerProcess(
            { "lint", "--project", Kite::PathToUtf8(projPath), "--format", "json" },
            sandbox.Root);

        LINT_CHECK(res1.Launched && res1.ExitCode == 0,
                   "Positive project lint exits 0; stderr=" + res1.StdErr + " stdout=" + res1.StdOut);
        LINT_CHECK(!res1.StdOut.empty() && res1.StdOut.front() == '{' &&
                   res1.StdOut.find("[APP]") == std::string::npos &&
                   res1.StdOut.find("[KITE]") == std::string::npos,
                   "JSON stdout contains no logger pollution");
        LINT_CHECK(res1.StdOut.find("\"schemaVersion\":1") != std::string::npos &&
                   res1.StdOut.find("\"status\":\"pass\"") != std::string::npos &&
                   res1.StdOut.find("\"exitCode\":0") != std::string::npos &&
                   res1.StdOut.find("\"errorCount\":0") != std::string::npos &&
                   res1.StdOut.find("\"warningCount\":0") != std::string::npos &&
                   res1.StdOut.find("\"diagnostics\":[]") != std::string::npos,
                   "Positive JSON v1 fields match exact spec");
        LINT_CHECK(res1.StdOut == res2.StdOut,
                   "Repeat lint JSON output is byte-identical");

        const auto textRes = RunCookerProcess(
            { "lint", "--project", Kite::PathToUtf8(projPath), "--format", "text" },
            sandbox.Root);
        LINT_CHECK(textRes.Launched && textRes.ExitCode == 0 &&
                   textRes.StdOut.find("KiteCooker lint PASS") != std::string::npos,
                   "Text format exits 0 cleanly");

        const auto scenePath = sandbox.Root / "assets/scenes/Start.kitescene";
        auto invalidPolicyScene = Kite::FileSystem::ReadTextFile(scenePath);
        const std::string deferral = "MaxDeferralTicks: 9";
        const auto deferralOffset = invalidPolicyScene.find(deferral);
        LINT_CHECK(deferralOffset != std::string::npos, "Fixture contains a deferral setting");
        invalidPolicyScene.replace(deferralOffset, deferral.size(), "MaxDeferralTicks: -1");
        LINT_CHECK(Kite::FileSystem::WriteTextFile(scenePath, invalidPolicyScene), "Write invalid simulation policy");
        const auto invalid = RunCookerProcess(
            {"lint", "--project", Kite::PathToUtf8(projPath), "--format", "json"}, sandbox.Root);
        LINT_CHECK(invalid.Launched && invalid.ExitCode == 1 &&
                   invalid.StdOut.find("LINT_INVALID_SCENE") != std::string::npos,
                   "Headless lint rejects a negative maximum deferral");
        return true;
    }

    bool TestWarningsAsErrorsAndProfiles() {
        using namespace Kite;
        ScopedTempDir sandbox("kite_lint_profile");
        // Development allows downscaling 16x16 (> max 8); Shipping rejects > max 8.
        WriteBaseValidProject(sandbox.Root, 64, false, 64, true);
        WriteValidTga(sandbox.Root / "assets" / "textures" / "albedo.tga", 128, 128);
        const auto projPath = sandbox.Root / "Game.kiteproj";

        const auto devWarn = RunCookerProcess(
            { "lint", "--project", PathToUtf8(projPath), "--profile", "Development", "--format", "json" },
            sandbox.Root);
        LINT_CHECK(devWarn.Launched && devWarn.ExitCode == 0 &&
                   devWarn.StdOut.find("\"status\":\"pass\"") != std::string::npos &&
                   devWarn.StdOut.find("\"warningCount\":1") != std::string::npos &&
                   devWarn.StdOut.find("LINT_OVERSIZED_TEXTURE_WILL_DOWNSCALE") != std::string::npos,
                   "Oversized texture emits warning and exits 0 without --warnings-as-errors");

        const auto devStrict = RunCookerProcess(
            { "lint", "--project", PathToUtf8(projPath), "--profile", "Development", "--warnings-as-errors", "--format", "json" },
            sandbox.Root);
        LINT_CHECK(devStrict.Launched && devStrict.ExitCode == 1 &&
                   devStrict.StdOut.find("\"status\":\"fail\"") != std::string::npos &&
                   devStrict.StdOut.find("\"warningsAsErrors\":true") != std::string::npos,
                   "--warnings-as-errors elevates warning to exit 1");

        const auto shipFail = RunCookerProcess(
            { "lint", "--project", PathToUtf8(projPath), "--profile", "Shipping", "--format", "json" },
            sandbox.Root);
        LINT_CHECK(shipFail.Launched && shipFail.ExitCode == 1 &&
                   shipFail.StdOut.find("LINT_INVALID_PROFILE_TEXTURE") != std::string::npos &&
                   shipFail.StdOut.find("\"provenance\":[") != std::string::npos,
                   "Shipping RejectOversizedTextures fails oversized texture with LINT_INVALID_PROFILE_TEXTURE");
        return true;
    }

    bool TestFailingCasesAndCliExitCodes() {
        using namespace Kite;
        const std::filesystem::path cookerExe = KITE_COOKER_EXE;
        LINT_CHECK(std::filesystem::is_regular_file(cookerExe), "KiteCooker.exe exists");

        // CLI / project load failures => exit code 2
        LINT_CHECK(RunCookerProcess({ "lint" }, cookerExe.parent_path()).ExitCode == 2,
                   "Missing --project returns exit 2");
        LINT_CHECK(RunCookerProcess({ "lint", "--project", "nonexistent_proj.kiteproj" }, cookerExe.parent_path()).ExitCode == 2,
                   "Missing project file returns exit 2");
        LINT_CHECK(RunCookerProcess({ "lint", "--project", "x.kiteproj", "--format", "xml" }, cookerExe.parent_path()).ExitCode == 2,
                   "Invalid --format returns exit 2");

        {
            ScopedTempDir badProj("kite_lint_badproj");
            WriteBaseValidProject(badProj.Root);
            LINT_CHECK(RunCookerProcess({ "lint", "--project", PathToUtf8(badProj.Root / "Game.kiteproj"), "--profile", "NoSuchProfile" }, badProj.Root).ExitCode == 2,
                       "Unknown --profile returns exit 2");
            FileSystem::WriteTextFile(badProj.Root / "Legacy.kiteproj", "Project:\n  SchemaVersion: 1\n  Name: Old\n");
            LINT_CHECK(RunCookerProcess({ "lint", "--project", PathToUtf8(badProj.Root / "Legacy.kiteproj") }, badProj.Root).ExitCode == 2,
                       "Legacy SchemaVersion 1 project returns exit 2");
        }

        // 1. MissingRequired
        {
            ScopedTempDir sandbox("kite_lint_missing");
            WriteBaseValidProject(sandbox.Root);
            std::filesystem::remove(sandbox.Root / "assets" / "materials" / "M_Prop.kiteasset");
            const auto res = RunCookerProcess(
                { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--format", "json" },
                sandbox.Root);
            LINT_CHECK(res.ExitCode == 1 && res.StdOut.find("LINT_MISSING_REQUIRED") != std::string::npos &&
                       res.StdOut.find("scenes/Start.kitescene") != std::string::npos,
                       "MissingRequired returns exit 1 with provenance");
        }

        // 2. PrefabCycle
        {
            ScopedTempDir sandbox("kite_lint_cycle");
            WriteBaseValidProject(sandbox.Root);
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "prefabs" / "CycA.kiteasset",
                "# KiteFileIdentity: 1 7001\nPrefab {\n  schemaVersion: 1\n  name: \"CycA\"\n  basePrefabUUID: 7002\n  basePrefabRef: \"prefabs/CycB.kiteasset\"\n}\n");
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "prefabs" / "CycB.kiteasset",
                "# KiteFileIdentity: 1 7002\nPrefab {\n  schemaVersion: 1\n  name: \"CycB\"\n  basePrefabUUID: 7001\n  basePrefabRef: \"prefabs/CycA.kiteasset\"\n}\n");
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "scenes" / "Start.kitescene",
                "# KiteFileIdentity: 1 1001\nScene: Start\nEntities:\n  - Entity: 10\n    PrefabInstanceComponent:\n      SourceUUID: 7001\n      SourceAssetPath: prefabs/CycA.kiteasset\n      InstanceNodeUUID: 1\n      IsRoot: true\n");
            const auto res = RunCookerProcess(
                { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--format", "json" },
                sandbox.Root);
            LINT_CHECK(res.ExitCode == 1 && res.StdOut.find("LINT_PREFAB_CYCLE") != std::string::npos,
                       "PrefabCycle returns exit 1");
        }

        // 3. UnresolvedPrefabOverride
        {
            ScopedTempDir sandbox("kite_lint_unresolved");
            WriteBaseValidProject(sandbox.Root);
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "scenes" / "Start.kitescene",
                "# KiteFileIdentity: 1 1001\nScene: Start\nEntities:\n  - Entity: 10\n    PrefabInstanceComponent:\n      SourceUUID: 6001\n      SourceAssetPath: prefabs/BaseProp.kiteasset\n      InstanceNodeUUID: 1\n      IsRoot: true\n      UnresolvedOverrides:\n        - TargetNodeUUID: 999999\n          ComponentName: TransformComponent\n          PropertyPath: Translation\n          Value: \"[0, 1, 0]\"\n");
            const auto res = RunCookerProcess(
                { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--format", "json" },
                sandbox.Root);
            LINT_CHECK(res.ExitCode == 1 && res.StdOut.find("LINT_UNRESOLVED_PREFAB_OVERRIDE") != std::string::npos,
                       "UnresolvedPrefabOverride returns exit 1");
        }

        // 4. ConflictingTextureUsage
        {
            ScopedTempDir sandbox("kite_lint_conflict");
            WriteBaseValidProject(sandbox.Root);
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "materials" / "M_Prop.kiteasset",
                "# KiteFileIdentity: 1 3001\nMaterial {\n  schemaVersion: 1\n  albedoMap: \"textures/albedo.tga\"\n  normalMap: \"textures/albedo.tga\"\n}\n");
            const auto res = RunCookerProcess(
                { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--format", "json" },
                sandbox.Root);
            LINT_CHECK(res.ExitCode == 1 && res.StdOut.find("LINT_CONFLICTING_TEXTURE_USAGE") != std::string::npos,
                       "ConflictingTextureUsage returns exit 1");
        }

        // 5. Corrupt image header + bad TextureDescriptor compression => LINT_INVALID_PROFILE_TEXTURE
        {
            ScopedTempDir sandbox("kite_lint_badtex");
            WriteBaseValidProject(sandbox.Root);
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "textures" / "albedo.tga", "CORRUPT_IMAGE_BYTES");
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "textures" / "normal.tex.kiteasset",
                "# KiteFileIdentity: 1 3501\nTexture {\n  name: \"norm\"\n  source: \"textures/normal.tga\"\n  type: \"NormalMap\"\n  compression: \"BOGUS_CODEC\"\n}\n");
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "materials" / "M_Prop.kiteasset",
                "# KiteFileIdentity: 1 3001\nMaterial {\n  schemaVersion: 1\n  albedoMap: \"textures/albedo.tga\"\n  normalMap: \"textures/normal.tex.kiteasset\"\n}\n");
            const auto res = RunCookerProcess(
                { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--format", "json" },
                sandbox.Root);
            LINT_CHECK(res.ExitCode == 1 && res.StdOut.find("LINT_INVALID_PROFILE_TEXTURE") != std::string::npos,
                       "Corrupt texture & invalid TextureDescriptor codec return exit 1");
        }

        // 6. MissingScriptSymbol & EditorOnlyLeak
        {
            ScopedTempDir sandbox("kite_lint_script_leak");
            WriteBaseValidProject(sandbox.Root);
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "scenes" / "Start.kitescene",
                "# KiteFileIdentity: 1 1001\nScene: Start\nEntities:\n  - Entity: 10\n    ScriptStackComponent:\n      Slots:\n        - ScriptName: UnregisteredBossAI\n    MeshInstance3D:\n      AssetPath: meshes/raw_source.fbx\n");
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "meshes" / "raw_source.fbx", "FBX");
            const auto res = RunCookerProcess(
                { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--format", "json" },
                sandbox.Root);
            LINT_CHECK(res.ExitCode == 1 &&
                       res.StdOut.find("LINT_MISSING_SCRIPT_SYMBOL") != std::string::npos &&
                       res.StdOut.find("LINT_RAW_DCC_LEAK") != std::string::npos,
                       "MissingScriptSymbol and EditorOnly/raw DCC leak return exit 1");
        }

        // 7. Shared Editor Export Preflight blocks cleanly before touching output/staging
        {
            ScopedTempDir sandbox("kite_lint_preflight");
            WriteBaseValidProject(sandbox.Root);
            // Break scene with missing script symbol
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "scenes" / "Start.kitescene",
                "# KiteFileIdentity: 1 1001\nScene: Start\nEntities:\n  - Entity: 10\n    ScriptStackComponent:\n      Slots:\n        - ScriptName: MissingRuntimeScript\n");

            std::string preflightErr;
            AssetLintReport report;
            AssetLintOptions opts;
            LINT_CHECK(!AssetLinter::RunExportPreflight(sandbox.Root / "Game.kiteproj", opts, preflightErr, &report),
                       "RunExportPreflight fails on failing project");
            LINT_CHECK(preflightErr.find("LINT_MISSING_SCRIPT_SYMBOL") != std::string::npos &&
                       !report.Passed(),
                       "RunExportPreflight surfaces diagnostic code cleanly");

            const auto freshExport = sandbox.Root / "FreshExport";
            CookSettings freshSettings;
            freshSettings.ProjectPath = sandbox.Root / "Game.kiteproj";
            freshSettings.AssetDirectory = sandbox.Root / "assets";
            freshSettings.OutputDirectory = freshExport;
            freshSettings.CopyExecutables = false;
            freshSettings.IncludeShaders = false;
            freshSettings.BakeMeshesToBinary = false;
            freshSettings.RunAssetLintPreflight = true;
            const auto freshRes = ProjectCooker::CookProject(freshSettings);
            LINT_CHECK(!freshRes.Success && !std::filesystem::exists(freshExport),
                       "Failing preflight never creates OutputDirectory");

            const auto existingExport = sandbox.Root / "ExistingExport";
            std::filesystem::create_directories(existingExport);
            FileSystem::WriteTextFile(existingExport / "Data.kitepak", "PRIOR_GOOD_PAK");
            CookSettings preserveSettings = freshSettings;
            preserveSettings.OutputDirectory = existingExport;
            const auto preserveRes = ProjectCooker::CookProject(preserveSettings);
            LINT_CHECK(!preserveRes.Success &&
                       FileSystem::ReadTextFile(existingExport / "Data.kitepak") == "PRIOR_GOOD_PAK",
                       "Failing preflight preserves existing Data.kitepak untouched");
        }

        return true;
    }

    bool TestM24DecalEdgesAndLint() {
        using namespace Kite;
        // 1. Positive case: DecalVolumeComponent -> restricted decal MaterialGraph -> transitive texture reachability
        {
            ScopedTempDir sandbox("kite_lint_decal_ok");
            WriteBaseValidProject(sandbox.Root);
            WriteValidTga(sandbox.Root / "assets" / "textures" / "decal_albedo.tga", 8, 8);
            WriteValidTga(sandbox.Root / "assets" / "textures" / "excluded_ed.tga", 8, 8);

            MaterialGraphDocument decalMat = MaterialGraph::Create("M_DecalGraphValid");
            decalMat.Identity = 8801ull;
            decalMat.SurfaceType = "Transparent";
            MaterialGraphNode texNode;
            texNode.ID = 2;
            texNode.Type = "SampleTexture2D";
            texNode.Properties = {
                { "texturePath", std::string("textures/decal_albedo.tga"), {} },
                { "colorSpace", std::string("sRGB"), {} },
                { "sampler", std::string("LinearRepeat"), {} },
                { "fallback", std::string("Error"), {} }
            };
            texNode.Inputs = {{ "uv", MaterialValueType::Float2, MaterialValue{ MaterialValueType::Float2, { 0.0f, 0.0f } }, {} }};
            texNode.Outputs = {
                { "rgba", MaterialValueType::Float4, {}, {} },
                { "rgb", MaterialValueType::Float3, {}, {} },
                { "a", MaterialValueType::Float, {}, {} }
            };
            decalMat.Nodes.push_back(texNode);
            decalMat.Connections.push_back({{ 2, "rgb" }, { 1, "BaseColor" }, {}});
            std::string graphSrc;
            MaterialGraphDiagnostic mgDiag;
            LINT_CHECK(MaterialGraph::Serialize(decalMat, graphSrc, &mgDiag), "Serialize valid decal MaterialGraph");
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "materials" / "M_DecalOK.kiteasset", graphSrc);

            FileSystem::WriteTextFile(sandbox.Root / "assets" / "materials" / "M_EdCustom.kiteasset",
                "# KiteFileIdentity: 1 8802\nMaterial {\n  schemaVersion: 1\n  useCustomShader: true\n  customShaderPath: \"textures/excluded_ed.tga\"\n}\n");

            FileSystem::WriteTextFile(sandbox.Root / "assets" / "scenes" / "Start.kitescene",
                "# KiteFileIdentity: 1 1001\nScene: Start\nEntities:\n"
                "  - Entity: 10\n    Name: FloorDecal\n    DecalVolumeComponent:\n      MaterialPath: materials/M_DecalOK.kiteasset\n      EditorOnly: false\n"
                "  - Entity: 11\n    Name: EditorOnlyDecal\n    DecalVolumeComponent:\n      MaterialPath: materials/M_EdCustom.kiteasset\n      EditorOnly: true\n");

            CookSnapshot snap;
            CookGraph graph;
            LINT_CHECK(CookGraphBuilder::CaptureSnapshot(sandbox.Root / "Game.kiteproj", snap) &&
                       CookGraphBuilder::BuildGraph(snap, graph) &&
                       !graph.HasErrors(),
                       "Valid DecalVolumeComponent MaterialGraph passes CookGraphBuilder without errors");

            bool hasDecalMatEdge = false;
            bool hasTransitiveTexEdge = false;
            bool hasEditorOnlyMatEdge = false;
            for (const auto& edge : graph.Edges) {
                if (edge.TargetKind == CookTargetKind::Material &&
                    edge.TargetPath == "materials/M_DecalOK.kiteasset" &&
                    edge.SourceFieldOrNode.find("DecalVolumeComponent.MaterialPath") != std::string::npos &&
                    edge.Requirement == AssetEdgeRequirement::RequiredRuntime) {
                    hasDecalMatEdge = true;
                }
                if (edge.TargetKind == CookTargetKind::Texture &&
                    edge.TargetPath == "textures/decal_albedo.tga" &&
                    edge.Requirement == AssetEdgeRequirement::RequiredRuntime) {
                    hasTransitiveTexEdge = true;
                }
                if (edge.TargetKind == CookTargetKind::Material &&
                    edge.TargetPath == "materials/M_EdCustom.kiteasset" &&
                    edge.Requirement == AssetEdgeRequirement::EditorOnly) {
                    hasEditorOnlyMatEdge = true;
                }
            }
            LINT_CHECK(hasDecalMatEdge && hasTransitiveTexEdge && hasEditorOnlyMatEdge,
                       "CookGraph emits Material edge + transitive texture edge + EditorOnly exclusion cleanly");

            const auto res = RunCookerProcess(
                { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--format", "json" },
                sandbox.Root);
            LINT_CHECK(res.Launched && res.ExitCode == 0 && res.StdOut.find("\"status\":\"pass\"") != std::string::npos,
                       "KiteCooker lint exits 0 on valid decal material graph");
        }

        // 2. Missing decal material -> LINT_MISSING_REQUIRED
        {
            ScopedTempDir sandbox("kite_lint_decal_missing");
            WriteBaseValidProject(sandbox.Root);
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "scenes" / "Start.kitescene",
                "# KiteFileIdentity: 1 1001\nScene: Start\nEntities:\n"
                "  - Entity: 10\n    Name: BrokenDecal\n    DecalVolumeComponent:\n      MaterialPath: materials/M_NoSuchDecal.kiteasset\n");
            const auto res = RunCookerProcess(
                { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--format", "json" },
                sandbox.Root);
            LINT_CHECK(res.Launched && res.ExitCode == 1 &&
                       res.StdOut.find("LINT_MISSING_REQUIRED") != std::string::npos &&
                       res.StdOut.find("M_NoSuchDecal.kiteasset") != std::string::npos,
                       "Missing decal MaterialPath fails lint with LINT_MISSING_REQUIRED");
        }

        // 3. Ineligible decal MaterialGraph (Fresnel procedural) & Prefab DecalVolumeComponent custom flat material -> LINT_INELIGIBLE_DECAL_MATERIAL
        {
            ScopedTempDir sandbox("kite_lint_decal_inelig");
            WriteBaseValidProject(sandbox.Root);

            MaterialGraphDocument badProc = MaterialGraph::Create("M_DecalBadFresnel");
            badProc.Identity = 8803ull;
            MaterialGraphNode fresnel;
            fresnel.ID = 2; fresnel.Type = "Fresnel";
            fresnel.Inputs = {{ "normal", MaterialValueType::Float3, MaterialValue{ MaterialValueType::Float3, { 0.0f, 0.0f, 1.0f } }, {} },
                              { "power", MaterialValueType::Float, MaterialValue{ MaterialValueType::Float, { 2.0f } }, {} }};
            fresnel.Outputs = {{ "result", MaterialValueType::Float, {}, {} }};
            badProc.Nodes.push_back(fresnel);
            badProc.Connections.push_back({{ 2, "result" }, { 1, "Roughness" }, {}});
            std::string badSrc;
            LINT_CHECK(MaterialGraph::Serialize(badProc, badSrc), "Serialize procedural Fresnel graph");
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "materials" / "M_DecalBad.kiteasset", badSrc);

            FileSystem::WriteTextFile(sandbox.Root / "assets" / "materials" / "M_DecalCustomBad.kiteasset",
                "# KiteFileIdentity: 1 8804\nMaterial {\n  schemaVersion: 1\n  useCustomShader: true\n  customShaderPath: \"shaders/TestCustom.hlsl\"\n}\n");
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "shaders" / "TestCustom.hlsl", "// custom shader stub\n");
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "prefabs" / "DecalProp.kiteasset",
                "# KiteFileIdentity: 1 8805\n"
                "Prefab {\n"
                "  schemaVersion: 1\n"
                "  name: \"DecalProp\"\n"
                "  rootNodeUUID: 1\n"
                "  Node {\n"
                "    nodeUUID: 1\n"
                "    parentUUID: 0\n"
                "    tag: \"DecalRoot\"\n"
                "    Component {\n"
                "      name: \"DecalVolumeComponent\"\n"
                "      Property { path: \"MaterialPath\" type: \"string\" value: \"materials/M_DecalCustomBad.kiteasset\" }\n"
                "    }\n"
                "  }\n"
                "}\n");

            FileSystem::WriteTextFile(sandbox.Root / "assets" / "scenes" / "Start.kitescene",
                "# KiteFileIdentity: 1 1001\nScene: Start\nEntities:\n"
                "  - Entity: 10\n    Name: BadDecal\n    DecalVolumeComponent:\n      MaterialPath: materials/M_DecalBad.kiteasset\n"
                "  - Entity: 11\n    Name: BadPrefabDecal\n    PrefabInstanceComponent:\n      SourceUUID: 8805\n      SourceAssetPath: prefabs/DecalProp.kiteasset\n      InstanceNodeUUID: 1\n      IsRoot: true\n");

            const auto res = RunCookerProcess(
                { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--format", "json" },
                sandbox.Root);
            LINT_CHECK(res.Launched && res.ExitCode == 1 &&
                       res.StdOut.find("LINT_INELIGIBLE_DECAL_MATERIAL") != std::string::npos &&
                       res.StdOut.find("DECAL_MAT_PROCEDURAL_NODE") != std::string::npos &&
                       res.StdOut.find("DECAL_MAT_CUSTOM_SHADER") != std::string::npos,
                       "Ineligible DecalVolumeComponent materials in Scene & Prefab fail lint with LINT_INELIGIBLE_DECAL_MATERIAL");
        }

        return true;
    }

    bool TestPhysicsLintRulesP001ThroughP005() {
        using namespace Kite;

        // 1. P001 Error: Dynamic MeshShape & Child MeshShape under Dynamic parent triggers exit code 1 + RunExportPreflight failure
        {
            ScopedTempDir sandbox("kite_lint_p001");
            WriteBaseValidProject(sandbox.Root);
            KiteMeshSource levelMesh;
            levelMesh.Name = "Level";
            levelMesh.Vertices = { { 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f } };
            levelMesh.Indices = { 0u, 1u, 2u };
            LINT_CHECK(AssetSerializer::SaveToKiteText(sandbox.Root / "assets" / "meshes" / "Level.kite", levelMesh),
                       "Save valid Level.kite");
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "scenes" / "Start.kitescene",
                "# KiteFileIdentity: 1 1001\n"
                "Scene: Start\n"
                "Entities:\n"
                "  - Entity: 10\n"
                "    TagComponent:\n"
                "      Tag: BadDynamicMesh\n"
                "    TransformComponent:\n"
                "      Translation: [0, 0, 0]\n"
                "      Rotation: [1, 0, 0, 0]\n"
                "      Scale: [1, 1, 1]\n"
                "    MeshInstance3D:\n"
                "      AssetPath: meshes/Level.kite\n"
                "    RigidBody3D:\n"
                "      MotionType: Dynamic\n"
                "      Mass: 5.0\n"
                "    CollisionShape3D:\n"
                "      ShapeType: Mesh\n");

            const auto res = RunCookerProcess(
                { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--format", "json" },
                sandbox.Root);
            LINT_CHECK(res.Launched && res.ExitCode == 1 &&
                       res.StdOut.find("\"code\":\"P001\"") != std::string::npos &&
                       res.StdOut.find("\"severity\":\"error\"") != std::string::npos,
                       "Dynamic MeshShape triggers P001 Error and non-zero KiteCooker exit code");

            std::string preflightErr;
            AssetLintReport report;
            LINT_CHECK(!AssetLinter::RunExportPreflight(sandbox.Root / "Game.kiteproj", {}, preflightErr, &report) &&
                       preflightErr.find("P001") != std::string::npos && report.ErrorCount >= 1,
                       "RunExportPreflight blocks Dynamic MeshShape with P001");
        }

        // 2. P002 Error: degenerate HalfExtent <= 0 / NaN and invalid RigidBody3D Mass <= 0 (when !AutoMassFromDensity)
        {
            ScopedTempDir sandbox("kite_lint_p002");
            WriteBaseValidProject(sandbox.Root);
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "scenes" / "Start.kitescene",
                "# KiteFileIdentity: 1 1001\n"
                "Scene: Start\n"
                "Entities:\n"
                "  - Entity: 20\n"
                "    TagComponent:\n"
                "      Tag: BadDimsAndMass\n"
                "    TransformComponent:\n"
                "      Translation: [0, 0, 0]\n"
                "      Rotation: [1, 0, 0, 0]\n"
                "      Scale: [1, 1, 1]\n"
                "    RigidBody3D:\n"
                "      MotionType: Dynamic\n"
                "      AutoMassFromDensity: false\n"
                "      Mass: 0.0\n"
                "    CollisionShape3D:\n"
                "      ShapeType: Box\n"
                "      HalfExtent: [0.0, 1.0, nan]\n");

            const auto res = RunCookerProcess(
                { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--format", "json" },
                sandbox.Root);
            LINT_CHECK(res.Launched && res.ExitCode == 1 &&
                       res.StdOut.find("\"code\":\"P002\"") != std::string::npos,
                       "Degenerate/NaN collider extent and Mass <= 0 trigger P002 Error and exit code 1");
        }

        // 3. P003 + P004 + P005 Warnings (missing PhysicsMaterial, joint dangling target + self-ref, degenerate Mesh tris):
        //    Pass cleanly without --warnings-as-errors, fail with exit 1 under --warnings-as-errors;
        //    AND EditorOnly entity violating P001..P005 is ignored completely.
        {
            ScopedTempDir sandbox("kite_lint_p003_p005");
            WriteBaseValidProject(sandbox.Root);
            KiteMeshSource degenMesh;
            degenMesh.Name = "Degenerate";
            degenMesh.Vertices = { { 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, { 2.0f, 0.0f, 0.0f } };
            degenMesh.Indices = { 0u, 1u, 2u };
            LINT_CHECK(AssetSerializer::SaveToKiteText(sandbox.Root / "assets" / "meshes" / "Degenerate.kite", degenMesh),
                       "Save degenerate triangle Level mesh");
            FileSystem::WriteTextFile(sandbox.Root / "assets" / "scenes" / "Start.kitescene",
                "# KiteFileIdentity: 1 1001\n"
                "Scene: Start\n"
                "Entities:\n"
                "  - Entity: 30\n"
                "    TagComponent:\n"
                "      Tag: StaticDegenerate\n"
                "    TransformComponent:\n"
                "      Translation: [0, 0, 0]\n"
                "      Rotation: [1, 0, 0, 0]\n"
                "      Scale: [1, 1, 1]\n"
                "    MeshInstance3D:\n"
                "      AssetPath: meshes/Degenerate.kite\n"
                "    RigidBody3D:\n"
                "      MotionType: Static\n"
                "    CollisionShape3D:\n"
                "      ShapeType: Mesh\n"
                "      PhysicsMaterialPath: materials/MissingMat.kiteasset\n"
                "    HingeJoint3D:\n"
                "      ConnectedEntityUUID: 99999\n"
                "  - Entity: 31\n"
                "    TagComponent:\n"
                "      Tag: SelfJoint\n"
                "    TransformComponent:\n"
                "      Translation: [1, 0, 0]\n"
                "      Rotation: [1, 0, 0, 0]\n"
                "      Scale: [1, 1, 1]\n"
                "    RigidBody3D:\n"
                "      MotionType: Dynamic\n"
                "      Mass: 1.0\n"
                "    CollisionShape3D:\n"
                "      ShapeType: Sphere\n"
                "      Radius: 0.5\n"
                "    FixedJoint3D:\n"
                "      ConnectedEntityUUID: 31\n"
                "  - Entity: 32\n"
                "    TagComponent:\n"
                "      Tag: EditorOnlyViolations\n"
                "    EntityStateComponent:\n"
                "      EditorOnly: true\n"
                "    TransformComponent:\n"
                "      Translation: [5, 0, 0]\n"
                "      Rotation: [1, 0, 0, 0]\n"
                "      Scale: [1, 1, 1]\n"
                "    MeshInstance3D:\n"
                "      AssetPath: meshes/Degenerate.kite\n"
                "    RigidBody3D:\n"
                "      MotionType: Dynamic\n"
                "    CollisionShape3D:\n"
                "      ShapeType: Mesh\n");

            const auto warnRes = RunCookerProcess(
                { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--format", "json" },
                sandbox.Root);
            LINT_CHECK(warnRes.Launched && warnRes.ExitCode == 0 &&
                       warnRes.StdOut.find("\"code\":\"P001\"") == std::string::npos &&
                       warnRes.StdOut.find("\"code\":\"P003\"") != std::string::npos &&
                       warnRes.StdOut.find("\"code\":\"P004\"") != std::string::npos &&
                       warnRes.StdOut.find("\"code\":\"P005\"") != std::string::npos,
                       "P003/P004/P005 emit Warnings without failing normal lint, while EditorOnly P001 is ignored");

            const auto strictRes = RunCookerProcess(
                { "lint", "--project", PathToUtf8(sandbox.Root / "Game.kiteproj"), "--warnings-as-errors", "--format", "json" },
                sandbox.Root);
            LINT_CHECK(strictRes.Launched && strictRes.ExitCode == 1,
                       "Warnings-as-errors turns P003/P004/P005 into non-zero exit code 1");
        }

        return true;
    }

} // namespace

int main() {
    Kite::Log::Init();

    bool ok = true;
    ok &= TestPositiveAndDeterminism();
    ok &= TestWarningsAsErrorsAndProfiles();
    ok &= TestFailingCasesAndCliExitCodes();
    ok &= TestM24DecalEdgesAndLint();
    ok &= TestPhysicsLintRulesP001ThroughP005();

    if (!ok) {
        std::cerr << "KiteCookerLintTests FAILED\n";
        return 1;
    }
    std::cout << "KiteCookerLintTests PASSED\n";
    return 0;
}
