#include <Kite/CryptoHash.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Package.hpp>
#include <Kite/Path.hpp>
#include <Kite/ProjectCooker.hpp>

#include <atomic>
#include <chrono>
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

#define CC_CHECK(cond, msg)                                                           \
    do {                                                                              \
        if (!(cond)) {                                                                \
            std::cerr << "[FAIL] " << (msg) << " (" << __FILE__ << ":" << __LINE__    \
                      << ")\n";                                                       \
            return false;                                                             \
        }                                                                             \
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

    struct ProcessResult {
        bool Launched = false;
        int ExitCode = -1;
        std::string Output;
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

        HANDLE readPipe = nullptr;
        HANDLE writePipe = nullptr;
        if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) return res;
        SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = writePipe;
        si.hStdError = writePipe;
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
        CloseHandle(writePipe);
        if (!ok) {
            CloseHandle(readPipe);
            return res;
        }

        res.Launched = true;
        char buffer[4096];
        DWORD bytesRead = 0;
        while (ReadFile(readPipe, buffer, sizeof(buffer), &bytesRead, nullptr) && bytesRead > 0) {
            res.Output.append(buffer, bytesRead);
        }
        CloseHandle(readPipe);

        WaitForSingleObject(pi.hProcess, 60000);
        DWORD exitCode = 1;
        GetExitCodeProcess(pi.hProcess, &exitCode);
        res.ExitCode = static_cast<int>(exitCode);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
#endif
        return res;
    }

    bool TestHeadlessCookerCLI() {
        using namespace Kite;
        const std::filesystem::path cookerExe = KITE_COOKER_EXE;
        CC_CHECK(std::filesystem::is_regular_file(cookerExe), "KiteCooker.exe exists");

        const auto helpRes = RunProcess(cookerExe, { "--help" }, cookerExe.parent_path());
        CC_CHECK(helpRes.Launched && helpRes.ExitCode == 0 &&
                 helpRes.Output.find("KiteCooker") != std::string::npos,
                 "KiteCooker --help exits 0 headlessly");

        const auto verRes = RunProcess(cookerExe, { "--version" }, cookerExe.parent_path());
        CC_CHECK(verRes.Launched && verRes.ExitCode == 0 &&
                 verRes.Output.find("0.1.0") != std::string::npos,
                 "KiteCooker --version exits 0");

        const auto badRes = RunProcess(cookerExe, { "pack" }, cookerExe.parent_path());
        CC_CHECK(badRes.Launched && badRes.ExitCode == 2,
                 "KiteCooker pack without --project exits 2");

        ScopedTempDir sandbox("kite_cooker_cli");
        const auto projPath = sandbox.Root / "TestProject.kiteproj";
        const auto assets = sandbox.Root / "assets";
        const auto exportDir = sandbox.Root / "Export";
        std::filesystem::create_directories(assets / "scenes");
        std::filesystem::create_directories(assets / "vfx");
        std::filesystem::create_directories(assets / "textures");

        FileSystem::WriteTextFile(projPath,
            "Project:\n"
            "  SchemaVersion: 2\n"
            "  Name: CookerCLITest\n"
            "  StartScene: scenes/Start.kitescene\n"
            "  AssetDirectory: assets\n");
        FileSystem::WriteTextFile(assets / "scenes" / "Start.kitescene",
            "Scene: Start\nEntities:\n  - Entity: 100\n    TagComponent:\n      Tag: Root\n");
        auto writeValidTga4x4 = [](const std::filesystem::path& filePath, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
            std::vector<uint8_t> bytes(18 + 4 * 4 * 4, 0);
            bytes[2] = 2; bytes[12] = 4; bytes[14] = 4; bytes[16] = 32; bytes[17] = 0x28;
            for (size_t i = 0; i < 16; ++i) {
                bytes[18 + i * 4 + 0] = b;
                bytes[18 + i * 4 + 1] = g;
                bytes[18 + i * 4 + 2] = r;
                bytes[18 + i * 4 + 3] = a;
            }
            return FileSystem::WriteBinaryFileAtomically(filePath, bytes.data(), bytes.size());
        };
        CC_CHECK(writeValidTga4x4(assets / "textures" / "RuntimeSpark.png", 255, 180, 80, 255), "Write RuntimeSpark image");
        CC_CHECK(writeValidTga4x4(assets / "textures" / "EditorPreviewOnly.png", 100, 120, 140, 255), "Write EditorPreviewOnly image");
        FileSystem::WriteTextFile(assets / "raw_source.fbx", "RAW_FBX_SHOULD_STRIP");

        FileSystem::WriteTextFile(assets / "vfx" / "Fire.kiteasset",
            "# KiteFileIdentity: 1 9001\n"
            "ParticleEmitter {\n"
            "  schemaVersion: 3\n"
            "  id: \"Fire\"\n"
            "  textureRef: \"textures/RuntimeSpark.png\"\n"
            "  EditorLayout {\n"
            "    editorOnlyRefs: [\"textures/EditorPreviewOnly.png\"]\n"
            "  }\n"
            "}\n");

        const auto lintRes = RunProcess(
            cookerExe,
            { "lint", "--project", PathToUtf8(projPath), "--format", "json" },
            sandbox.Root);
        CC_CHECK(lintRes.Launched && lintRes.ExitCode == 0 &&
                 lintRes.Output.find("\"schemaVersion\":1") != std::string::npos &&
                 lintRes.Output.find("\"status\":\"pass\"") != std::string::npos,
                 "KiteCooker lint --format json exits 0 cleanly");

        const auto packRes = RunProcess(
            cookerExe,
            {
                "pack",
                "--project", PathToUtf8(projPath),
                "--output", PathToUtf8(exportDir),
                "--no-bake-meshes",
                "--no-shaders"
            },
            sandbox.Root);
        CC_CHECK(packRes.Launched && packRes.ExitCode == 0,
                 "KiteCooker pack exits 0: " + packRes.Output);

        const auto pakPath = exportDir / "Data.kitepak";
        const auto receiptJsonPath = exportDir / "ExportReceipt.json";
        CC_CHECK(std::filesystem::is_regular_file(pakPath) &&
                 std::filesystem::is_regular_file(exportDir / "KiteExport.receipt") &&
                 std::filesystem::is_regular_file(receiptJsonPath),
                 "Data.kitepak, KiteExport.receipt, and ExportReceipt.json emitted");

        {
            std::ifstream recIn(receiptJsonPath, std::ios::binary);
            std::string recText((std::istreambuf_iterator<char>(recIn)), std::istreambuf_iterator<char>());
            const std::string pakSha = SHA256Hasher::ComputeFile(pakPath).ToHex();
            CC_CHECK(recText.find("\"schemaVersion\": 1") != std::string::npos &&
                     recText.find("\"verifiedPackageIntegrity\": true") != std::string::npos &&
                     recText.find("\"packageSHA256\": \"" + pakSha + "\"") != std::string::npos,
                     "ExportReceipt.json records schemaVersion, verifiedPackageIntegrity, and Data.kitepak SHA-256");
        }

        Package pkg;
        CC_CHECK(pkg.Open(pakPath), "Open cooked Data.kitepak");
        CC_CHECK(pkg.HasEntry("scenes/Start.kitescene") &&
                 pkg.HasEntry("vfx/Fire.kiteasset") &&
                 pkg.HasEntry("textures/RuntimeSpark.png"),
                 "Packaged archive contains Start scene, VFX asset, and runtime texture");
        CC_CHECK(!pkg.HasEntry("textures/EditorPreviewOnly.png") &&
                 !pkg.HasEntry("raw_source.fbx"),
                 "Packaged archive strips raw DCC .fbx and VFX EditorOnly preview texture");
        pkg.Close();

        // Pre-set cancellation preserves prior good export cleanly
        std::atomic_bool cancel{ true };
        CookSettings cancelSettings;
        cancelSettings.ProjectPath = projPath;
        cancelSettings.AssetDirectory = assets;
        cancelSettings.OutputDirectory = exportDir;
        cancelSettings.BakeMeshesToBinary = false;
        cancelSettings.IncludeShaders = false;
        cancelSettings.CopyExecutables = false;
        cancelSettings.CancelFlag = &cancel;
        const CookResult cancelRes = ProjectCooker::CookProject(cancelSettings);
        CC_CHECK(!cancelRes.Success && cancelRes.Cancelled && std::filesystem::is_regular_file(pakPath),
                 "Cancelled ProjectCooker aborts cleanly without touching existing Data.kitepak");
        return true;
    }

} // namespace

int main() {
    Kite::Log::Init();

    bool ok = true;
    ok &= TestHeadlessCookerCLI();

    if (!ok) {
        std::cerr << "CookerCLIUnitTests FAILED\n";
        return 1;
    }
    std::cout << "CookerCLIUnitTests PASSED\n";
    return 0;
}
