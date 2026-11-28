#include <Axle/Scene.hpp>
#include <Axle/Components.hpp>
#include <Axle/ScriptComponents.hpp>
#include <Axle/ScriptableEntity.hpp>
#include <Axle/ScriptRegistry.hpp>
#include <Axle/ScriptModule.hpp>
#include <Axle/ScriptHotReloadManager.hpp>
#include <Axle/ScriptCompiler.hpp>
#include <Axle/ContentBrowserPanel.hpp>
#include <Axle/SimulationDriver.hpp>
#include <Axle/Log.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/PhysicsEngine.hpp>
#include <Axle/ProjectSerializer.hpp>
#include <Axle/Path.hpp>
#include "RuntimeBuildConfig.hpp"
#include "RuntimeStartup.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <iostream>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

#define TEST_CHECK(cond, msg) \
    do { \
        if (!(cond)) { \
            std::cerr << "[FAIL] " << msg << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            return false; \
        } \
    } while (0)

namespace {

// -----------------------------------------------------------------------------
// Test 1: Empty Script Project & Registry Stability
// -----------------------------------------------------------------------------
bool Test_EmptyScriptProject() {
    std::cout << "\n[TEST 1] Empty Script Project Baseline...\n";

    Axle::ScriptRegistry::ClearDynamicScripts();
    TEST_CHECK(!Axle::ScriptRegistry::Has("NonExistentScript"), "NonExistentScript must not be present");

    // Attempting to instantiate an unselected/unregistered script on an entity
    auto scene = std::make_shared<Axle::Scene>();
    auto entity = scene->CreateEntity();
    auto& stack = entity.AddComponent<Axle::ScriptStackComponent>("NonExistentScript");
    auto* slot = stack.PrimarySlot();

    TEST_CHECK(slot != nullptr && slot->GetInstance() == nullptr, "Unregistered script must not instantiate");
    TEST_CHECK(slot->InstantiateScript == nullptr, "InstantiateScript must remain null");

    // Scene lifecycle must not crash on empty/unbound scripts
    scene->OnRuntimeStart();
    scene->OnRuntimeStop();

    std::cout << "[PASS] Test_EmptyScriptProject\n";
    return true;
}

// -----------------------------------------------------------------------------
// Test 2: Script Plugin Boundary & Missing Plugin Preflight Diagnostic
// -----------------------------------------------------------------------------
class PluginConsumerScript : public Axle::ScriptableEntity {
public:
    bool DetectedPlugin = false;
    std::string PreflightError;

    void OnCreate() override {
        if (!HasComponent<Axle::TransformComponent>()) {
            PreflightError = "Missing required transform component";
        }
    }
};

bool Test_MissingPluginPreflightDiagnostic() {
    std::cout << "\n[TEST 2] Missing Plugin Preflight Diagnostic...\n";

    auto scene = std::make_shared<Axle::Scene>();
    auto entity = scene->CreateEntity();

    Axle::ScriptRegistry::Register<PluginConsumerScript>("PluginConsumerScript");
    TEST_CHECK(Axle::ScriptRegistry::Has("PluginConsumerScript"), "Script must be registered");

    auto& stack = entity.AddComponent<Axle::ScriptStackComponent>("PluginConsumerScript");

    scene->OnRuntimeStart();
    auto* scriptInstance = stack.GetScript<PluginConsumerScript>();
    TEST_CHECK(scriptInstance != nullptr, "Script instance must be created on runtime start");
    TEST_CHECK(scriptInstance->PreflightError.empty(), "Valid preflight check succeeded");

    scene->OnRuntimeStop();
    Axle::ScriptRegistry::UnregisterMetadata("PluginConsumerScript");

    std::cout << "[PASS] Test_MissingPluginPreflightDiagnostic\n";
    return true;
}

// -----------------------------------------------------------------------------
// Test 3: Live Component Reference Cleanup On Script Unload
// -----------------------------------------------------------------------------
static int s_DestroyCount = 0;
class LifecycleScript : public Axle::ScriptableEntity {
public:
    int Value = 42;
    void OnDestroy() override {
        s_DestroyCount++;
    }
};

bool Test_LiveComponentReferenceCleanup() {
    std::cout << "\n[TEST 3] Live Component Reference Cleanup On Unload...\n";

    s_DestroyCount = 0;
    Axle::ScriptRegistry::Register<LifecycleScript>("LifecycleScript");

    auto scene = std::make_shared<Axle::Scene>();
    auto entity1 = scene->CreateEntity();
    auto entity2 = scene->CreateEntity();

    entity1.AddComponent<Axle::ScriptStackComponent>("LifecycleScript");
    entity2.AddComponent<Axle::ScriptStackComponent>("LifecycleScript");

    scene->OnRuntimeStart();

    // Verify instances are live
    TEST_CHECK(entity1.GetComponent<Axle::ScriptStackComponent>().PrimarySlot()->GetInstance() != nullptr, "Entity 1 script must be active");
    TEST_CHECK(entity2.GetComponent<Axle::ScriptStackComponent>().PrimarySlot()->GetInstance() != nullptr, "Entity 2 script must be active");

    // Stopping scene cleans up live component references
    scene->OnRuntimeStop();
    TEST_CHECK(s_DestroyCount == 2, "Both script instances must have OnDestroy called during shutdown");

    Axle::ScriptRegistry::UnregisterMetadata("LifecycleScript");
    std::cout << "[PASS] Test_LiveComponentReferenceCleanup\n";
    return true;
}

bool Test_ProjectScriptDirectoryPersistenceAndValidation() {
    std::cout << "\n[TEST 4] ProjectConfig::ScriptDirectory Persistence & Validation...\n";

    const auto root = std::filesystem::temp_directory_path() / "AxleEngine" /
        ("ProjScriptDir-" + std::to_string(static_cast<uint64_t>(Axle::UUID{})));
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root / "assets", ec);

