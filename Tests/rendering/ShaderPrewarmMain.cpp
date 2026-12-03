#include "RenderTestCommon.hpp"
#include <Kite/AssetDSL.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/Components.hpp>
#include <Kite/DerivedCacheStore.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/Package.hpp>
#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/Path.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/VFXGraph.hpp>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace Kite;

namespace {

    struct TempDirGuard {
        std::filesystem::path Root;
        ~TempDirGuard() {
            if (!Root.empty()) {
                std::error_code ec;
                std::filesystem::remove_all(Root, ec);
            }
        }
    };

    KiteMeshSource MakeTriangleMesh() {
        KiteMeshSource mesh;
        mesh.Name = "PrewarmTriangle";
        mesh.Vertices = { { -0.5f, -0.5f, 0.0f }, { 0.5f, -0.5f, 0.0f }, { 0.0f, 0.5f, 0.0f } };
        mesh.Normals = { { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 1.0f } };
        mesh.UVs = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 0.5f, 1.0f } };
        mesh.Indices = { 0u, 1u, 2u };
        return mesh;
    }

    MaterialGraphDocument MakeSampleGraph() {
        auto doc = MaterialGraph::Create("PrewarmGraph");
        doc.Identity = 81002132ULL;
        return doc;
    }

    ParticleEffectDefinition MakeCustomGpuVFX() {
        ParticleEffectDefinition def;
        def.SchemaVersion = 3;
        def.Name = "PrewarmCustomVFX";
        def.Emitters.resize(1);
        auto& ed = def.Emitters[0];
        ed.Id = "em_prewarm";
        ed.Name = "PrewarmEmitter";
        ed.RequestedRoute = VFXExecutionRoute::GPU;
        ed.OutputKind = VFXOutputKind::Billboard;
        ed.Config.MaxParticles = 64u;
        ed.Config.EmissionRate = 10.0f;
        ed.Config.Lifetime = { 1.0f, 1.0f };
        ed.Config.StartSize = { 0.35f, 0.35f };
        ed.Config.EndSize = { 0.1f, 0.1f };
        ed.Config.Modules.Size = true;
        ed.Config.Modules.Color = true;
        ed.VisualGraph = VFXEmitterGraph::CreateDefaultStackEquivalent();

        VFXGraphNode nZero;
        nZero.NodeId = "zero_acc";
        nZero.Kind = VFXGraphNodeKind::Constant;
        nZero.Stage = VFXGraphStage::Update;
        nZero.ConstantValue = VFXTypedValue::FromVec3({ 0.0f, 0.5f, 0.0f });
        ed.VisualGraph.Nodes.push_back(std::move(nZero));
        ed.VisualGraph.Links.push_back({ "l_prewarm", "zero_acc", "value", "ctx_update", "accelOffset" });
        return def;
    }

    bool WriteFixtureProject(const std::filesystem::path& projectRoot,
                             const std::string& backendName,
                             bool includeBadShader = false) {
        const auto assets = projectRoot / "assets";
        std::filesystem::create_directories(assets / "scenes");
        std::filesystem::create_directories(assets / "meshes");
        std::filesystem::create_directories(assets / "materials");
        std::filesystem::create_directories(assets / "vfx");
        std::filesystem::create_directories(assets / "shaders");

        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        // Project config enabling full render pipeline passes
        {
            auto proj = Project::New(projectRoot);
            RENDER_CHECK(bool(proj), "Create Project instance");
            auto& cfg = proj->GetConfig();
            cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
            cfg.Name = "ShaderPrewarmFixture";
            cfg.AssetDirectory = "assets";
            cfg.StartScene = "scenes/Start.kitescene";
            cfg.RHIBackend = backendName;
            cfg.HasAuthoredRenderSettings = true;
            cfg.RenderSettings.EnableShadows = true;
            cfg.RenderSettings.EnableSkybox = true;
            cfg.RenderSettings.EnableToneMapping = true;
            cfg.RenderSettings.EnableFXAA = true;
            cfg.RenderSettings.EnableTAA = true;
            cfg.RenderSettings.EnableGTAO = true;
            cfg.RenderSettings.EnableSSR = true;
            cfg.RenderSettings.EnableBloom = true;
            cfg.RenderSettings.EnableVolumetricFog = true;
            cfg.RenderSettings.EnableDDGI = true;
            cfg.RenderSettings.MSAASamples = 1;
            ProjectSerializer ser(proj);
            RENDER_CHECK(ser.Serialize(projectRoot / "Project.kiteproj"), "Serialize Project.kiteproj");
        }

        // Triangle mesh
        const auto meshPath = assets / "meshes" / "Tri.kitemesh";
        RENDER_CHECK(AssetSerializer::SaveToKiteText(meshPath, MakeTriangleMesh()), "Save Tri.kitemesh");

        // MaterialGraph .kiteasset
        const auto mgPath = assets / "materials" / "PrewarmGraph.kiteasset";
        MaterialGraphDiagnostic mgDiag;
        const auto mgDoc = MakeSampleGraph();
        RENDER_CHECK(MaterialGraph::Save(mgPath, mgDoc, &mgDiag), "Save PrewarmGraph.kiteasset");

        // Custom-graph VFX .kiteasset
        const auto vfxPath = assets / "vfx" / "CustomGpuHook.kiteasset";
        uint64_t vfxUuid = 0;
        std::vector<VFXDiagnostic> vfxDiags;
        RENDER_CHECK(VFXAssetCodec::SaveToFile(PathToUtf8(vfxPath), MakeCustomGpuVFX(), &vfxUuid, &vfxDiags),
                     "Save CustomGpuHook.kiteasset");

        // Custom HLSL + include
        RENDER_CHECK(FileSystem::WriteTextFileAtomically(
                         assets / "shaders" / "PrewarmInc.hlsli",
                         "float4 CustomGain() { return float4(0.25, 0.5, 0.75, 1.0); }\n"),
                     "Write PrewarmInc.hlsli");
        RENDER_CHECK(FileSystem::WriteTextFileAtomically(
                         assets / "shaders" / "CustomSurface.hlsl",
                         includeBadShader
                             ? "THIS IS INVALID HLSL @@@ ;\n"
                             : R"(cbuffer EngineObject : register(b0, space0) {
    column_major float4x4 u_Model;
};
cbuffer EngineScene : register(b1, space0) {
    column_major float4x4 u_ViewProjection;
    float4 u_CameraPosition;
    float4 u_SunDirection;
    float4 u_SunColor;
    column_major float4x4 u_Projection;
    float u_SubsurfaceObjectKey;
};
#include "PrewarmInc.hlsli"
struct VSIn { float3 Position : POSITION; float3 Normal : NORMAL; float2 TexCoord : TEXCOORD0; };
struct VSOut { float4 Position : SV_POSITION; float2 TexCoord : TEXCOORD0; };
VSOut VSMain(VSIn input) {
    VSOut o;
    o.Position = mul(u_ViewProjection, mul(u_Model, float4(input.Position, 1.0)));
    o.TexCoord = input.TexCoord;
    return o;
}
float4 PSMain(VSOut input) : SV_TARGET {
    return CustomGain();
}
)"),
                     "Write CustomSurface.hlsl");

        // Scene referencing mesh + MaterialGraph + CustomGPU VFX
        Scene scene;
        {
            auto cam = scene.CreateEntity("MainCamera");
            cam.GetComponent<TransformComponent>().Translation = { 0.0f, 1.5f, 5.0f };
            auto& cc = cam.AddComponent<CameraComponent>();
            cc.Primary = true;
        }
        {
            auto sun = scene.CreateEntity("Sun");
            sun.GetComponent<TransformComponent>().Rotation = { 0.9f, -0.35f, 0.2f, 0.0f };
            sun.AddComponent<DirectionalLightComponent>();
        }
        {
            auto ent = scene.CreateEntity("GraphTri");
            auto& mc = ent.AddComponent<MeshComponent>();
            mc.AssetPath = "meshes/Tri.kitemesh";
            auto& mat = ent.AddComponent<MaterialComponent>();
            mat.SetMaterialGraphAsset(mgDoc.Identity, "materials/PrewarmGraph.kiteasset");
        }
        {
            auto vfxEnt = scene.CreateEntity("CustomGpuVfx");
            auto& vc = vfxEnt.AddComponent<VFXComponent>();
            vc.SetReference(vfxUuid, "vfx/CustomGpuHook.kiteasset");
        }
        RENDER_CHECK(SceneSerializer(&scene).Serialize(assets / "scenes" / "Start.kitescene"),
                     "Serialize Start.kitescene");

        AssetManager::Shutdown();
        return true;
    }

