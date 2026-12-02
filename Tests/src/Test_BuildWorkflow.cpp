#include "TestWorkspace.hpp"
#include "RuntimeBuild.hpp"
#include <Kite/ProjectCooker.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Package.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/UUID.hpp>
#include <chrono>
#include <fstream>
#include <future>
#include <iostream>
#include <thread>

#define CHECK(condition, message) do { if (!(condition)) { std::cerr << message << '\n'; return 1; } } while (false)
static void Write(const std::filesystem::path& file, const std::string& bytes) {
    std::filesystem::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary); out << bytes;
}
static std::string Read(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary); return {(std::istreambuf_iterator<char>(in)), {}};
}
int main(int argc, char** argv) {
    Kite::Tests::InitializeWorkspace();
    CHECK(argc == 4, "Expected CMake, fixture workspace and configuration");
    const auto root = std::filesystem::absolute(argv[2]) / ("product-" + std::to_string(static_cast<std::uint64_t>(Kite::UUID())));
    const auto engine = root / "engine", project = root / "project", control = root / "control";
    std::filesystem::create_directories(engine / "Engine");
    std::filesystem::create_directories(engine / "Runtime");
    std::filesystem::create_directories(control);
    Write(engine / "cmake/Fixture.cmake", "# frozen cmake fixture\n");
    Write(engine / "Engine/Resources/Shaders/fixture.hlsl", "// frozen shader fixture\n");
    Write(engine / "CMakeLists.txt", "cmake_minimum_required(VERSION 3.22)\nproject(ProductFixture NONE)\nadd_custom_target(KiteRuntime COMMAND \"${CMAKE_COMMAND}\" \"-DOUTPUT=${KITE_RUNTIME_OUTPUT_DIRECTORY}/$<CONFIG>\" \"-DFLAGS=" + control.generic_string() + "\" -P \"${CMAKE_SOURCE_DIR}/ThirdParty/WriteRuntime.cmake\" VERBATIM)\n");
    Write(engine / "ThirdParty/WriteRuntime.cmake", "if(EXISTS \"${FLAGS}/fail\")\nmessage(FATAL_ERROR \"Intentional compiler failure\")\nendif()\nif(EXISTS \"${FLAGS}/slow\")\nexecute_process(COMMAND \"${CMAKE_COMMAND}\" -E sleep 20)\nendif()\nfile(MAKE_DIRECTORY \"${OUTPUT}\")\nfile(COPY \"" + std::filesystem::path(KITE_TEST_RUNTIME_EXE).generic_string() + "\" DESTINATION \"${OUTPUT}\")\nfile(COPY \"" + std::filesystem::path(KITE_TEST_RUNTIME_HOST).generic_string() + "\" DESTINATION \"${OUTPUT}\")\n");
    const std::string config =
        "Project:\n"
        "  SchemaVersion: 2\n"
        "  Name: Fixture\n"
        "  StartScene: scenes/Start.kitescene\n"
        "  AssetDirectory: assets\n"
        "  IncludedScenes:\n"
        "    - scenes/Bonus.kitescene\n"
        "  DynamicAssetRoots:\n"
        "    - dyn\n"
        "  DefaultCookProfile: Shipping\n"
        "  CookProfiles:\n"
        "    - Name: Development\n"
        "      MaxTextureResolution: 2048\n"
        "      TextureCompressionPolicy: BCn\n"
        "      CompressionLevel: 3\n"
        "      RejectOversizedTextures: false\n"
        "    - Name: Shipping\n"
        "      MaxTextureResolution: 1024\n"
        "      TextureCompressionPolicy: BCn\n"
        "      CompressionLevel: 9\n"
        "      RejectOversizedTextures: true\n"
        "  LayerNames:\n"
        "    0: Default\n"
        "    3: GameplayActors\n"
        "  LayerCollisionMatrix:\n"
        "    3: 42\n"
        "  PhysicsSettings:\n"
        "    Gravity: 0 -3.5 0\n"
        "    FixedTimestep: 0.00833333\n"
        "    MaxFixedSubsteps: 6\n"
        "    CollisionSteps: 2\n"
        "  InputBindings:\n"
        "    Action: Jump\n"
        "      Binding: 0 32\n"
        "    Axis: LookX 0.05\n"
        "      AxisBinding: 2 1 0 1 0 0.5\n"
        "  Plugins:\n";
    Write(project / "Project.kiteproj", config);
    Write(project / "assets/fixture.txt", "authored content");
    Write(project / "assets/scenes/Start.kitescene", "Scene: Start\nEntities:\n");
    Write(project / "assets/scenes/Bonus.kitescene", "Scene: Bonus\nEntities:\n");
    Write(project / "assets/dyn/dyn_marker.txt", "dynamic");
    Kite::RuntimeBuildRequest request = Kite::GetRuntimeBuildRequest();
    request.CMake = argv[1]; request.EngineSourceDirectory = engine; request.ProjectPath = project / "Project.kiteproj"; request.Configuration = argv[3];
    std::string error;
    CHECK(Kite::FreezeRuntimeBuildRequest(request, error), error);
    CHECK(Kite::ValidateRuntimeBuildRequest(request, error), error);
    Write(project / "assets/fixture.txt", "changed content");
    CHECK(!Kite::ValidateRuntimeBuildRequest(request, error), "Content changes invalidate a frozen request");
    Write(project / "assets/fixture.txt", "authored content");
    Write(project / "Project.kiteproj", config + "    - missing.plugin\n");
    CHECK(!Kite::ValidateRuntimeBuildRequest(request, error), "Selection changes invalidate the request");
    Write(project / "Project.kiteproj", config);
    std::atomic_bool cancel{false};
    const auto built = Kite::BuildRuntime(request, cancel);
    CHECK(built.Success && built.ExitCode == 0, built.Error + " " + built.LogPath.string());
    CHECK(Read(built.ReceiptPath).find("schema=2") != std::string::npos, "Receipt binds exact static product");
    Kite::CookSettings settings; settings.OutputDirectory = project / "Export"; settings.BakeMeshesToBinary = false; settings.IncludeShaders = false;
    CHECK(Kite::BindRuntimeExport(request, built, settings, error), error);
    auto cooked = Kite::ProjectCooker::CookProject(settings);
    CHECK(cooked.Success && cooked.RuntimeCopied && !cooked.ScriptsCopied, cooked.ErrorMessage);
    CHECK(cooked.VerifiedPackageIntegrity && cooked.VerifiedRuntimeContent && cooked.PackageEntryCount > 0,
          "Staged Package::VerifyIntegrity and KiteRuntime --check-content verification recorded");
    CHECK(!cooked.ReceiptPath.empty() && std::filesystem::is_regular_file(cooked.ReceiptPath) &&
          std::filesystem::is_regular_file(settings.OutputDirectory / "KiteExport.receipt"),
          "Both ExportReceipt.json and KiteExport.receipt emitted");
    CHECK(!std::filesystem::exists(settings.OutputDirectory / "KiteScripts.dll"), "Static exports do not ship script DLLs");
    const auto goodPackage = Read(cooked.PackagePath), goodPlayer = Read(settings.OutputDirectory / "KiteRuntime.exe");
    const auto goodReceipt = Read(cooked.ReceiptPath);
    const std::string actualPakSHA = Kite::SHA256Hasher::ComputeFile(cooked.PackagePath).ToHex();
    const std::string actualExeSHA = Kite::SHA256Hasher::ComputeFile(settings.OutputDirectory / "KiteRuntime.exe").ToHex();
    CHECK(cooked.PackageSHA256 == actualPakSHA, "CookResult::PackageSHA256 matches actual Data.kitepak SHA-256");
    CHECK(goodReceipt.find("\"schemaVersion\": 1") != std::string::npos &&
          goodReceipt.find("\"packageName\": \"Data.kitepak\"") != std::string::npos &&
          goodReceipt.find("\"verifiedPackageIntegrity\": true") != std::string::npos &&
          goodReceipt.find("\"verifiedRuntimeContent\": true") != std::string::npos &&
          goodReceipt.find("\"packageSHA256\": \"" + actualPakSHA + "\"") != std::string::npos &&
          goodReceipt.find("\"runtimeExeSHA256\": \"" + actualExeSHA + "\"") != std::string::npos &&
          goodReceipt.find("\"path\": \"Data.kitepak\"") != std::string::npos &&
          goodReceipt.find("\"path\": \"KiteRuntime.exe\"") != std::string::npos &&
          goodReceipt.find("\"path\": \"KiteExport.receipt\"") != std::string::npos,
          "ExportReceipt.json records schemaVersion, verified flags, and exact output SHA-256 digests");
    Kite::Package package; CHECK(package.Open(cooked.PackagePath), "Read cooked package");
    CHECK(package.ReadEntryAsText("fixture.txt") == "authored content", "Cooked payload uses frozen bytes");
    {
        const auto packagedProjText = package.ReadEntryAsText("Project.kiteproj");
        const auto tmpProjPath = root / "verify_packaged.kiteproj";
        Write(tmpProjPath, packagedProjText);
        auto packedProj = std::make_shared<Kite::Project>();
        CHECK(Kite::ProjectSerializer(packedProj).Deserialize(tmpProjPath), "Packaged Project.kiteproj deserializes cleanly as v2");
        const auto& pc = packedProj->GetConfig();
        CHECK(pc.SchemaVersion == 2 && !pc.RuntimeSnapshot.empty() &&
              pc.DefaultCookProfile == "Shipping" && pc.IncludedScenes.size() == 1 && pc.DynamicAssetRoots.size() == 1 &&
              pc.LayerNames[3] == "GameplayActors" && pc.LayerCollisionMatrix[3] == 42u &&
              std::abs(pc.PhysicsSettings.Gravity.y - (-3.5f)) < 1e-4f &&
              pc.PhysicsSettings.MaxFixedSubsteps == 6 &&
              pc.PhysicsSettings.CollisionSteps == 2 &&
              pc.InputActions.size() == 1 && pc.InputActions[0].Name == "Jump" &&
              pc.InputAxes.size() == 1 && pc.InputAxes[0].Name == "LookX",
              "Packaged Project.kiteproj preserves M17 layer/input config and v2 fields");
        CHECK(goodReceipt.find("\"runtimeSnapshot\": \"" + pc.RuntimeSnapshot + "\"") != std::string::npos,
              "ExportReceipt.json records exact RuntimeSnapshot hash");
    }
    package.Close();
    Write(built.GenerationDirectory / "project/assets/fixture.txt", "mixed generation");
    CHECK(!Kite::ProjectCooker::CookProject(settings).Success, "Modified frozen data is rejected");
    CHECK(Read(cooked.PackagePath) == goodPackage, "Rejected generation preserves successful package");
    Write(built.GenerationDirectory / "project/assets/fixture.txt", "authored content");
    Write(built.GenerationDirectory / "project/assets/injected.kitebin", "unrelated binary");
    CHECK(!Kite::ProjectCooker::CookProject(settings).Success, "Untracked binary caches cannot enter a frozen package");
    std::filesystem::remove(built.GenerationDirectory / "project/assets/injected.kitebin");
    const auto playerBytes = Read(built.ExecutableDirectory / "KiteRuntime.exe");
    Write(built.ExecutableDirectory / "KiteRuntime.exe", "stale artifact");
    CHECK(!Kite::ProjectCooker::CookProject(settings).Success, "Stale artifact receipt is rejected");
    Write(built.ExecutableDirectory / "KiteRuntime.exe", playerBytes);
    auto overlap = settings; overlap.OutputDirectory = project / "assets/Export";
    CHECK(!Kite::BindRuntimeExport(request, built, overlap, error), "Original authored asset roots remain protected");
    overlap.OutputDirectory = project / "Scripts/Export";
    CHECK(!Kite::BindRuntimeExport(request, built, overlap, error), "Authored script roots remain protected");
    overlap.OutputDirectory = engine / "Engine/Export";
    CHECK(!Kite::BindRuntimeExport(request, built, overlap, error), "Authored Engine source roots remain protected");
    auto dataOnly = settings; dataOnly.OutputDirectory = project / "CookOnly"; dataOnly.Preflight = {};
    CHECK(Kite::BindRuntimeCook(request, dataOnly, error), error);
    CHECK(Kite::ProjectCooker::CookProject(dataOnly).Success, "Asset-only cook uses a frozen product snapshot without a compiler");
    Write(dataOnly.ShaderDirectory / "injected.hlsl", "untracked shader");
    CHECK(!Kite::ProjectCooker::CookProject(dataOnly).Success, "Asset-only resource inventory rejects injected shaders");
    std::filesystem::remove(dataOnly.ShaderDirectory / "injected.hlsl");
    auto collision = settings; collision.OutputDirectory = project / "foreign"; Write(collision.OutputDirectory / "mine.txt", "owned by user");
    CHECK(!Kite::ProjectCooker::CookProject(collision).Success && Read(collision.OutputDirectory / "mine.txt") == "owned by user", "Foreign output collision is preserved");
    auto copyFailure = settings; copyFailure.Preflight = {};
    copyFailure.ExecutableDirectory = root / "missing-player";
    CHECK(!Kite::ProjectCooker::CookProject(copyFailure).Success && Read(cooked.PackagePath) == goodPackage, "Copy preflight failure preserves export");
    auto lateFailure = settings; int checks = 0;
    lateFailure.Preflight = [&](std::string& diagnostic) { if (++checks == 2) { diagnostic = "Content changed before commit"; return false; } return true; };
    CHECK(!Kite::ProjectCooker::CookProject(lateFailure).Success && Read(cooked.PackagePath) == goodPackage, "Late failure rolls back staged export");
    Write(control / "fail", "fail");
    const auto failed = Kite::BuildRuntime(request, cancel);
    CHECK(!failed.Success && failed.ExitCode != 0 && Read(settings.OutputDirectory / "KiteRuntime.exe") == goodPlayer, "Compiler failure preserves successful export");
    std::filesystem::remove(control / "fail"); Write(control / "slow", "slow");
    auto pending = std::async(std::launch::async, [&] { return Kite::BuildRuntime(request, cancel); });
    std::this_thread::sleep_for(std::chrono::seconds(2)); cancel = true;
    CHECK(pending.wait_for(std::chrono::seconds(8)) == std::future_status::ready, "Cancellation kills owned process tree promptly");
    CHECK(!pending.get().Success && Read(cooked.PackagePath) == goodPackage, "Cancellation preserves successful export");
    {
        const auto badStageProj = root / "bad_stage_project";
        Write(badStageProj / "Project.kiteproj", config);
        Write(badStageProj / "assets/scenes/Start.kitescene",
              "Scene: Start\nEntities:\n  - Entity: 99\n    TagComponent:\n      Tag: Bad\n    ScriptStackComponent:\n      - Slot: 1\n        ScriptName: MissingStagedScriptSymbol\n        Enabled: true\n        ExecutionOrder: 0\n");
        Write(badStageProj / "assets/scenes/Bonus.kitescene", "Scene: Bonus\nEntities:\n");
        Kite::CookSettings badStageSettings;
        badStageSettings.ProjectPath = badStageProj / "Project.kiteproj";
        badStageSettings.AssetDirectory = badStageProj / "assets";
        badStageSettings.OutputDirectory = settings.OutputDirectory;
        badStageSettings.ExecutableDirectory = built.ExecutableDirectory;
        badStageSettings.CopyExecutables = true;
        badStageSettings.RequireScriptsDll = false;
        badStageSettings.BakeMeshesToBinary = false;
        badStageSettings.IncludeShaders = false;
        badStageSettings.VerifyStagedRuntimeContent = true;
        const auto badStageRes = Kite::ProjectCooker::CookProject(badStageSettings);
        CHECK(!badStageRes.Success && !badStageRes.VerifiedRuntimeContent,
              "Staged KiteRuntime --check-content failure aborts export publication");
        CHECK(Read(cooked.PackagePath) == goodPackage && Read(cooked.ReceiptPath) == goodReceipt,
              "Staged validation failure preserves prior valid Data.kitepak and ExportReceipt.json");
    }
    {
        std::atomic_bool workerCancel{ false };
        Kite::CookSettings asyncCancelSettings = settings;
        asyncCancelSettings.Preflight = {};
        asyncCancelSettings.CancelFlag = &workerCancel;
        auto worker = std::async(std::launch::async, [&]() {
            return Kite::ProjectCooker::CookProject(asyncCancelSettings, [&](const std::string&, float) {
                workerCancel.store(true);
            });
        });
        CHECK(worker.wait_for(std::chrono::seconds(15)) == std::future_status::ready,
              "Async ProjectCooker worker exits promptly on cancellation");
        const auto cancelRes = worker.get();
        CHECK(!cancelRes.Success && cancelRes.Cancelled,
              "Async ProjectCooker reports Cancelled=true when aborted mid-cook");
        CHECK(Read(cooked.PackagePath) == goodPackage && Read(cooked.ReceiptPath) == goodReceipt,
              "Async cook worker cancellation preserves prior valid export untouched");
        bool leftoverTempDirs = false;
        for (const auto& entry : std::filesystem::directory_iterator(settings.OutputDirectory.parent_path())) {
            const auto fname = entry.path().filename().string();
            if (fname.rfind("Export.staging-", 0) == 0 || fname.rfind("Export.previous-", 0) == 0) {
                leftoverTempDirs = true;
            }
        }
        CHECK(!leftoverTempDirs, "Cancelled cook cleans up all temporary staging/previous directories");
    }
    Write(project / "Project.kiteproj", "Project:\n  SchemaVersion: 2\n  AssetDirectory: assets\n  StartScene: missing.kitescene\n");
    CHECK(!Kite::FreezeRuntimeBuildRequest(request, error), "Missing required startup content is rejected before compiler dispatch");
    Write(project / "Project.kiteproj", "Project:\n  SchemaVersion: 2\n  AssetDirectory: assets\n  StartScene: scenes/Start.kitescene\n  IncludedScenes:\n    - scenes/MissingIncluded.kitescene\n");
    CHECK(!Kite::FreezeRuntimeBuildRequest(request, error), "Missing required included scene is rejected before compiler dispatch");
    Write(project / "Plugins/Content/Payload/fixture.dat", "selected plugin content");
    Write(project / "Plugins/Content/Content.kiteplugin", R"({"schema":1,"id":"test.content","name":"Content","version":"1.0.0","modules":[{"name":"ContentData","kind":"content","sourceRoot":"Payload"}]})");
    Write(project / "Project.kiteproj", config + "    - test.content\n");
    CHECK(Kite::FreezeRuntimeBuildRequest(request, error), error);
    Kite::CookSettings contentOnly; contentOnly.OutputDirectory = project / "ContentCook"; contentOnly.IncludeShaders = false;
    CHECK(Kite::BindRuntimeCook(request, contentOnly, error), error);
    cooked = Kite::ProjectCooker::CookProject(contentOnly); CHECK(cooked.Success, cooked.ErrorMessage);
    CHECK(package.Open(cooked.PackagePath), "Open content-only package");
    CHECK(package.ReadEntryAsText("Plugins/test.content/fixture.dat") == "selected plugin content", "Selected plugin content is mounted in an asset-only cook"); package.Close();
    std::cout << "Frozen selection/content, static receipt, transactional failures/collision/cancellation: PASS\n";
    return 0;
}