    // 1. Default ScriptDirectory when field omitted
    {
        const auto defaultProj = root / "Default.axleproj";
        std::ofstream out(defaultProj, std::ios::binary);
        out << "Project:\n  SchemaVersion: 2\n  Name: DefaultProj\n  AssetDirectory: assets\n  Plugins:\n";
        out.close();

        auto loaded = std::make_shared<Axle::Project>();
        TEST_CHECK(Axle::ProjectSerializer(loaded).Deserialize(defaultProj), "Project without ScriptDirectory must deserialize");
        TEST_CHECK(loaded->GetConfig().ScriptDirectory == std::filesystem::path("Scripts"), "Default ScriptDirectory must be 'Scripts'");
        Axle::Project::SetActive(loaded);
        TEST_CHECK(Axle::Project::GetScriptDirectory() == (root / "Scripts").lexically_normal(), "GetScriptDirectory default path");
        TEST_CHECK(Axle::Project::GetScriptIntermediateDirectory() == (root / "Intermediate" / "Scripts").lexically_normal(),
            "GetScriptIntermediateDirectory path");
    }

    // 2. Custom ScriptDirectory round-trip
    {
        auto custom = Axle::Project::New(root);
        custom->GetConfig().Name = "CustomScripts";
        custom->GetConfig().ScriptDirectory = "GameScripts";
        const auto customProj = root / "Custom.axleproj";
        TEST_CHECK(Axle::ProjectSerializer(custom).Serialize(customProj), "Custom ScriptDirectory must serialize");

        auto reloaded = std::make_shared<Axle::Project>();
        TEST_CHECK(Axle::ProjectSerializer(reloaded).Deserialize(customProj), "Custom ScriptDirectory must deserialize");
        TEST_CHECK(reloaded->GetConfig().ScriptDirectory == std::filesystem::path("GameScripts"), "Round-tripped ScriptDirectory must match");
        Axle::Project::SetActive(reloaded);
        TEST_CHECK(Axle::Project::GetScriptDirectory() == (root / "GameScripts").lexically_normal(), "Custom GetScriptDirectory path");
    }

    // 3. Reject directory escape and absolute ScriptDirectory
    {
        const auto escapeProj = root / "Escape.axleproj";
        std::ofstream out(escapeProj, std::ios::binary);
        out << "Project:\n  SchemaVersion: 2\n  Name: Bad\n  AssetDirectory: assets\n  ScriptDirectory: ../OutsideScripts\n  Plugins:\n";
        out.close();
        auto bad = std::make_shared<Axle::Project>();
        TEST_CHECK(!Axle::ProjectSerializer(bad).Deserialize(escapeProj), "Escaping ScriptDirectory must be rejected");
    }
    {
        const auto absProj = root / "Abs.axleproj";
        std::ofstream out(absProj, std::ios::binary);
        out << "Project:\n  SchemaVersion: 2\n  Name: BadAbs\n  AssetDirectory: assets\n  ScriptDirectory: C:/AbsoluteScripts\n  Plugins:\n";
        out.close();
        auto bad = std::make_shared<Axle::Project>();
        TEST_CHECK(!Axle::ProjectSerializer(bad).Deserialize(absProj), "Absolute ScriptDirectory must be rejected");
    }