#ifdef _WIN32
    bool RunChildExecutable(const std::filesystem::path& exePath,
                            const std::filesystem::path& workingDir,
                            const std::string& args,
                            const std::filesystem::path& logFile,
                            uint32_t timeoutMs,
                            uint32_t& outExitCode,
                            std::string& outLog) {
        outExitCode = 1;
        outLog.clear();

        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;

        HANDLE logHandle = CreateFileW(
            logFile.c_str(),
            GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            &sa,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (logHandle == INVALID_HANDLE_VALUE) {
            return false;
        }

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = logHandle;
        si.hStdError = logHandle;
        si.hStdInput = INVALID_HANDLE_VALUE;

        const std::wstring cmdLine = L"\"" + exePath.wstring() + L"\" " +
            std::filesystem::path(args).wstring();
        std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
        cmdBuf.push_back(L'\0');

        PROCESS_INFORMATION pi{};
        const BOOL ok = CreateProcessW(
            nullptr,
            cmdBuf.data(),
            nullptr,
            nullptr,
            TRUE,
            CREATE_NO_WINDOW,
            nullptr,
            workingDir.c_str(),
            &si,
            &pi);
        CloseHandle(logHandle);
        if (!ok) {
            return false;
        }

        const DWORD waitRes = WaitForSingleObject(pi.hProcess, timeoutMs);
        if (waitRes == WAIT_TIMEOUT) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 5000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return false;
        }

        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        outExitCode = static_cast<uint32_t>(code);

        std::ifstream in(logFile, std::ios::binary);
        if (in.is_open()) {
            std::ostringstream ss;
            ss << in.rdbuf();
            outLog = ss.str();
        }
        return true;
    }