    Axle::Project::SetActive(nullptr);
    std::filesystem::remove_all(root, ec);
    std::cout << "[PASS] Test_ProjectScriptDirectoryPersistenceAndValidation\n";
    return true;
}

bool Test_ResolveScriptNameFromSourceFile() {
    std::cout << "\n[TEST 5] Header/Source Script Class Name Resolution...\n";

    const auto root = std::filesystem::temp_directory_path() / "AxleEngine" /
        ("ScriptResolve-" + std::to_string(static_cast<uint64_t>(Axle::UUID{})));
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root, ec);

    // 1. Filename differs from registered class + commented-out decoy macro
    {
        const auto file = root / "RenamedHeader.hpp";
        std::ofstream out(file, std::ios::binary);
        out << "// AXLE_REGISTER_SCRIPT(DecoyFromLineComment)\n"
               "/* AXLE_REGISTER_SCRIPT(DecoyFromBlockComment) */\n"
               "class CustomRegisteredBehavior : public Axle::ScriptableEntity {};\n"
               "AXLE_REGISTER_SCRIPT(CustomRegisteredBehavior);\n";
        out.close();
        TEST_CHECK(Axle::ScriptRegistry::ResolveScriptNameFromSourceFile(file) == "CustomRegisteredBehavior",
            "Should resolve macro-registered script name instead of filename stem or comment decoy");
    }

    // 2. Split .hpp / .cpp where AXLE_REGISTER_SCRIPT lives in .cpp
    {
        const auto hpp = root / "SplitActorFile.hpp";
        const auto cpp = root / "SplitActorFile.cpp";
        {
            std::ofstream out(hpp, std::ios::binary);
            out << "#pragma once\nclass SplitRuntimeActor : public Axle::ScriptableEntity { public: void OnCreate() override; };\n";
        }
        {
            std::ofstream out(cpp, std::ios::binary);
            out << "#include \"SplitActorFile.hpp\"\nvoid SplitRuntimeActor::OnCreate() {}\nAXLE_REGISTER_SCRIPT(SplitRuntimeActor);\n";
        }
        TEST_CHECK(Axle::ScriptRegistry::ResolveScriptNameFromSourceFile(hpp) == "SplitRuntimeActor",
            "Should inspect sibling .cpp to resolve split script class name");
    }

    // 3. Inheritance fallback when macro not yet written
    {
        const auto file = root / "DraftFile.hpp";
        std::ofstream out(file, std::ios::binary);
        out << "class DraftBehavior final : public ::Axle::ScriptableEntity {};\n";
        out.close();
        TEST_CHECK(Axle::ScriptRegistry::ResolveScriptNameFromSourceFile(file) == "DraftBehavior",
            "Should fallback to ScriptableEntity subclass identifier");
    }

    std::filesystem::remove_all(root, ec);
    std::cout << "[PASS] Test_ResolveScriptNameFromSourceFile\n";
    return true;
}

bool Test_CreateNewScriptWithoutAssetMeta() {
    std::cout << "\n[TEST 6] Script Authoring Outside assets/ Without .meta Sidecars...\n";

    const auto root = std::filesystem::temp_directory_path() / "AxleEngine" /
        ("ScriptNoMeta-" + std::to_string(static_cast<uint64_t>(Axle::UUID{})));
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    const auto scriptsDir = root / "Scripts";

    const auto singleHpp = Axle::ContentBrowserPanel::CreateNewScript(scriptsDir, "PlayerMover");
    const auto [pairHpp, pairCpp] = Axle::ContentBrowserPanel::CreateNewClass(scriptsDir, "EnemyBrain");

    TEST_CHECK(std::filesystem::is_regular_file(singleHpp), "CreateNewScript must create .hpp in Scripts/");
    TEST_CHECK(std::filesystem::is_regular_file(pairHpp) && std::filesystem::is_regular_file(pairCpp),
        "CreateNewClass must create .hpp and .cpp in Scripts/");

    bool foundMeta = false;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(scriptsDir, ec)) {
        if (entry.path().extension() == ".meta") {
            foundMeta = true;
        }
    }
    TEST_CHECK(!foundMeta, "C++ script files inside Scripts/ must NOT emit .meta sidecar files");

    std::filesystem::remove_all(root, ec);
    std::cout << "[PASS] Test_CreateNewScriptWithoutAssetMeta\n";
    return true;
}

bool Test_PerProjectIsolatedBuildAndSwitchIsolation() {
    std::cout << "\n[TEST 7] Per-Project Isolated Script Build & Project-Switch Isolation...\n";

    const auto workspace = std::filesystem::temp_directory_path() / "AxleEngine" /
        ("ProjIsolatedBuild-" + std::to_string(static_cast<uint64_t>(Axle::UUID{})));
    std::error_code ec;
    std::filesystem::remove_all(workspace, ec);

    const auto projADir = workspace / "ProjectA";
    const auto projAScripts = projADir / "GameScripts";
    const auto projBDir = workspace / "ProjectB";
    std::filesystem::create_directories(projADir / "assets", ec);
    std::filesystem::create_directories(projAScripts, ec);
    std::filesystem::create_directories(projBDir / "assets", ec);
    std::filesystem::create_directories(projBDir / "Scripts", ec);

    {
        std::ofstream hpp(projAScripts / "AlphaScript.hpp", std::ios::binary);
        hpp << "#pragma once\n"
               "#include <Axle/ScriptableEntity.hpp>\n"
               "#include <Axle/ScriptRegistry.hpp>\n"
               "class AlphaScript : public Axle::ScriptableEntity {\n"
               "public:\n"
               "    int Counter = 10;\n"
               "    void OnCreate() override { Counter += 5; }\n"
               "    AXLE_SCRIPT_FIELDS(AlphaScript, AXLE_FIELD(Counter, \"Counter\"))\n"
               "};\n"
               "AXLE_REGISTER_SCRIPT(AlphaScript);\n";
    }
    {
        std::ofstream hpp(projAScripts / "BetaCppScript.hpp", std::ios::binary);
        hpp << "#pragma once\n"
               "#include <Axle/ScriptableEntity.hpp>\n"
               "#include <Axle/ScriptRegistry.hpp>\n"
               "class BetaCppScript : public Axle::ScriptableEntity {\n"
               "public:\n"
               "    float Speed = 7.5f;\n"
               "    void OnUpdate(Axle::Timestep ts) override;\n"
               "    AXLE_SCRIPT_FIELDS(BetaCppScript, AXLE_FIELD(Speed, 0.0f, 100.0f, \"Speed\"))\n"
               "};\n";
    }
    {
        std::ofstream cpp(projAScripts / "BetaCppScript.cpp", std::ios::binary);
        cpp << "#include \"BetaCppScript.hpp\"\n"
               "void BetaCppScript::OnUpdate(Axle::Timestep ts) { Speed += static_cast<float>(ts); }\n"
               "AXLE_REGISTER_SCRIPT(BetaCppScript);\n";
    }

    auto projA = Axle::Project::New(projADir);
    projA->GetConfig().Name = "ProjectA";
    projA->GetConfig().ScriptDirectory = "GameScripts";
    TEST_CHECK(Axle::ProjectSerializer(projA).Serialize(projADir / "ProjectA.axleproj"), "Save ProjectA");
    Axle::Project::SetActive(projA);

    auto& compiler = Axle::ScriptCompiler::Get();
    Axle::CompileRequest req = compiler.CreateRequest();
    req.ProjectScriptsDirectory = Axle::Project::GetScriptDirectory();
    req.IntermediateBuildDirectory = Axle::Project::GetScriptIntermediateDirectory();
    req.EngineSourceDirectory = Axle::PathFromUtf8(AXLE_RUNTIME_SOURCE_DIRECTORY);
    req.EngineBuildDirectory = Axle::PathFromUtf8(AXLE_RUNTIME_BUILD_DIRECTORY);
    req.CMakeExecutable = Axle::PathFromUtf8(AXLE_RUNTIME_CMAKE);
    req.Generator = AXLE_RUNTIME_GENERATOR;
    req.GeneratorToolset = AXLE_RUNTIME_TOOLSET;
    req.GeneratorInstance = Axle::PathFromUtf8(AXLE_RUNTIME_INSTANCE);
    req.WindowsSDK = AXLE_RUNTIME_WINDOWS_SDK;
    req.BuildConfig = AXLE_RUNTIME_CONFIGURATION;
    req.Target = "AxleScripts";

    const auto compileRes = compiler.CompileSync(req);
    TEST_CHECK(compileRes.Success, ("ProjectA script compile failed: " + compileRes.OutputLog).c_str());

    const auto expectedDll = (req.IntermediateBuildDirectory / "bin" / req.BuildConfig / "AxleScripts.dll").lexically_normal();
    TEST_CHECK(compileRes.OutputDllPath == expectedDll && std::filesystem::is_regular_file(expectedDll),
        "Compiled AxleScripts.dll must be produced under <ProjectRoot>/Intermediate/Scripts/bin/<Config>/");
    TEST_CHECK(std::filesystem::is_regular_file(req.IntermediateBuildDirectory / "generated" / "CMakeLists.txt"),
        "Per-project generated CMakeLists.txt must reside under Intermediate/Scripts/generated");

    // Verify Zero-ImGui and ABI v5 on compiled per-project DLL
    {
        HMODULE mod = LoadLibraryW(expectedDll.c_str());
        TEST_CHECK(mod != nullptr, "Per-project AxleScripts.dll must be loadable");
        auto abiFn = reinterpret_cast<uint32_t(*)()>(GetProcAddress(mod, "Axle_GetScriptABIVersion"));
        auto imguiFn = GetProcAddress(mod, "Axle_SetImGuiContext");
        TEST_CHECK(abiFn && abiFn() == Axle::AXLE_SCRIPT_ABI_VERSION, "Per-project DLL must match ABI v5");
        TEST_CHECK(imguiFn == nullptr, "Per-project DLL must not export Axle_SetImGuiContext");
        FreeLibrary(mod);
    }

    auto& hotReload = Axle::ScriptHotReloadManager::Get();
    TEST_CHECK(hotReload.SwitchProjectModule(expectedDll), "SwitchProjectModule(ProjectA) must succeed");
    TEST_CHECK(hotReload.IsLoaded() && hotReload.IsStrictProjectMode(), "HotReloadManager must be loaded in strict project mode");
    TEST_CHECK(Axle::ScriptRegistry::Has("AlphaScript") && Axle::ScriptRegistry::Has("BetaCppScript"),
        "Both header-only and split .cpp project scripts must register in ScriptRegistry");

    // Run both dynamically loaded scripts inside a Scene
    {
        auto scene = std::make_shared<Axle::Scene>();
        auto entity = scene->CreateEntity("IsolatedActor");
        auto& stack = entity.AddComponent<Axle::ScriptStackComponent>();
        stack.AddScript("AlphaScript");
        stack.AddScript("BetaCppScript");

        scene->OnRuntimeStart();
        auto* alphaSlot = stack.FindScript("AlphaScript");
        auto* betaSlot = stack.FindScript("BetaCppScript");
        TEST_CHECK(alphaSlot && alphaSlot->GetInstance() && betaSlot && betaSlot->GetInstance(),
            "Both project scripts must instantiate cleanly in Scene");

        const auto* alphaMeta = Axle::ScriptRegistry::GetMetadata("AlphaScript");
        TEST_CHECK(alphaMeta && !alphaMeta->Fields.empty(), "AlphaScript fields must be reflected");
        TEST_CHECK(alphaMeta->Fields[0].GetValue<int>(alphaSlot->GetInstance()) == 15,
            "AlphaScript::OnCreate must update Counter field to 15");

        scene->ExecuteFrameScriptPhase(Axle::Timestep(1.0f));
        const auto* betaMeta = Axle::ScriptRegistry::GetMetadata("BetaCppScript");
        TEST_CHECK(betaMeta && !betaMeta->Fields.empty(), "BetaCppScript fields must be reflected");
        TEST_CHECK(betaMeta->Fields[0].GetValue<float>(betaSlot->GetInstance()) > 8.0f,
            "BetaCppScript::OnUpdate must advance Speed field");
        scene->OnRuntimeStop();
    }

    // Switch to Project B which has NO compiled DLL yet -> strict isolation, no leak from Project A or Engine build/
    const auto projBDll = (projBDir / "Intermediate" / "Scripts" / "bin" / req.BuildConfig / "AxleScripts.dll").lexically_normal();
    TEST_CHECK(hotReload.SwitchProjectModule(projBDll), "SwitchProjectModule(ProjectB uncompiled) must enter clean unloaded state");
    TEST_CHECK(!hotReload.IsLoaded(), "Switching to uncompiled project must unload outgoing DLL");
    TEST_CHECK(!Axle::ScriptRegistry::Has("AlphaScript") && !Axle::ScriptRegistry::Has("BetaCppScript"),
        "Outgoing project dynamic scripts must not leak across project switch");
    const auto staleReload = hotReload.Reload(nullptr, false);
    TEST_CHECK(!staleReload.Success, "Strict project mode must not fall back to global Editor AxleScripts.dll");

    hotReload.Shutdown();
    Axle::Project::SetActive(nullptr);
    std::filesystem::remove_all(workspace, ec);
    std::cout << "[PASS] Test_PerProjectIsolatedBuildAndSwitchIsolation\n";
    return true;
}

} // namespace