#endif

    bool TestCPU() {
        // 1. ParseBackends validation
        {
            std::vector<ShaderPrewarmBackend> parsed;
            std::string err;
            RENDER_CHECK(ShaderPrewarmer::ParseBackends("dx12,vulkan", parsed, err) && parsed.size() == 2 &&
                         parsed[0] == ShaderPrewarmBackend::DX12 && parsed[1] == ShaderPrewarmBackend::Vulkan,
                         "ParseBackends parses dx12,vulkan cleanly");
            RENDER_CHECK(ShaderPrewarmer::ParseBackends("opengl", parsed, err) && parsed.size() == 1 &&
                         parsed[0] == ShaderPrewarmBackend::OpenGL,
                         "ParseBackends parses opengl cleanly");
            RENDER_CHECK(!ShaderPrewarmer::ParseBackends("dx12,bogus_api", parsed, err) && !err.empty(),
                         "ParseBackends rejects unknown backend token with error");
        }

        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto tempBase = std::filesystem::temp_directory_path();
        TempDirGuard guard{ tempBase / ("kite_m21_b32_cpu_" + stamp) };
        const auto goodRoot = guard.Root / "good";
        RENDER_CHECK(WriteFixtureProject(goodRoot, "Direct3D12", false), "Author valid CPU fixture project");

        // 2. Full strict Engine shader inventory + MaterialGraph (13x2) + VFX + Custom prewarm
        DerivedCacheStore dcache(goodRoot / "Intermediate" / "DerivedCache");
        ShaderPrewarmRequest req;
        req.ShaderDirectory = KITE_SHADER_DIR;
        req.AssetDirectory = goodRoot / "assets";
        req.TargetBackends = "dx12,vulkan";
        req.MaterialGraphAssets = { goodRoot / "assets" / "materials" / "PrewarmGraph.kiteasset" };
        req.ParticleEmitterAssets = { goodRoot / "assets" / "vfx" / "CustomGpuHook.kiteasset" };
        req.CustomShaderAssets = { goodRoot / "assets" / "shaders" / "CustomSurface.hlsl" };
        req.IncludeEngineShaders = true;
        req.StrictEngineInventory = true;
        req.DerivedCache = &dcache;

        const auto cold = ShaderPrewarmer::Prewarm(req);
        if (!cold.Success) {
            std::cerr << "Cold Prewarm failed: " << cold.ErrorMessage << "\n";
        }
        RENDER_CHECK(cold.Success && cold.CacheHits == 0 && cold.CacheMisses > 0,
                     "Cold prewarm compiles full inventory cleanly with cache misses");
        RENDER_CHECK(cold.EngineShadersCompiled > 0 && cold.InlineShadersCompiled > 0 &&
                     cold.MaterialGraphBlobsCompiled == 32 && cold.VFXGraphBlobsCompiled == 4 &&
                     cold.CustomShadersCompiled == 4,
                     "Cold prewarm compiles Engine, inline, MaterialGraph (16x2 incl. ReceiverPrep & Bindless), VFX (2x2), and custom blobs");

        auto hasArtifactLabel = [&](const std::string& label) {
            return std::any_of(cold.Artifacts.begin(), cold.Artifacts.end(), [&](const ShaderPrewarmArtifact& art) {
                return art.Label == label;
            });
        };
        for (const char* expectedLabel : {
                 "OctahedralPrefilter.hlsl:PrefilterOctahedralMipCS",
                 "OctahedralPrefilter.hlsl:FillOctahedralBorderCS",
                 "InlineOctahedralPrefilter:PrefilterOctahedralMipCS",
                 "InlineOctahedralPrefilter:FillOctahedralBorderCS",
                 "DecalTileCullCS.hlsl:CSClearTelemetry",
                 "DecalTileCullCS.hlsl:CSMain",
                 "InlineDecalTileCullCS:CSMain",
                 "DecalProjectCS.hlsl:CSMain",
                 "InlineDecalProjectCS:CSMain",
                 "DecalClearCorrespondenceCS.hlsl:CSClearCorrespondence",
                 "InlineDecalClearCorrespondenceCS:CSClearCorrespondence",
                 "ForwardPBR.hlsl:PSReceiverPrepMain",
                 "InlineForwardPBR:PSReceiverPrepMain",
                 "SurfaceNormal.hlsl:PSMain",
                 "InlineVisBufferResolve:CSMain",
                 "PrewarmGraph.kiteasset:PSReceiverPrepMain" }) {
            RENDER_CHECK(hasArtifactLabel(expectedLabel),
                         (std::string("ShaderPrewarmer produced .kiteshader artifact for ") + expectedLabel).c_str());
        }

        const auto warm = ShaderPrewarmer::Prewarm(req);
        RENDER_CHECK(warm.Success && warm.CacheMisses == 0 && warm.CacheHits == cold.CacheMisses &&
                     warm.Artifacts.size() == cold.Artifacts.size(),
                     "Warm prewarm reuses 100% of .kiteshader entries from DerivedCacheStore");
        for (size_t i = 0; i < cold.Artifacts.size(); ++i) {
            RENDER_CHECK(cold.Artifacts[i].VirtualPath == warm.Artifacts[i].VirtualPath &&
                         cold.Artifacts[i].Bytes == warm.Artifacts[i].Bytes,
                         "Warm DerivedCache .kiteshader bytes match cold cook bit-for-bit");
        }

        // 3. Edit .hlsli include invalidates key and rebuilds custom shader cleanly
        {
            ShaderPrewarmRequest incReq;
            incReq.ShaderDirectory = KITE_SHADER_DIR;
            incReq.TargetBackends = "dx12";
            incReq.IncludeEngineShaders = false;
            incReq.CustomShaderAssets = { goodRoot / "assets" / "shaders" / "CustomSurface.hlsl" };
            const auto rBefore = ShaderPrewarmer::Prewarm(incReq);
            RENDER_CHECK(rBefore.Success && rBefore.Artifacts.size() == 2, "Prewarm custom before include edit");

            RENDER_CHECK(FileSystem::WriteTextFileAtomically(
                             goodRoot / "assets" / "shaders" / "PrewarmInc.hlsli",
                             "float4 CustomGain() { return float4(1.0, 0.1, 0.2, 1.0); }\n"),
                         "Modify PrewarmInc.hlsli");
            const auto rAfter = ShaderPrewarmer::Prewarm(incReq);
            RENDER_CHECK(rAfter.Success && rAfter.Artifacts.size() == 2 &&
                         rAfter.Artifacts[0].ContentKey != rBefore.Artifacts[0].ContentKey &&
                         rAfter.Artifacts[1].ContentKey != rBefore.Artifacts[1].ContentKey,
                         "Editing included .hlsli changes ContentKey for prewarmed shaders");
        }

        // 4. Syntax error in shader propagates diagnostic & fails prewarm + ProjectCooker
        {
            const auto badRoot = guard.Root / "bad";
            RENDER_CHECK(WriteFixtureProject(badRoot, "Direct3D12", true), "Author bad shader project");
            ShaderPrewarmRequest badReq;
            badReq.ShaderDirectory = KITE_SHADER_DIR;
            badReq.TargetBackends = "dx12";
            badReq.IncludeEngineShaders = false;
            badReq.CustomShaderAssets = { badRoot / "assets" / "shaders" / "CustomSurface.hlsl" };
            const auto badRes = ShaderPrewarmer::Prewarm(badReq);
            RENDER_CHECK(!badRes.Success && badRes.ErrorMessage.find("ShaderCompileError") != std::string::npos,
                         "Bad shader propagates clear ShaderCompileError diagnostic from ShaderPrewarmer");

            CookSettings badCook;
            badCook.ProjectPath = badRoot / "Project.kiteproj";
            badCook.AssetDirectory = badRoot / "assets";
            badCook.OutputDirectory = guard.Root / "BadExport";
            badCook.Profile = CookProfile::Shipping;
            badCook.TargetBackends = "dx12";
            badCook.IncludeShaders = true;
            badCook.PrewarmShaders = true;
            badCook.ShaderDirectory = KITE_SHADER_DIR;
            badCook.CopyExecutables = false;
            const auto badCookRes = ProjectCooker::CookProject(badCook);
            RENDER_CHECK(!badCookRes.Success && badCookRes.ErrorMessage.find("ShaderCompileError") != std::string::npos,
                         "ProjectCooker fails with clear diagnostic on broken custom shader");
        }

        // 5. Shipping CookProject omits dxcompiler.dll, dxil.dll, and loose Resources/
        {
            CookSettings shipCook;
            shipCook.ProjectPath = goodRoot / "Project.kiteproj";
            shipCook.AssetDirectory = goodRoot / "assets";
            shipCook.OutputDirectory = guard.Root / "ShipExport";
            shipCook.Profile = CookProfile::Shipping;
            shipCook.TargetBackends = "dx12,vulkan";
            shipCook.IncludeShaders = true;
            shipCook.PrewarmShaders = true;
            shipCook.ShaderDirectory = KITE_SHADER_DIR;
            shipCook.ExecutableDirectory = KITE_RUNTIME_DIR;
            shipCook.CopyExecutables = true;
            shipCook.RequireScriptsDll = true;
            const auto shipRes = ProjectCooker::CookProject(shipCook);
            RENDER_CHECK(shipRes.Success && shipRes.RuntimeCopied && shipRes.ShadersPrewarmed > 0,
                         ("Shipping CookProject succeeds cleanly: " + shipRes.ErrorMessage).c_str());
            RENDER_CHECK(!std::filesystem::exists(shipCook.OutputDirectory / "dxcompiler.dll") &&
                         !std::filesystem::exists(shipCook.OutputDirectory / "dxil.dll") &&
                         !std::filesystem::exists(shipCook.OutputDirectory / "Resources"),
                         "Shipping export omits dxcompiler.dll, dxil.dll, and loose Resources/");
        }

        return true;
    }

    bool TestDetachedRuntimePrewarm(const std::string& backendMode) {
        const std::string rhiBackendConfigName =
            (backendMode == "vulkan") ? "Vulkan" : (backendMode == "opengl" ? "OpenGL" : "Direct3D12");
        const std::string cliBackendArg =
            (backendMode == "vulkan") ? "vulkan" : (backendMode == "opengl" ? "opengl" : "d3d12");

        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto tempBase = std::filesystem::temp_directory_path();
        TempDirGuard guard{ tempBase / ("kite_m21_b32_rt_" + backendMode + "_" + stamp) };
        const auto projRoot = guard.Root / "authoring";
        const auto exportDir = guard.Root / "Export";

        RENDER_CHECK(WriteFixtureProject(projRoot, rhiBackendConfigName, false),
                     "Author fixture project for detached runtime launch");

        CookSettings cookSettings;
        cookSettings.ProjectPath = projRoot / "Project.kiteproj";
        cookSettings.AssetDirectory = projRoot / "assets";
        cookSettings.OutputDirectory = exportDir;
        cookSettings.PackageName = "Data.kitepak";
        cookSettings.Profile = CookProfile::Shipping;
        cookSettings.TargetBackends = backendMode;
        cookSettings.BakeMeshesToBinary = true;
        cookSettings.CookTextures = true;
        cookSettings.IncludeShaders = true;
        cookSettings.PrewarmShaders = true;
        cookSettings.ShaderDirectory = KITE_SHADER_DIR;
        cookSettings.ExecutableDirectory = KITE_RUNTIME_DIR;
        cookSettings.CopyExecutables = true;
        cookSettings.RequireScriptsDll = true;

        const CookResult cookRes = ProjectCooker::CookProject(cookSettings);
        if (!cookRes.Success) {
            std::cerr << "CookProject fail [" << backendMode << "]: " << cookRes.ErrorMessage << "\n";
            return false;
        }

        RENDER_CHECK(!std::filesystem::exists(exportDir / "dxcompiler.dll") &&
                     !std::filesystem::exists(exportDir / "dxil.dll") &&
                     !std::filesystem::exists(exportDir / "Resources"),
                     "Detached Shipping Export directory omits DXC DLLs and loose Resources/");

        if (backendMode == "opengl") {
            RENDER_CHECK(cookRes.ShadersPrewarmed == 0, "OpenGL target omits .kiteshader DXIL/SPIR-V blobs");
            Package pkg;
            RENDER_CHECK(pkg.Open(cookRes.PackagePath), "Open OpenGL Data.kitepak");
            RENDER_CHECK(pkg.HasEntry("shaders/Checkerboard.vert") && pkg.HasEntry("shaders/Checkerboard.frag") &&
                         pkg.HasEntry("shaders/Canvas2D.vert") && pkg.HasEntry("shaders/Canvas2D.frag") &&
                         pkg.HasEntry("shaders/Skybox.vert") && pkg.HasEntry("shaders/Skybox.frag"),
                         "OpenGL Data.kitepak contains packaged GLSL shaders");
            pkg.Close();
        } else {
            RENDER_CHECK(cookRes.ShadersPrewarmed > 0, "Native Shipping Data.kitepak contains .kiteshader blobs");
        }

        // Delete authoring tree completely so runtime runs strictly from detached Export/Data.kitepak
        std::filesystem::remove_all(projRoot);

#ifdef _WIN32
        const auto runtimeExe = exportDir / "KiteRuntime.exe";
        std::string extraFlags = "--backend=" + cliBackendArg + " --frames=3";
        if (backendMode != "opengl") {
            extraFlags += " --no-fallback --require-prewarmed-shaders";
        }
        uint32_t exitCode = 1;
        std::string runLog;
        RENDER_CHECK(RunChildExecutable(runtimeExe, exportDir, extraFlags, guard.Root / "runtime.log", 90000u, exitCode, runLog),
                     "Execute detached KiteRuntime.exe");
        if (exitCode != 0u) {
            std::cerr << "Detached KiteRuntime.exe failed (exit=" << exitCode << "):\n" << runLog << "\n";
            return false;
        }
        RENDER_CHECK(runLog.find("[NRI Error]") == std::string::npos, "Zero [NRI Error] lines during detached launch");
        if (backendMode != "opengl") {
            RENDER_CHECK(runLog.find("Runtime frames presented: 3") != std::string::npos,
                         "Detached native KiteRuntime presented all 3 frames");
            RENDER_CHECK(runLog.find("dxc=0 initialized=0") != std::string::npos &&
                         runLog.find("Runtime shader cache stats: hits=0 ") == std::string::npos,
                         "Detached native KiteRuntime ran 100% on prewarmed .kiteshader cache with zero DXC init/compile");
        }
#endif
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    Kite::RenderTests::ConfigureFailureReporting();
    Kite::Log::Init();

    if (argc < 2) {
        std::cerr << "Usage: KiteShaderPrewarmTests <cpu|dx12|vulkan|opengl>\n";
        return 2;
    }

    const std::string mode = argv[1];
    bool ok = false;
    if (mode == "cpu") {
        ok = TestCPU();
    } else if (mode == "dx12" || mode == "vulkan" || mode == "opengl") {
        ok = TestDetachedRuntimePrewarm(mode);
    } else {
        std::cerr << "Unknown test mode: " << mode << "\n";
        return 2;
    }

    std::cout << "ShaderPrewarm[" << mode << "] " << (ok ? "PASS" : "FAIL") << "\n";
    return ok ? 0 : 1;
}