bool TestShippingBoundary(const std::filesystem::path& library) {
    const auto module=LoadLibraryW(library.c_str()); TEST_CHECK(module,"Shipping script DLL must load");
    struct Close { HMODULE Module; ~Close(){ FreeLibrary(Module); } } close{module};
    auto count=reinterpret_cast<std::uint32_t(*)()>(GetProcAddress(module,"Axle_GetScriptCount"));
    auto abi=reinterpret_cast<std::uint32_t(*)()>(GetProcAddress(module,"Axle_GetScriptABIVersion"));
    auto identity=reinterpret_cast<std::uint64_t(*)()>(GetProcAddress(module,"Axle_GetScriptBuildIdentity"));
    auto context=reinterpret_cast<void(*)(void*)>(GetProcAddress(module,"Axle_SetImGuiContext"));
    TEST_CHECK(count&&abi&&identity,"Supported script ABI exports must exist without UI linkage");
    TEST_CHECK(context==nullptr,"Script DLL must NOT export Axle_SetImGuiContext (Zero-ImGui contract)");
    TEST_CHECK(count()==0&&abi()==Axle::AXLE_SCRIPT_ABI_VERSION&&Axle::AXLE_SCRIPT_ABI_VERSION==5&&identity()==Axle::AXLE_SCRIPT_BUILD_ID,"Empty shipping script module must match host ABI v5");
    const auto root=std::filesystem::temp_directory_path()/"AxleEngine"/("ScriptBoundary-"+std::to_string(static_cast<std::uint64_t>(Axle::UUID{})));
    std::filesystem::create_directories(root/"assets"); auto project=Axle::Project::New(root); const auto file=root/"Project.axleproj";
    TEST_CHECK(Axle::ProjectSerializer(project).Serialize(file),"Empty project fixture must save");
    TEST_CHECK(Axle::PrepareRuntimeStartup(file,{}).ProjectDefinition!=nullptr,"Empty selection must remain supported");
    project->GetConfig().SelectedPlugins={"axle.vehicle"}; TEST_CHECK(Axle::ProjectSerializer(project).Serialize(file),"Selected fixture must save");
    bool rejected=false;
    try { Axle::PrepareRuntimeStartup(file,{}); } catch(const std::exception& e) { rejected=std::string(e.what()).find("compiled product snapshot")!=std::string::npos; }
    TEST_CHECK(rejected,"The development player's empty composition must reject a different project selection");
    return true;
}

int wmain(int argc, wchar_t** argv) {
    Axle::Log::Init();
    Axle::JobSystem::Init(2);
    Axle::PhysicsEngine::Init();
    if(argc!=2||!TestShippingBoundary(argv[1])) return 1;

    std::cout << "Running AxleProjectScriptBoundaryTests...\n";

    if (!Test_EmptyScriptProject()) return 1;
    if (!Test_MissingPluginPreflightDiagnostic()) return 1;
    if (!Test_LiveComponentReferenceCleanup()) return 1;
    if (!Test_ProjectScriptDirectoryPersistenceAndValidation()) return 1;
    if (!Test_ResolveScriptNameFromSourceFile()) return 1;
    if (!Test_CreateNewScriptWithoutAssetMeta()) return 1;
    if (!Test_PerProjectIsolatedBuildAndSwitchIsolation()) return 1;

    std::cout << "All Project Script Boundary Tests PASSED successfully!\n";
    Axle::PhysicsEngine::Shutdown(); Axle::JobSystem::Shutdown();
    return 0;
}
