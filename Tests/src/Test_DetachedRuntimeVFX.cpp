#include <Kite/ProjectCooker.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/Components.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/Package.hpp>
#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/ParticleModules.hpp>
#include <Kite/Path.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/VFXGraph.hpp>
#include <Kite/VFXHlslGenerator.hpp>
#include <Kite/VFXProgramIR.hpp>
#include <Kite/VFXRoutePolicy.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace Kite;

namespace {

#define DETACH_VFX_CHECK(cond, msg)                                                                                   \
    do {                                                                                                              \
        if (!(cond)) {                                                                                                \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";                           \
            return false;                                                                                             \
        }                                                                                                             \
    } while (0)

    struct TempDirCleanup {
        std::filesystem::path Path;
        bool KeepOnExit = true;
        ~TempDirCleanup() {
            if (!KeepOnExit && !Path.empty()) {
                std::error_code ec;
                std::filesystem::remove_all(Path, ec);
            }
        }
    };

    struct AssetStateGuard {
        std::filesystem::path PrevAssetDir = FileSystem::GetAssetDirectory();
        ~AssetStateGuard() {
            FileSystem::UnmountPackage();
            AssetManager::Shutdown();
            if (!PrevAssetDir.empty()) {
                FileSystem::SetAssetDirectory(PrevAssetDir);
            }
        }
    };

    struct JobGuard {
        explicit JobGuard(uint32_t threads = 2u) { JobSystem::Init(threads); }
        ~JobGuard() { JobSystem::Shutdown(); }
    };

    std::string ToLowerCopy(std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }

    std::string ReadWholeText(const std::filesystem::path& p) {
        std::ifstream in(p, std::ios::binary);
        if (!in) return {};
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    bool WriteSolidTGA(const std::filesystem::path& path, const std::array<uint8_t, 4>& rgba) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::array<uint8_t, 18> header{};
        header[2] = 2;   // Uncompressed true-color
        header[12] = 4;  // Width = 4
        header[14] = 4;  // Height = 4
        header[16] = 32; // 32 bpp BGRA
        header[17] = 8;
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));
        const std::array<uint8_t, 4> bgra{ rgba[2], rgba[1], rgba[0], rgba[3] };
        for (int i = 0; i < 16; ++i) {
            out.write(reinterpret_cast<const char*>(bgra.data()), 4);
        }
        return out.good();
    }

    bool WriteDummyText(const std::filesystem::path& path, const std::string& content) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        return out.good();
    }

    struct VFXFixtureInfo {
        std::filesystem::path ProjectPath;
        std::filesystem::path AssetsDir;
        uint64_t EffectUUID = 0;
    };

    bool AuthorMultiEmitterVFXProject(const std::filesystem::path& authoringRoot, VFXFixtureInfo& outInfo) {
        const auto assets = authoringRoot / "assets";
        outInfo.AssetsDir = assets;
        outInfo.ProjectPath = authoringRoot / "Project.kiteproj";

        std::error_code ec;
        std::filesystem::create_directories(assets / "vfx", ec);
        std::filesystem::create_directories(assets / "materials", ec);
        std::filesystem::create_directories(assets / "textures", ec);
        std::filesystem::create_directories(assets / "scenes", ec);
        std::filesystem::create_directories(assets / "raw", ec);

        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        // 1. Project configuration
        {
            auto proj = Project::New(authoringRoot);
            DETACH_VFX_CHECK(bool(proj), "Created authoring Project instance");
            auto& cfg = proj->GetConfig();
            cfg.Name = "M20B42DetachedVFX";
            cfg.AssetDirectory = "assets";
            cfg.StartScene = "scenes/VFXDetachedSmoke.kitescene";
            cfg.RHIBackend = "Direct3D12";
            cfg.HasAuthoredRenderSettings = true;
            cfg.RenderSettings.EnableShadows = false;
            cfg.RenderSettings.EnableSkybox = false;
            cfg.RenderSettings.EnableToneMapping = false;
            cfg.RenderSettings.EnableFXAA = false;
            cfg.RenderSettings.EnableTAA = false;
            cfg.RenderSettings.EnableGTAO = false;
            cfg.RenderSettings.EnableSSR = false;
            cfg.RenderSettings.EnableBloom = false;
            cfg.RenderSettings.EnableVolumetricFog = false;
            cfg.RenderSettings.EnableDDGI = false;
            cfg.RenderSettings.MSAASamples = 1;
            ProjectSerializer projSer(proj);
            DETACH_VFX_CHECK(projSer.Serialize(outInfo.ProjectPath), "Serialized authoring Project.kiteproj");
        }

        // 2. Runtime white texture + EditorOnly texture + forbidden raw FBX
        DETACH_VFX_CHECK(WriteSolidTGA(assets / "textures/vfx_spark.tga", { 255, 255, 255, 255 }),
                         "Created runtime texture vfx_spark.tga");
        DETACH_VFX_CHECK(WriteSolidTGA(assets / "textures/editor_guide.tga", { 255, 255, 0, 255 }),
                         "Created EditorOnly texture editor_guide.tga");
        DETACH_VFX_CHECK(WriteDummyText(assets / "raw/unused.fbx", "FBX raw authoring stub"),
                         "Created raw/unused.fbx");

        // 3. Unlit particle MaterialGraph (materials/M_VFXRed.kiteasset) referencing textures/vfx_spark.tga
        {
            auto addPinF = [](std::string n, float v) -> MaterialGraphPin {
                return { std::move(n), MaterialValueType::Float, MaterialValue{ MaterialValueType::Float, { v } }, {} };
            };
            auto addPinV2 = [](std::string n, std::vector<float> v) -> MaterialGraphPin {
                return { std::move(n), MaterialValueType::Float2, MaterialValue{ MaterialValueType::Float2, std::move(v) }, {} };
            };
            auto addPinV3 = [](std::string n, std::vector<float> v) -> MaterialGraphPin {
                return { std::move(n), MaterialValueType::Float3, MaterialValue{ MaterialValueType::Float3, std::move(v) }, {} };
            };
            auto promoteOutput = [](MaterialGraphDocument& doc) {
                const auto* masterDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
                doc.Nodes[0].Inputs.clear();
                for (const auto& pin : masterDef->Signatures.back().Inputs) {
                    doc.Nodes[0].Inputs.push_back({ pin.Name, *pin.Type, pin.Default, {} });
                }
            };
            auto makeNode = [](uint64_t id, std::string type, std::vector<MaterialGraphPin> inputs,
                               std::vector<MaterialGraphPin> outputs, std::vector<MaterialNodeProperty> props = {}) {
                MaterialGraphNode n;
                n.ID = id;
                n.Type = std::move(type);
                n.Inputs = std::move(inputs);
                n.Outputs = std::move(outputs);
                n.Properties = std::move(props);
                return n;
            };

            auto doc = MaterialGraph::Create("M_VFXRed");
            doc.Identity = 92004201ULL;
            doc.SurfaceType = "Transparent";
            doc.CullMode = "None";
            doc.DepthWrite = false;
            promoteOutput(doc);

            doc.Nodes.push_back(makeNode(2, "ParticleColor", {},
                { { "rgba", MaterialValueType::Float4, {}, {} },
                  { "rgb", MaterialValueType::Float3, {}, {} },
                  { "a", MaterialValueType::Float, {}, {} } }));
            doc.Nodes.push_back(makeNode(3, "FlipbookUV", {},
                { { "uv0", MaterialValueType::Float2, {}, {} },
                  { "uv1", MaterialValueType::Float2, {}, {} },
                  { "blend", MaterialValueType::Float, {}, {} } }));
            doc.Nodes.push_back(makeNode(4, "SampleTexture2D", { addPinV2("uv", { 0.0f, 0.0f }) },
                { { "rgba", MaterialValueType::Float4, {}, {} },
                  { "rgb", MaterialValueType::Float3, {}, {} },
                  { "a", MaterialValueType::Float, {}, {} } },
                { { "texturePath", std::string("textures/vfx_spark.tga"), {} },
                  { "colorSpace", std::string("sRGB"), {} },
                  { "sampler", std::string("LinearClamp"), {} },
                  { "fallback", std::string("White"), {} } }));
            doc.Nodes.push_back(makeNode(5, "Multiply",
                { addPinV3("a", { 1.0f, 1.0f, 1.0f }), addPinV3("b", { 1.0f, 1.0f, 1.0f }) },
                { { "result", MaterialValueType::Float3, {}, {} } }));
            doc.Nodes.push_back(makeNode(6, "Multiply",
                { addPinF("a", 1.0f), addPinF("b", 1.0f) },
                { { "result", MaterialValueType::Float, {}, {} } }));

            doc.Connections = {
                { { 3, "uv0" }, { 4, "uv" }, {} },
                { { 4, "rgb" }, { 5, "a" }, {} },
                { { 2, "rgb" }, { 5, "b" }, {} },
                { { 5, "result" }, { 1, "Emission" }, {} },
                { { 5, "result" }, { 1, "BaseColor" }, {} },
                { { 4, "a" }, { 6, "a" }, {} },
                { { 2, "a" }, { 6, "b" }, {} },
                { { 6, "result" }, { 1, "Opacity" }, {} }
            };
            MaterialGraphDiagnostic mgDiag;
            DETACH_VFX_CHECK(MaterialGraph::Save(assets / "materials/M_VFXRed.kiteasset", doc, &mgDiag),
                             ("Saved MaterialGraph M_VFXRed.kiteasset: " + mgDiag.Message).c_str());
        }

        // 4. Multi-emitter VFX effect (vfx/MultiBurst.kiteasset)
        {
            ParticleEffectDefinition effect;
            effect.SchemaVersion = 3;
            effect.Name = "MultiBurst";
            effect.Looping = true;
            effect.Duration = 2.0f;
            effect.WarmStartSeconds = 0.25f;
            effect.EditorLayout.EditorOnlyRefs = { "textures/editor_guide.tga" };

            auto makeStaticEmitter = [](const std::string& id, const std::string& name,
                                        const glm::vec3& offset, const glm::vec4& color) {
                EmitterDefinition em;
                em.Id = id;
                em.Name = name;
                em.Enabled = true;
                em.RequestedRoute = VFXExecutionRoute::CPU;
                em.OutputKind = VFXOutputKind::Billboard;
                em.LocalTransform.Translation = offset;
                em.Config = ParticleEmitterConfig::CreateNeutral();
                em.Config.EmissionRate = 30.0f;
                em.Config.Lifetime = { 5.0f, 5.0f };
                em.Config.InitialSpeed = { 0.0f, 0.0f };
                em.Config.GravityModifier = 0.0f;
                em.Config.StartSize = { 2.2f, 2.2f };
                em.Config.EndSize = { 2.2f, 2.2f };
                em.Config.StartColor = color;
                em.Config.ColorOverLifetime = ColorGradient(color, color);
                em.Config.AlphaOverLifetime.SetConstant(1.0f);
                em.Config.BlendMode = ParticleBlendMode::AlphaBlend;
                em.Config.PlayOnAwake = true;
                em.Config.MaxParticles = 128;
                em.Config.Bursts.emplace_back(0.0f, 4u, 4u, 1u, 0.0f);
                return em;
            };

            EmitterDefinition redEmitter = makeStaticEmitter(
                "em_red_mg", "RedMatGraph", glm::vec3(-2.0f, 0.0f, 0.0f), glm::vec4(1.0f, 0.0f, 0.0f, 1.0f));
            redEmitter.Resources.MaterialPath = "materials/M_VFXRed.kiteasset";
            redEmitter.MaterialAssetUUID = 92004201ULL;

            EmitterDefinition blueEmitter = makeStaticEmitter(
                "em_blue_flat", "BlueFlat", glm::vec3(+2.0f, 0.0f, 0.0f), glm::vec4(0.0f, 0.15f, 1.0f, 1.0f));
            blueEmitter.Resources.UseTexture = true;
            blueEmitter.Resources.TexturePath = "textures/vfx_spark.tga";
            blueEmitter.Config.ColorOverLifetime = ColorGradient(
                glm::vec4(0.0f, 0.15f, 1.0f, 1.0f), glm::vec4(0.0f, 0.15f, 1.0f, 1.0f));

            effect.Emitters = { redEmitter, blueEmitter };

            std::vector<VFXDiagnostic> diags;
            DETACH_VFX_CHECK(VFXAssetCodec::SaveToFile(PathToUtf8(assets / "vfx/MultiBurst.kiteasset"),
                                                       effect, &outInfo.EffectUUID, &diags, true) &&
                             outInfo.EffectUUID != 0,
                             "Saved MultiBurst.kiteasset with AF-01 identity UUID");
        }

        AssetManager::Sync();

        // 5. Scene with referenced VFXComponent (empty InlineDefinition)
        {
            Scene scene;
            Entity sky = scene.CreateEntity("DisabledSky");
            sky.AddComponent<SkyboxComponent>().Enabled = false;

            Entity cam = scene.CreateEntity("MainCamera");
            cam.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 7.5f);
            auto& cc = cam.AddComponent<CameraComponent>();
            cc.Primary = true;
            cc.FOV = 55.0f;
            cc.NearClip = 0.1f;
            cc.FarClip = 100.0f;

            Entity light = scene.CreateEntity("KeyLight");
            auto& dl = light.AddComponent<DirectionalLightComponent>();
            dl.CastShadows = false;
            dl.Intensity = 1.0f;
            dl.AmbientIntensity = 0.25f;

            Entity fx = scene.CreateEntity("ReferencedMultiVFX");
            auto& vfx = fx.AddComponent<VFXComponent>();
            vfx.BindingMode = VFXBindingMode::Reference;
            vfx.EffectAsset = UUID(outInfo.EffectUUID);
            vfx.AssetPath = "vfx/MultiBurst.kiteasset";
            vfx.AutoPlay = true;
            vfx.Visible = true;
            vfx.InlineDefinition = {};

            DETACH_VFX_CHECK(SceneSerializer(&scene).Serialize(assets / "scenes/VFXDetachedSmoke.kitescene"),
                             "Serialized VFXDetachedSmoke.kitescene");
        }

        return true;
    }

    bool InspectVFXForCook(const std::filesystem::path& path,
                           AssetDependencyClosure& outClosure,
                           std::string& outError) {
        if (AssetDSL::PeekAssetKindFromFile(path) != AssetKind::ParticleEmitter) {
            return true;
        }
        ParticleEffectDefinition def;
        uint64_t uuid = 0;
        std::vector<VFXDiagnostic> diags;
        if (!VFXAssetCodec::LoadFromFile(PathToUtf8(path), def, &uuid, &diags, false)) {
            for (const auto& d : diags) {
                if (!outError.empty()) outError += "; ";
                outError += d.Message;
            }
            return false;
        }
        for (const auto& dep : VFXAssetCodec::EnumerateVFXDependencies(def)) {
            if (dep.Path.empty()) continue;
            if (dep.Role == VFXDependencyRole::RequiredForRuntime) {
                outClosure.RequiredRuntimeRefs.push_back(dep.Path);
            } else {
                outClosure.EditorOnlyRefs.push_back(dep.Path);
            }
        }
        return true;
    }

    bool VerifyPackagedEntriesAndExclusions(const std::filesystem::path& pakPath, bool expectMultiBurstPresent) {
        Package pkg;
        DETACH_VFX_CHECK(pkg.Open(pakPath), "Opened cooked Data.kitepak");
        const char* requiredAssets[] = {
            "Project.kiteproj",
            "scenes/VFXDetachedSmoke.kitescene",
            "materials/M_VFXRed.kiteasset",
            "textures/vfx_spark.tga",
            "shaders/VFXParticleUber.hlsl",
            "shaders/VFXVertexPullCommon.hlsli",
            "shaders/MaterialSurface.hlsl"
        };
        for (const char* entry : requiredAssets) {
            DETACH_VFX_CHECK(pkg.HasEntry(entry), (std::string("Data.kitepak contains required entry: ") + entry).c_str());
        }
        DETACH_VFX_CHECK(pkg.HasEntry("vfx/MultiBurst.kiteasset") == expectMultiBurstPresent,
                         expectMultiBurstPresent ? "Data.kitepak contains vfx/MultiBurst.kiteasset"
                                                 : "Negative Data.kitepak omits vfx/MultiBurst.kiteasset");

        if (expectMultiBurstPresent) {
            DETACH_VFX_CHECK(!pkg.HasEntry("textures/editor_guide.tga"),
                             "Data.kitepak strips EditorOnly entry: textures/editor_guide.tga");
        }
        DETACH_VFX_CHECK(!pkg.HasEntry("raw/unused.fbx"),
                         "Data.kitepak strips raw entry: raw/unused.fbx");
        return true;
    }

    bool RunMissingReferencedVFXNegativeCheck(const std::filesystem::path& authoringAssetsDir,
                                              const std::filesystem::path& projectPath,
                                              const std::filesystem::path& workRoot) {
        const auto brokenAssets = workRoot / "broken_assets";
        const auto brokenExport = workRoot / "broken_export";
        std::error_code ec;
        std::filesystem::create_directories(brokenAssets, ec);
        if (!ec) {
            std::filesystem::copy(authoringAssetsDir, brokenAssets, std::filesystem::copy_options::recursive, ec);
        }
        DETACH_VFX_CHECK(!ec, ("Copied authoring assets for missing VFX check: " + ec.message()).c_str());
        DETACH_VFX_CHECK(std::filesystem::remove(brokenAssets / "vfx/MultiBurst.kiteasset", ec),
                         "Deleted MultiBurst.kiteasset prior to negative cook");

        CookSettings settings;
        settings.ProjectPath = projectPath;
        settings.AssetDirectory = brokenAssets;
        settings.OutputDirectory = brokenExport;
        settings.PackageName = "Data.kitepak";
        settings.BakeMeshesToBinary = false;
        settings.IncludeShaders = true;
        settings.ShaderDirectory = KITE_SHADER_DIR;
        settings.CopyExecutables = false;
        settings.InspectAssetDependencies = InspectVFXForCook;
        const CookResult res = ProjectCooker::CookProject(settings);
        DETACH_VFX_CHECK(res.Success, ("Negative fixture cooked cleanly: " + res.ErrorMessage).c_str());
        DETACH_VFX_CHECK(VerifyPackagedEntriesAndExclusions(res.PackagePath, false),
                         "Verified negative Data.kitepak omits MultiBurst.kiteasset and excludes EditorOnly/raw");

        std::filesystem::remove_all(brokenAssets, ec);
        FileSystem::UnmountPackage();
        AssetManager::Shutdown();
        DETACH_VFX_CHECK(FileSystem::MountPackage(res.PackagePath), "Mounted negative Data.kitepak");
        const auto virtualRoot = brokenExport / "assets";
        FileSystem::SetAssetDirectory(virtualRoot);
        AssetManager::Init(virtualRoot);

        Scene brokenScene;
        SceneSerializer ser(&brokenScene);
        DETACH_VFX_CHECK(ser.Deserialize(virtualRoot / "scenes/VFXDetachedSmoke.kitescene"),
                         "Deserialized scene schema referencing missing MultiBurst.kiteasset");

        auto view = brokenScene.GetRegistry().view<VFXComponent>();
        DETACH_VFX_CHECK(view.size() == 1u, "Found referenced VFX entity for missing-asset check");
        const entt::entity e = *view.begin();
        const auto handle = brokenScene.GetVFXSystem().EnsureInstance(brokenScene, e);
        brokenScene.GetVFXSystem().TickFixed(brokenScene, 1.0f / 60.0f, nullptr);
        const auto* inst = brokenScene.GetVFXSystem().GetInstance(handle);
        DETACH_VFX_CHECK(!inst || (inst->Emitters.empty() && brokenScene.GetVFXSystem().GetTotalActiveParticleCount() == 0u),
                         "Missing referenced VFX asset yields 0 emitters & 0 particles (zero hidden inline fallback)");
        if (inst) {
            DETACH_VFX_CHECK(!inst->RuntimeDiagnostics.empty() || !inst->FallbackOrFailureReason.empty(),
                             "Missing referenced VFX asset emits diagnostic reason");
        }

        FileSystem::UnmountPackage();
        return true;
    }

#ifdef _WIN32
    bool RunDetachedExecutable(const std::filesystem::path& exePath,
                               const std::filesystem::path& workingDir,
                               const std::string& args,
                               const std::filesystem::path& logPath,
                               uint32_t timeoutMs,
                               uint32_t& outExitCode,
                               std::string& outLogText) {
        std::error_code ec;
        std::filesystem::create_directories(logPath.parent_path(), ec);

        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE hLog = CreateFileW(logPath.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                  &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        DETACH_VFX_CHECK(hLog != INVALID_HANDLE_VALUE, "Created child log file handle");

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = hLog;
        si.hStdError = hLog;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

        PROCESS_INFORMATION pi{};
        std::wstring cmdLine = L"\"" + exePath.wstring() + L"\"";
        if (!args.empty()) {
            cmdLine += L" " + PathFromUtf8(args).wstring();
        }
        std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
        cmdBuf.push_back(L'\0');

        const std::wstring wCwd = workingDir.wstring();
        const BOOL ok = CreateProcessW(
            nullptr, cmdBuf.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW, nullptr, wCwd.c_str(), &si, &pi);
        if (!ok) {
            CloseHandle(hLog);
            std::cerr << "CreateProcessW failed with Win32 error " << GetLastError() << "\n";
            return false;
        }

        const DWORD waitRes = WaitForSingleObject(pi.hProcess, timeoutMs);
        if (waitRes == WAIT_TIMEOUT) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 5000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            CloseHandle(hLog);
            std::cerr << "Detached KiteRuntime timed out after " << timeoutMs << "ms\n";
            return false;
        }

        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        outExitCode = static_cast<uint32_t>(code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(hLog);

        outLogText = ReadWholeText(logPath);
        return true;
    }
#endif

    bool ProjectWorldPoint(const PerspectiveCamera& cam, uint32_t width, uint32_t height,
                           const glm::vec3& wp, uint32_t& outX, uint32_t& outY) {
        const glm::vec4 clip = cam.GetViewProjectionMatrixZO() * glm::vec4(wp, 1.0f);
        if (clip.w <= 1e-5f) return false;
        const float u = (clip.x / clip.w) * 0.5f + 0.5f;
        const float v = 0.5f - (clip.y / clip.w) * 0.5f;
        if (u < 0.0f || u >= 1.0f || v < 0.0f || v >= 1.0f) return false;
        outX = std::min(width - 1u, static_cast<uint32_t>(u * static_cast<float>(width)));
        outY = std::min(height - 1u, static_cast<uint32_t>(v * static_cast<float>(height)));
        return true;
    }

    bool VerifyDetachedVFXCapturePng(const std::filesystem::path& pngPath, const std::string& label) {
        const ImageSourceData decoded = LoadImageSource(pngPath);
        DETACH_VFX_CHECK(decoded.Error.empty() && decoded.Image && !decoded.Image->Mips.empty() && !decoded.Image->HDR,
                         ("Decoded detached VFX PNG " + label + ": " + decoded.Error).c_str());
        const auto& mip = decoded.Image->Mips[0];
        DETACH_VFX_CHECK(mip.Width > 0 && mip.Height > 0 && mip.Pixels.size() == size_t(mip.Width) * mip.Height * 4u,
                         "Detached VFX PNG has valid RGBA8 dimensions");

        const float aspect = static_cast<float>(mip.Width) / static_cast<float>(mip.Height);
        PerspectiveCamera cam(55.0f, aspect, 0.1f, 100.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 7.5f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 0.0f, 7.5f));

        uint32_t lx = 0, ly = 0, rx = 0, ry = 0;
        DETACH_VFX_CHECK(ProjectWorldPoint(cam, mip.Width, mip.Height, glm::vec3(-2.0f, 0.0f, 0.0f), lx, ly) &&
                         ProjectWorldPoint(cam, mip.Width, mip.Height, glm::vec3(+2.0f, 0.0f, 0.0f), rx, ry),
                         "Projected left/right emitter coordinates into detached VFX PNG");

        size_t leftRedPixels = 0;
        size_t rightBluePixels = 0;
        const int radius = 64;
        for (int dy = -radius; dy <= radius; ++dy) {
            for (int dx = -radius; dx <= radius; ++dx) {
                const int pxL = std::clamp<int>(static_cast<int>(lx) + dx, 0, static_cast<int>(mip.Width) - 1);
                const int pyL = std::clamp<int>(static_cast<int>(ly) + dy, 0, static_cast<int>(mip.Height) - 1);
                const size_t idxL = (static_cast<size_t>(pyL) * mip.Width + static_cast<size_t>(pxL)) * 4u;
                if (mip.Pixels[idxL] > 160 && mip.Pixels[idxL + 1] < 80 && mip.Pixels[idxL + 2] < 80) {
                    ++leftRedPixels;
                }

                const int pxR = std::clamp<int>(static_cast<int>(rx) + dx, 0, static_cast<int>(mip.Width) - 1);
                const int pyR = std::clamp<int>(static_cast<int>(ry) + dy, 0, static_cast<int>(mip.Height) - 1);
                const size_t idxR = (static_cast<size_t>(pyR) * mip.Width + static_cast<size_t>(pxR)) * 4u;
                if (mip.Pixels[idxR + 2] > 160 && mip.Pixels[idxR] < 80) {
                    ++rightBluePixels;
                }
            }
        }

        std::cout << "  [Detached VFX " << label << " " << mip.Width << "x" << mip.Height << "] "
                  << "leftRedPixels=" << leftRedPixels << " rightBluePixels=" << rightBluePixels << "\n";
        DETACH_VFX_CHECK(leftRedPixels > 50,
                         ("Detached " + label + " left MaterialGraph emitter rendered bright red particles").c_str());
        DETACH_VFX_CHECK(rightBluePixels > 50,
                         ("Detached " + label + " right flat emitter rendered bright blue particles").c_str());
        return true;
    }

    bool VerifyNoGPUValidationErrors(const std::string& logText, const std::string& expectedBackendName, const std::string& label) {
        DETACH_VFX_CHECK(logText.find("RHI Active Backend: " + expectedBackendName) != std::string::npos,
                         ("Detached " + label + " ran strictly on " + expectedBackendName).c_str());
        if (expectedBackendName != "OpenGL") {
            DETACH_VFX_CHECK(logText.find("Runtime render context: Native sampled presentation") != std::string::npos,
                             ("Detached " + label + " used native sampled presentation").c_str());
        } else {
            DETACH_VFX_CHECK(logText.find("Runtime render context: OpenGL window") != std::string::npos,
                             ("Detached " + label + " used OpenGL window presentation").c_str());
        }
        const std::string lower = ToLowerCopy(logText);
        DETACH_VFX_CHECK(logText.find("[NRI Error]") == std::string::npos &&
                         logText.find("D3D12 ERROR") == std::string::npos &&
                         logText.find("VUID-") == std::string::npos &&
                         lower.find("validation error") == std::string::npos &&
                         lower.find("falling back to opengl") == std::string::npos,
                         ("Detached " + label + " produced zero NRI/validation errors or OpenGL fallbacks").c_str());
        return true;
    }

    bool WriteFlipbookTestTGA(const std::filesystem::path& path) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        constexpr uint16_t kSize = 16;
        std::array<uint8_t, 18> header{};
        header[2] = 2;
        header[12] = static_cast<uint8_t>(kSize & 0xFF);
        header[13] = static_cast<uint8_t>((kSize >> 8) & 0xFF);
        header[14] = static_cast<uint8_t>(kSize & 0xFF);
        header[15] = static_cast<uint8_t>((kSize >> 8) & 0xFF);
        header[16] = 32;
        header[17] = 8;
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));
        for (uint16_t y = 0; y < kSize; ++y) {
            for (uint16_t x = 0; x < kSize; ++x) {
                const bool qx = x >= kSize / 2;
                const bool qy = y >= kSize / 2;
                const uint8_t r = qy ? 255 : 220;
                const uint8_t g = qx ? (qy ? 180 : 120) : (qy ? 220 : 90);
                const uint8_t b = (!qx && qy) ? 80 : 30;
                const uint8_t a = 240;
                const std::array<uint8_t, 4> bgra{ b, g, r, a };
                out.write(reinterpret_cast<const char*>(bgra.data()), 4);
            }
        }
        return out.good();
    }

    void BuildCanonicalM20FixtureDefinitions(ParticleEffectDefinition& outSmokeFire,
                                            ParticleEffectDefinition& outRibbon,
                                            ParticleEffectDefinition& outSocketDebris,
                                            ParticleEffectDefinition& outNegCycle,
                                            ParticleEffectDefinition& outNegGpuJolt) {
        // 1. Canonical Smoke & Fire: VisualGraph GPU emitter (PremultipliedAlpha + M16 ParticleColor/Age/Flipbook/SoftParticle) + CPU Embers
        outSmokeFire = ParticleEffectDefinition{};
        outSmokeFire.SchemaVersion = 3;
        outSmokeFire.Name = "SmokeAndFire";
        outSmokeFire.AuthoringMode = VFXAuthoringMode::VisualGraph;
        outSmokeFire.Looping = true;
        outSmokeFire.Duration = 4.0f;
        outSmokeFire.WarmStartSeconds = 0.25f;
        outSmokeFire.EditorLayout.EditorOnlyRefs = { "textures/editor_guide.tga" };
        {
            VFXExposedParameter intensity;
            intensity.ParamId = "Intensity";
            intensity.DisplayName = "Fire Intensity";
            intensity.Type = VFXValueType::Float;
            intensity.DefaultValue = VFXTypedValue::FromFloat(1.25f);
            intensity.HasRange = true;
            intensity.MinRange = 0.1f;
            intensity.MaxRange = 5.0f;
            outSmokeFire.ExposedParameters.push_back(intensity);

            VFXExposedParameter tint;
            tint.ParamId = "FlameTint";
            tint.DisplayName = "Flame Tint";
            tint.Type = VFXValueType::Vec4;
            tint.DefaultValue = VFXTypedValue::FromVec4(glm::vec4(1.0f, 0.55f, 0.15f, 1.0f));
            outSmokeFire.ExposedParameters.push_back(tint);
        }
        {
            EmitterDefinition gpuFire;
            gpuFire.Id = "gpu_fire_smoke";
            gpuFire.Name = "GPU Fire & Smoke";
            gpuFire.Enabled = true;
            gpuFire.RequestedRoute = VFXExecutionRoute::GPU;
            gpuFire.OutputKind = VFXOutputKind::Billboard;
            gpuFire.Resources.MaterialPath = "materials/M_VFXSmokeFire.kiteasset";
            gpuFire.MaterialAssetUUID = 92020101ULL;
            gpuFire.Resources.UseTexture = true;
            gpuFire.Resources.TexturePath = "textures/vfx_fire_flipbook.tga";
            gpuFire.Config = ParticleEmitterConfig::CreateNeutral();
            gpuFire.Config.EmissionRate = 32.0f;
            gpuFire.Config.MaxParticles = 2048;
            gpuFire.Config.Lifetime = { 1.2f, 1.8f };
            gpuFire.Config.InitialSpeed = { 1.0f, 2.2f };
            gpuFire.Config.GravityModifier = -0.35f;
            gpuFire.Config.StartSize = { 0.45f, 0.65f };
            gpuFire.Config.EndSize = { 1.1f, 1.4f };
            gpuFire.Config.TextureRows = 2;
            gpuFire.Config.TextureCols = 2;
            gpuFire.Config.TotalFrames = 4;
            gpuFire.Config.FlipbookLoopMode = ParticleFlipbookLoopMode::Clamp;
            gpuFire.Config.BlendMode = ParticleBlendMode::PremultipliedAlpha;
            gpuFire.Config.StartColor = glm::vec4(1.0f, 0.65f, 0.2f, 1.0f);
            gpuFire.Config.ColorOverLifetime = ColorGradient(glm::vec4(1.0f, 0.6f, 0.15f, 1.0f), glm::vec4(0.25f, 0.25f, 0.28f, 0.0f));
            gpuFire.Config.Bursts.emplace_back(0.0f, 8u, 8u, 1u, 0.0f);
            gpuFire.Config.Modules.Color = true;
            gpuFire.Config.Modules.Size = true;
            gpuFire.Config.Modules.Alpha = true;
            gpuFire.Config.Modules.TextureSheet = true;
            gpuFire.Config.Modules.Forces = true;
            gpuFire.VisualGraph = VFXEmitterGraph::CreateDefaultStackEquivalent();
            {
                VFXGraphNode pIntensity;
                pIntensity.NodeId = "p_intensity";
                pIntensity.Kind = VFXGraphNodeKind::ExposedParam;
                pIntensity.Stage = VFXGraphStage::Update;
                pIntensity.ParamId = "Intensity";
                pIntensity.Label = "Intensity";
                pIntensity.ConstantValue = VFXTypedValue::FromFloat(1.25f);
                pIntensity.EditorPosition = { 80.0f, 220.0f };

                VFXGraphNode pAge;
                pAge.NodeId = "n_age";
                pAge.Kind = VFXGraphNodeKind::ParticleAge;
                pAge.Stage = VFXGraphStage::Update;
                pAge.Label = "Age";
                pAge.EditorPosition = { 80.0f, 300.0f };

                VFXGraphNode nMul;
                nMul.NodeId = "n_mul_size";
                nMul.Kind = VFXGraphNodeKind::Mul;
                nMul.Stage = VFXGraphStage::Update;
                nMul.Label = "MulSize";
                nMul.EditorPosition = { 320.0f, 240.0f };

                VFXGraphNode pTint;
                pTint.NodeId = "p_tint";
                pTint.Kind = VFXGraphNodeKind::ExposedParam;
                pTint.Stage = VFXGraphStage::Update;
                pTint.ParamId = "FlameTint";
                pTint.Label = "FlameTint";
                pTint.ConstantValue = VFXTypedValue::FromVec4(glm::vec4(1.0f, 0.55f, 0.15f, 1.0f));
                pTint.EditorPosition = { 320.0f, 340.0f };

                gpuFire.VisualGraph.Nodes.push_back(pIntensity);
                gpuFire.VisualGraph.Nodes.push_back(pAge);
                gpuFire.VisualGraph.Nodes.push_back(nMul);
                gpuFire.VisualGraph.Nodes.push_back(pTint);
                gpuFire.VisualGraph.Links.push_back({ "l_int_a", "p_intensity", "value", "n_mul_size", "a" });
                gpuFire.VisualGraph.Links.push_back({ "l_age_b", "n_age", "normalized", "n_mul_size", "b" });
                gpuFire.VisualGraph.Links.push_back({ "l_mul_sz", "n_mul_size", "out", "ctx_update", "sizeScale" });
                gpuFire.VisualGraph.Links.push_back({ "l_tint_col", "p_tint", "value", "ctx_update", "colorMultiply" });
            }

            EmitterDefinition cpuEmbers;
            cpuEmbers.Id = "cpu_embers";
            cpuEmbers.Name = "CPU Embers";
            cpuEmbers.Enabled = true;
            cpuEmbers.RequestedRoute = VFXExecutionRoute::CPU;
            cpuEmbers.OutputKind = VFXOutputKind::Billboard;
            cpuEmbers.Resources.UseTexture = true;
            cpuEmbers.Resources.TexturePath = "textures/vfx_fire_flipbook.tga";
            cpuEmbers.Config = ParticleEmitterConfig::CreateNeutral();
            cpuEmbers.Config.EmissionRate = 18.0f;
            cpuEmbers.Config.MaxParticles = 512;
            cpuEmbers.Config.Lifetime = { 0.8f, 1.5f };
            cpuEmbers.Config.InitialSpeed = { 1.8f, 3.2f };
            cpuEmbers.Config.BlendMode = ParticleBlendMode::Additive;
            cpuEmbers.Config.StartColor = glm::vec4(1.0f, 0.85f, 0.25f, 1.0f);
            cpuEmbers.Config.Bursts.emplace_back(0.0f, 4u, 4u, 1u, 0.0f);

            outSmokeFire.Emitters = { gpuFire, cpuEmbers };
        }

        // 2. Canonical Moving Ribbon Trail
        outRibbon = ParticleEffectDefinition{};
        outRibbon.SchemaVersion = 3;
        outRibbon.Name = "MovingRibbonTrail";
        outRibbon.Looping = true;
        outRibbon.Duration = 4.0f;
        {
            EmitterDefinition rb;
            rb.Id = "ribbon_trail";
            rb.Name = "Ribbon Trail";
            rb.Enabled = true;
            rb.RequestedRoute = VFXExecutionRoute::CPU;
            rb.OutputKind = VFXOutputKind::Ribbon;
            rb.Resources.MaterialPath = "materials/M_VFXRibbonTrail.kiteasset";
            rb.MaterialAssetUUID = 92020102ULL;
            rb.Resources.UseTexture = true;
            rb.Resources.TexturePath = "textures/vfx_ribbon_glow.tga";
            rb.Config = ParticleEmitterConfig::CreateNeutral();
            rb.Config.SimulationSpace = ParticleSimulationSpace::World;
            rb.Config.EmissionRate = 60.0f;
            rb.Config.RateOverDistance = 12.0f;
            rb.Config.Lifetime = { 0.9f, 0.9f };
            rb.Config.InitialSpeed = { 2.5f, 4.0f };
            rb.Config.StartSize = { 0.3f, 0.3f };
            rb.Config.Bursts.emplace_back(0.0f, 2u, 2u, 1u, 0.0f);
            rb.Config.Ribbon.Width = 0.35f;
            rb.Config.Ribbon.MaxNodesPerTrail = 32;
            rb.Config.Ribbon.UVMode = VFXRibbonUVMode::Stretch;
            rb.Config.BlendMode = ParticleBlendMode::Additive;
            rb.Config.StartColor = glm::vec4(0.25f, 0.85f, 1.0f, 1.0f);
            outRibbon.Emitters = { rb };
        }

        // 3. Canonical M19 Socket Impact & Mesh Debris + CPU->GPU Child Spark Burst
        outSocketDebris = ParticleEffectDefinition{};
        outSocketDebris.SchemaVersion = 3;
        outSocketDebris.Name = "SocketImpactDebris";
        outSocketDebris.Looping = true;
        outSocketDebris.Duration = 3.0f;
        outSocketDebris.SignificancePolicy = VFXSignificancePolicy::AuthoritativeGameplay;
        {
            EmitterDefinition debris;
            debris.Id = "debris_primary";
            debris.Name = "Physics Mesh Debris";
            debris.Enabled = true;
            debris.RequestedRoute = VFXExecutionRoute::CPU;
            debris.OutputKind = VFXOutputKind::Mesh;
            debris.MeshRef = "meshes/debris_chunk.kitemesh";
            debris.Resources.MaterialPath = "materials/M_VFXDebrisOpaque.kiteasset";
            debris.MaterialAssetUUID = 92020103ULL;
            debris.Config = ParticleEmitterConfig::CreateNeutral();
            debris.Config.SimulationSpace = ParticleSimulationSpace::World;
            debris.Config.EmissionRate = 0.0f;
            debris.Config.MaxParticles = 64;
            debris.Config.Lifetime = { 2.0f, 2.0f };
            debris.Config.InitialSpeed = { 0.0f, 0.0f };
            debris.Config.GravityModifier = 0.0f;
            debris.Config.CastShadows = true;
            debris.Config.Enable3DOrientation = true;
            debris.Config.Collision.Enabled = true;
            debris.Config.Collision.CollisionMode = ParticleCollisionMode::ScenePhysics;
            debris.Config.Collision.CollisionLayerMask = 0xFFFFFFFFFFFFFFFFull;
            debris.Config.Collision.Restitution = 0.45f;
            debris.Config.Bursts.emplace_back(0.0f, 3u, 3u, 1u, 0.0f);
            debris.Config.Modules.SubEmitters = true;
            debris.Config.Modules.Forces = true;
            {
                SubEmitterConfig sub;
                sub.Trigger = SubEmitterTrigger::Collision;
                sub.TargetEmitterName = "gpu_child_sparks";
                sub.EmitCount = 6u;
                sub.Probability = 1.0f;
                sub.InheritColor = true;
                sub.InheritVelocity = true;
                debris.Config.SubEmitters.push_back(sub);
            }

            EmitterDefinition childSparks;
            childSparks.Id = "gpu_child_sparks";
            childSparks.Name = "GPU Child Sparks";
            childSparks.Enabled = true;
            childSparks.TriggerOnly = true;
            childSparks.RequestedRoute = VFXExecutionRoute::GPU;
            childSparks.OutputKind = VFXOutputKind::Billboard;
            childSparks.Resources.UseTexture = true;
            childSparks.Resources.TexturePath = "textures/vfx_ribbon_glow.tga";
            childSparks.Config = ParticleEmitterConfig::CreateNeutral();
            childSparks.Config.SimulationSpace = ParticleSimulationSpace::World;
            childSparks.Config.EmissionRate = 0.0f;
            childSparks.Config.MaxParticles = 512;
            childSparks.Config.BlendMode = ParticleBlendMode::Additive;
            childSparks.Config.StartColor = glm::vec4(1.0f, 0.7f, 0.1f, 1.0f);

            VFXEventLink evLink;
            evLink.ChannelId = "impact_sparks";
            evLink.SourceEmitterId = "debris_primary";
            evLink.TargetEmitterId = "gpu_child_sparks";
            evLink.Trigger = SubEmitterTrigger::Collision;
            evLink.SpawnCount = 6u;
            evLink.InheritPosition = true;
            evLink.Probability = 1.0f;

            outSocketDebris.Emitters = { debris, childSparks };
            outSocketDebris.EventLinks.push_back(evLink);
        }

        // Negative fixture 1: Cycle + Missing Blackboard Parameter
        outNegCycle = ParticleEffectDefinition{};
        outNegCycle.SchemaVersion = 3;
        outNegCycle.Name = "CorruptGraph_Cycle";
        outNegCycle.AuthoringMode = VFXAuthoringMode::VisualGraph;
        {
            EmitterDefinition em;
            em.Id = "neg_cycle";
            em.Name = "NegCycle";
            em.RequestedRoute = VFXExecutionRoute::CPU;
            em.VisualGraph = VFXEmitterGraph::CreateDefaultStackEquivalent();
            VFXGraphNode a;
            a.NodeId = "cyc_a";
            a.Kind = VFXGraphNodeKind::Add;
            a.Stage = VFXGraphStage::Update;
            VFXGraphNode p;
            p.NodeId = "missing_p";
            p.Kind = VFXGraphNodeKind::ExposedParam;
            p.ParamId = "MissingBlackboardParam";
            p.Stage = VFXGraphStage::Update;
            em.VisualGraph.Nodes.push_back(a);
            em.VisualGraph.Nodes.push_back(p);
            em.VisualGraph.Links.push_back({ "l_cyc1", "cyc_a", "out", "cyc_a", "a" });
            em.VisualGraph.Links.push_back({ "l_miss", "missing_p", "value", "cyc_a", "b" });
            em.VisualGraph.Links.push_back({ "l_sink", "cyc_a", "out", "ctx_update", "sizeScale" });
            outNegCycle.Emitters = { em };
        }

        // Negative fixture 2: Forced unsupported GPU route with JoltRaycast
        outNegGpuJolt = ParticleEffectDefinition{};
        outNegGpuJolt.SchemaVersion = 3;
        outNegGpuJolt.Name = "UnsupportedGPURoute_JoltRaycast";
        outNegGpuJolt.AuthoringMode = VFXAuthoringMode::VisualGraph;
        {
            EmitterDefinition em;
            em.Id = "neg_gpu_jolt";
            em.Name = "NegGpuJolt";
            em.RequestedRoute = VFXExecutionRoute::GPU;
            em.VisualGraph = VFXEmitterGraph::CreateDefaultStackEquivalent();
            VFXGraphNode jolt;
            jolt.NodeId = "jolt_node";
            jolt.Kind = VFXGraphNodeKind::JoltRaycast;
            jolt.Stage = VFXGraphStage::Update;
            em.VisualGraph.Nodes.push_back(jolt);
            em.VisualGraph.Links.push_back({ "l_kill", "jolt_node", "hit", "ctx_update", "kill" });
            outNegGpuJolt.Emitters = { em };
        }
    }

    bool GenerateCommittedM20Fixtures(const std::filesystem::path& m20Root) {
        const auto assets = m20Root / "assets";
        const auto negDir = m20Root / "negative";
        std::error_code ec;
        std::filesystem::create_directories(assets / "vfx", ec);
        std::filesystem::create_directories(assets / "materials", ec);
        std::filesystem::create_directories(assets / "textures", ec);
        std::filesystem::create_directories(assets / "meshes", ec);
        std::filesystem::create_directories(assets / "scenes", ec);
        std::filesystem::create_directories(negDir, ec);

        AssetStateGuard assetGuard;
        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        // Project
        {
            auto proj = Project::New(m20Root);
            DETACH_VFX_CHECK(bool(proj), "Created M20_VFXShowcase project");
            auto& cfg = proj->GetConfig();
            cfg.Name = "M20_VFXShowcase";
            cfg.AssetDirectory = "assets";
            cfg.StartScene = "scenes/VFXShowcase.kitescene";
            cfg.RHIBackend = "Direct3D12";
            ProjectSerializer ser(proj);
            DETACH_VFX_CHECK(ser.Serialize(m20Root / "M20_VFXShowcase.kiteproj"), "Serialized M20_VFXShowcase.kiteproj");
        }

        // Textures & Mesh
        DETACH_VFX_CHECK(WriteFlipbookTestTGA(assets / "textures/vfx_fire_flipbook.tga"), "Wrote vfx_fire_flipbook.tga");
        DETACH_VFX_CHECK(WriteSolidTGA(assets / "textures/vfx_ribbon_glow.tga", { 80, 220, 255, 255 }), "Wrote vfx_ribbon_glow.tga");
        DETACH_VFX_CHECK(WriteSolidTGA(assets / "textures/editor_guide.tga", { 255, 220, 40, 255 }), "Wrote editor_guide.tga");
        const auto srcMesh = std::filesystem::path(KITE_TEST_SOURCE_DIR) / "Tests/Fixtures/Assets/models/SportsCar_Wheel.kitemesh";
        DETACH_VFX_CHECK(std::filesystem::copy_file(srcMesh, assets / "meshes/debris_chunk.kitemesh",
                                                    std::filesystem::copy_options::overwrite_existing, ec),
                         "Copied debris_chunk.kitemesh");

        // MaterialGraphs
        auto addPinF = [](std::string n, float v) -> MaterialGraphPin {
            return { std::move(n), MaterialValueType::Float, MaterialValue{ MaterialValueType::Float, { v } }, {} };
        };
        auto addPinV2 = [](std::string n, std::vector<float> v) -> MaterialGraphPin {
            return { std::move(n), MaterialValueType::Float2, MaterialValue{ MaterialValueType::Float2, std::move(v) }, {} };
        };
        auto addPinV3 = [](std::string n, std::vector<float> v) -> MaterialGraphPin {
            return { std::move(n), MaterialValueType::Float3, MaterialValue{ MaterialValueType::Float3, std::move(v) }, {} };
        };
        auto promoteOutput = [](MaterialGraphDocument& doc) {
            const auto* masterDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
            doc.Nodes[0].Inputs.clear();
            for (const auto& pin : masterDef->Signatures.back().Inputs) {
                doc.Nodes[0].Inputs.push_back({ pin.Name, *pin.Type, pin.Default, {} });
            }
        };
        auto makeNode = [](uint64_t id, std::string type, std::vector<MaterialGraphPin> inputs,
                           std::vector<MaterialGraphPin> outputs, std::vector<MaterialNodeProperty> props = {}) {
            MaterialGraphNode n;
            n.ID = id;
            n.Type = std::move(type);
            n.Inputs = std::move(inputs);
            n.Outputs = std::move(outputs);
            n.Properties = std::move(props);
            return n;
        };

        {
            auto doc = MaterialGraph::Create("M_VFXSmokeFire");
            doc.Identity = 92020101ULL;
            doc.SurfaceType = "Transparent";
            doc.CullMode = "None";
            doc.DepthWrite = false;
            promoteOutput(doc);
            doc.Nodes.push_back(makeNode(2, "ParticleColor", {},
                { { "rgba", MaterialValueType::Float4, {}, {} },
                  { "rgb", MaterialValueType::Float3, {}, {} },
                  { "a", MaterialValueType::Float, {}, {} } }));
            doc.Nodes.push_back(makeNode(3, "FlipbookUV", {},
                { { "uv0", MaterialValueType::Float2, {}, {} },
                  { "uv1", MaterialValueType::Float2, {}, {} },
                  { "blend", MaterialValueType::Float, {}, {} } }));
            doc.Nodes.push_back(makeNode(4, "SampleTexture2D", { addPinV2("uv", { 0.0f, 0.0f }) },
                { { "rgba", MaterialValueType::Float4, {}, {} },
                  { "rgb", MaterialValueType::Float3, {}, {} },
                  { "a", MaterialValueType::Float, {}, {} } },
                { { "texturePath", std::string("textures/vfx_fire_flipbook.tga"), {} },
                  { "colorSpace", std::string("sRGB"), {} },
                  { "sampler", std::string("LinearClamp"), {} },
                  { "fallback", std::string("White"), {} } }));
            doc.Nodes.push_back(makeNode(5, "SoftParticleFade", { addPinF("depthDistance", 0.5f) },
                { { "fade", MaterialValueType::Float, {}, {} } }));
            doc.Nodes.push_back(makeNode(6, "ParticleAge", {},
                { { "age", MaterialValueType::Float2, {}, {} },
                  { "normalized", MaterialValueType::Float, {}, {} },
                  { "seconds", MaterialValueType::Float, {}, {} } }));
            doc.Nodes.push_back(makeNode(7, "Multiply",
                { addPinV3("a", { 1.0f, 1.0f, 1.0f }), addPinV3("b", { 1.0f, 1.0f, 1.0f }) },
                { { "result", MaterialValueType::Float3, {}, {} } }));
            doc.Nodes.push_back(makeNode(8, "Multiply",
                { addPinF("a", 1.0f), addPinF("b", 1.0f) },
                { { "result", MaterialValueType::Float, {}, {} } }));
            doc.Nodes.push_back(makeNode(9, "Multiply",
                { addPinF("a", 1.0f), addPinF("b", 1.0f) },
                { { "result", MaterialValueType::Float, {}, {} } }));
            doc.Connections = {
                { { 3, "uv0" }, { 4, "uv" }, {} },
                { { 4, "rgb" }, { 7, "a" }, {} },
                { { 2, "rgb" }, { 7, "b" }, {} },
                { { 7, "result" }, { 1, "Emission" }, {} },
                { { 7, "result" }, { 1, "BaseColor" }, {} },
                { { 4, "a" }, { 8, "a" }, {} },
                { { 2, "a" }, { 8, "b" }, {} },
                { { 8, "result" }, { 9, "a" }, {} },
                { { 5, "fade" }, { 9, "b" }, {} },
                { { 9, "result" }, { 1, "Opacity" }, {} }
            };
            MaterialGraphDiagnostic mgDiag;
            DETACH_VFX_CHECK(MaterialGraph::Save(assets / "materials/M_VFXSmokeFire.kiteasset", doc, &mgDiag),
                             ("Saved M_VFXSmokeFire.kiteasset: " + mgDiag.Message).c_str());
        }

        {
            auto doc = MaterialGraph::Create("M_VFXRibbonTrail");
            doc.Identity = 92020102ULL;
            doc.SurfaceType = "Transparent";
            doc.CullMode = "None";
            doc.DepthWrite = false;
            promoteOutput(doc);
            doc.Nodes.push_back(makeNode(2, "ParticleColor", {},
                { { "rgba", MaterialValueType::Float4, {}, {} },
                  { "rgb", MaterialValueType::Float3, {}, {} },
                  { "a", MaterialValueType::Float, {}, {} } }));
            doc.Nodes.push_back(makeNode(3, "SampleTexture2D", { addPinV2("uv", { 0.5f, 0.5f }) },
                { { "rgba", MaterialValueType::Float4, {}, {} },
                  { "rgb", MaterialValueType::Float3, {}, {} },
                  { "a", MaterialValueType::Float, {}, {} } },
                { { "texturePath", std::string("textures/vfx_ribbon_glow.tga"), {} },
                  { "colorSpace", std::string("sRGB"), {} },
                  { "sampler", std::string("LinearClamp"), {} },
                  { "fallback", std::string("White"), {} } }));
            doc.Nodes.push_back(makeNode(4, "Multiply",
                { addPinV3("a", { 1.0f, 1.0f, 1.0f }), addPinV3("b", { 1.0f, 1.0f, 1.0f }) },
                { { "result", MaterialValueType::Float3, {}, {} } }));
            doc.Connections = {
                { { 3, "rgb" }, { 4, "a" }, {} },
                { { 2, "rgb" }, { 4, "b" }, {} },
                { { 4, "result" }, { 1, "Emission" }, {} },
                { { 4, "result" }, { 1, "BaseColor" }, {} },
                { { 2, "a" }, { 1, "Opacity" }, {} }
            };
            MaterialGraphDiagnostic mgDiag;
            DETACH_VFX_CHECK(MaterialGraph::Save(assets / "materials/M_VFXRibbonTrail.kiteasset", doc, &mgDiag),
                             ("Saved M_VFXRibbonTrail.kiteasset: " + mgDiag.Message).c_str());
        }

        {
            auto doc = MaterialGraph::Create("M_VFXDebrisOpaque");
            doc.Identity = 92020103ULL;
            doc.SurfaceType = "Opaque";
            promoteOutput(doc);
            doc.Nodes.push_back(makeNode(2, "ParticleColor", {},
                { { "rgba", MaterialValueType::Float4, {}, {} },
                  { "rgb", MaterialValueType::Float3, {}, {} },
                  { "a", MaterialValueType::Float, {}, {} } }));
            doc.Connections = {
                { { 2, "rgb" }, { 1, "BaseColor" }, {} }
            };
            MaterialGraphDiagnostic mgDiag;
            DETACH_VFX_CHECK(MaterialGraph::Save(assets / "materials/M_VFXDebrisOpaque.kiteasset", doc, &mgDiag),
                             ("Saved M_VFXDebrisOpaque.kiteasset: " + mgDiag.Message).c_str());
        }

        ParticleEffectDefinition smokeFire, ribbon, socketDebris, negCycle, negGpuJolt;
        BuildCanonicalM20FixtureDefinitions(smokeFire, ribbon, socketDebris, negCycle, negGpuJolt);

        uint64_t uuidSmoke = 92020201ULL;
        uint64_t uuidRibbon = 92020202ULL;
        uint64_t uuidDebris = 92020203ULL;
        uint64_t uuidNeg1 = 92020291ULL;
        uint64_t uuidNeg2 = 92020292ULL;
        std::vector<VFXDiagnostic> diags;
        DETACH_VFX_CHECK(VFXAssetCodec::SaveToFile(PathToUtf8(assets / "vfx/SmokeAndFire.kiteasset"), smokeFire, &uuidSmoke, &diags, false),
                         (diags.empty() ? "Saved canonical SmokeAndFire.kiteasset" : diags.back().Message).c_str());
        DETACH_VFX_CHECK(VFXAssetCodec::SaveToFile(PathToUtf8(assets / "vfx/MovingRibbonTrail.kiteasset"), ribbon, &uuidRibbon, &diags, false),
                         (diags.empty() ? "Saved canonical MovingRibbonTrail.kiteasset" : diags.back().Message).c_str());
        DETACH_VFX_CHECK(VFXAssetCodec::SaveToFile(PathToUtf8(assets / "vfx/SocketImpactDebris.kiteasset"), socketDebris, &uuidDebris, &diags, false),
                         (diags.empty() ? "Saved canonical SocketImpactDebris.kiteasset" : diags.back().Message).c_str());
        DETACH_VFX_CHECK(VFXAssetCodec::SaveToFile(PathToUtf8(negDir / "CorruptGraph_Cycle.kiteasset"), negCycle, &uuidNeg1, &diags, false),
                         (diags.empty() ? "Saved negative CorruptGraph_Cycle.kiteasset" : diags.back().Message).c_str());
        DETACH_VFX_CHECK(VFXAssetCodec::SaveToFile(PathToUtf8(negDir / "UnsupportedGPURoute_JoltRaycast.kiteasset"), negGpuJolt, &uuidNeg2, &diags, false),
                         (diags.empty() ? "Saved negative UnsupportedGPURoute_JoltRaycast.kiteasset" : diags.back().Message).c_str());

        AssetManager::Sync();

        // Showcase scene containing all 3 canonical effects, prefab/parameter overrides, 2nd camera PiP, BoneSocket, and Script driver
        {
            Scene scene;
            Entity sky = scene.CreateEntity("ShowcaseSky");
            sky.AddComponent<SkyboxComponent>().Enabled = false;

            Entity cam = scene.CreateEntity("MainCamera");
            cam.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 2.0f, 9.5f);
            auto& cc = cam.AddComponent<CameraComponent>();
            cc.Primary = true;
            cc.FOV = 50.0f;

            Entity secCam = scene.CreateEntity("SecondaryCamera");
            secCam.GetComponent<TransformComponent>().Translation = glm::vec3(4.0f, 3.0f, 6.0f);
            auto& sc = secCam.AddComponent<CameraComponent>();
            sc.Primary = false;
            sc.FOV = 50.0f;

            Entity light = scene.CreateEntity("KeyLight");
            auto& dl = light.AddComponent<DirectionalLightComponent>();
            dl.Intensity = 2.0f;
            dl.AmbientIntensity = 0.35f;

            Entity smokeA = scene.CreateEntity("SmokeFire_A");
            smokeA.GetComponent<TransformComponent>().Translation = glm::vec3(-3.0f, 0.0f, 0.0f);
            auto& vfxA = smokeA.AddComponent<VFXComponent>();
            vfxA.SetReference(UUID(uuidSmoke), "vfx/SmokeAndFire.kiteasset");

            Entity smokeB = scene.CreateEntity("SmokeFire_B");
            smokeB.GetComponent<TransformComponent>().Translation = glm::vec3(-1.0f, 0.0f, 0.0f);
            smokeB.AddComponent<PrefabInstanceComponent>("prefabs/SmokeFirePrefab.kiteprefab", UUID(92020301ULL), UUID(92020302ULL), true);
            auto& vfxB = smokeB.AddComponent<VFXComponent>();
            vfxB.SetReference(UUID(uuidSmoke), "vfx/SmokeAndFire.kiteasset");
            vfxB.SetParameterOverride("Intensity", VFXTypedValue::FromFloat(2.0f));
            vfxB.SetParameterOverride("FlameTint", VFXTypedValue::FromVec4(glm::vec4(0.2f, 0.85f, 1.0f, 1.0f)));

            Entity ribbonEnt = scene.CreateEntity("RibbonOrbit");
            ribbonEnt.GetComponent<TransformComponent>().Translation = glm::vec3(1.5f, 0.5f, 0.0f);
            auto& vfxR = ribbonEnt.AddComponent<VFXComponent>();
            vfxR.SetReference(UUID(uuidRibbon), "vfx/MovingRibbonTrail.kiteasset");

            Entity socketAnchor = scene.CreateEntity("SocketAnchor");
            socketAnchor.GetComponent<TransformComponent>().Translation = glm::vec3(3.2f, 1.5f, 0.0f);
            auto& bsc = socketAnchor.AddComponent<BoneSocketComponent>();
            bsc.SocketName = "HandSocket";
            bsc.BoneName = "RightHand";

            Entity impactEnt = scene.CreateEntity("SocketImpact");
            impactEnt.GetComponent<TransformComponent>().Translation = glm::vec3(3.2f, 1.5f, 0.0f);
            auto& vfxD = impactEnt.AddComponent<VFXComponent>();
            vfxD.SetReference(UUID(uuidDebris), "vfx/SocketImpactDebris.kiteasset");

            DETACH_VFX_CHECK(SceneSerializer(&scene).Serialize(assets / "scenes/VFXShowcase.kitescene"),
                             "Serialized VFXShowcase.kitescene");
        }
        return true;
    }

    bool VerifyCommittedM20CanonicalAndNegativeFixtures() {
        const auto m20Root = std::filesystem::path(KITE_TEST_SOURCE_DIR) / "Tests/Fixtures/M20";
        const auto m20Assets = m20Root / "assets";
        const auto negDir = m20Root / "negative";
        DETACH_VFX_CHECK(std::filesystem::exists(m20Root / "M20_VFXShowcase.kiteproj") &&
                         std::filesystem::exists(m20Assets / "vfx/SmokeAndFire.kiteasset") &&
                         std::filesystem::exists(m20Assets / "vfx/MovingRibbonTrail.kiteasset") &&
                         std::filesystem::exists(m20Assets / "vfx/SocketImpactDebris.kiteasset") &&
                         std::filesystem::exists(negDir / "CorruptGraph_Cycle.kiteasset") &&
                         std::filesystem::exists(negDir / "UnsupportedGPURoute_JoltRaycast.kiteasset") &&
                         std::filesystem::exists(m20Root / "Scripts/VFXShowcaseDriverScript.hpp"),
                         "All M20 canonical, negative, and driver script fixtures exist on disk");

        // Verify C++ driver script keeps Scripts zero-Kite::VFX boundary
        const std::string driverText = ReadWholeText(m20Root / "Scripts/VFXShowcaseDriverScript.hpp");
        DETACH_VFX_CHECK(driverText.find("VFXComponent") == std::string::npos &&
                         driverText.find("ParticleSystem") == std::string::npos &&
                         driverText.find("SceneVFXSystem") == std::string::npos &&
                         driverText.find("OnVFXCollision") != std::string::npos,
                         "VFXShowcaseDriverScript keeps ABI-safe zero-Kite::VFX boundary");

        AssetStateGuard assetGuard;
        FileSystem::SetAssetDirectory(m20Assets);
        AssetManager::Init(m20Assets);

        // 1. Canonical asset round-trip & transitive dependency closure
        ParticleEffectDefinition smokeDef, ribbonDef, debrisDef;
        uint64_t uS = 0, uR = 0, uD = 0;
        std::vector<VFXDiagnostic> diags;
        DETACH_VFX_CHECK(VFXAssetCodec::LoadFromFile(PathToUtf8(m20Assets / "vfx/SmokeAndFire.kiteasset"), smokeDef, &uS, &diags, false) && uS != 0,
                         "Loaded SmokeAndFire.kiteasset cleanly");
        DETACH_VFX_CHECK(VFXAssetCodec::LoadFromFile(PathToUtf8(m20Assets / "vfx/MovingRibbonTrail.kiteasset"), ribbonDef, &uR, &diags, false) && uR != 0,
                         "Loaded MovingRibbonTrail.kiteasset cleanly");
        DETACH_VFX_CHECK(VFXAssetCodec::LoadFromFile(PathToUtf8(m20Assets / "vfx/SocketImpactDebris.kiteasset"), debrisDef, &uD, &diags, false) && uD != 0,
                         "Loaded SocketImpactDebris.kiteasset cleanly");
        DETACH_VFX_CHECK(smokeDef.ComputeSemanticHash() != 0 && smokeDef.Emitters.size() == 2 &&
                         smokeDef.Emitters[0].VisualGraph.Enabled && smokeDef.ExposedParameters.size() == 2,
                         "SmokeAndFire VisualGraph and Blackboard parameters intact after load");

        const auto smokeDeps = VFXAssetCodec::EnumerateVFXDependencies(smokeDef);
        const auto debrisDeps = VFXAssetCodec::EnumerateVFXDependencies(debrisDef);
        auto hasDep = [](const std::vector<VFXAssetDependency>& list, const std::string& p, VFXDependencyRole role) {
            for (const auto& d : list) {
                if (d.Path == p && d.Role == role) return true;
            }
            return false;
        };
        DETACH_VFX_CHECK(hasDep(smokeDeps, "materials/M_VFXSmokeFire.kiteasset", VFXDependencyRole::RequiredForRuntime) &&
                         hasDep(smokeDeps, "textures/editor_guide.tga", VFXDependencyRole::EditorOnly) &&
                         hasDep(debrisDeps, "meshes/debris_chunk.kitemesh", VFXDependencyRole::RequiredForRuntime),
                         "Canonical fixtures expose accurate RequiredForRuntime vs EditorOnly dependencies");

        // OpenGL fallback diagnostic on SmokeAndFire GPU emitter
        {
            VFXRouteContext glCtx{};
            glCtx.GpuSimulationAvailable = false;
            const auto glRes = VFXRoutePolicy::ResolveEmitter(smokeDef.Emitters[0], &smokeDef, glCtx);
            DETACH_VFX_CHECK(glRes.ResolvedRoute == VFXExecutionRoute::CPU && !glRes.DiagnosticReason.empty(),
                             "OpenGL route policy cleanly falls back SmokeAndFire GPU emitter to CPU with diagnostic");
        }

        // 2. Negative fixtures fail with exact compiler diagnostics
        {
            ParticleEffectDefinition negCycleDef, negGpuDef;
            uint64_t uN1 = 0, uN2 = 0;
            DETACH_VFX_CHECK(VFXAssetCodec::LoadFromFile(PathToUtf8(negDir / "CorruptGraph_Cycle.kiteasset"), negCycleDef, &uN1, &diags, false),
                             "Loaded CorruptGraph_Cycle.kiteasset");
            DETACH_VFX_CHECK(VFXAssetCodec::LoadFromFile(PathToUtf8(negDir / "UnsupportedGPURoute_JoltRaycast.kiteasset"), negGpuDef, &uN2, &diags, false),
                             "Loaded UnsupportedGPURoute_JoltRaycast.kiteasset");

            VFXCompiledEmitterIR ir1, ir2;
            std::vector<VFXGraphDiagnostic> gDiags1, gDiags2;
            DETACH_VFX_CHECK(!VFXEffectCompiler::CompileEmitter(negCycleDef, negCycleDef.Emitters[0], 1u, ir1, gDiags1) && !gDiags1.empty(),
                             "CorruptGraph_Cycle fails graph compiler cleanly");
            DETACH_VFX_CHECK(!VFXEffectCompiler::CompileEmitter(negGpuDef, negGpuDef.Emitters[0], 1u, ir2, gDiags2) && !gDiags2.empty() &&
                             gDiags2[0].Code == "VFX_GRAPH_ROUTE_VIOLATION",
                             "UnsupportedGPURoute_JoltRaycast reports VFX_GRAPH_ROUTE_VIOLATION");
        }

        // 3. Showcase Scene deserialization + dual-instance parameter overrides + MovingRibbon teleport cut + Jolt SocketImpact + pooled lifetimes
        {
            Scene showcaseScene;
            SceneSerializer sSer(&showcaseScene);
            DETACH_VFX_CHECK(sSer.Deserialize(m20Assets / "scenes/VFXShowcase.kitescene"),
                             "Deserialized committed VFXShowcase.kitescene");

            PhysicsSettings physCfg;
            physCfg.MaxBodies = 128;
            physCfg.MaxBodyPairs = 128;
            physCfg.MaxContactConstraints = 128;
            physCfg.TempAllocatorSizeMB = 2;
            PhysicsScene physics(physCfg);
            physics.CreatePlane(glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));

            uint32_t collisionBusEvents = 0;
            showcaseScene.GetEventBus().Subscribe("OnVFXCollision", UUID{0}, [&](const SceneEvent&) {
                ++collisionBusEvents;
            });

            Entity smokeA, smokeB, ribbonEnt, impactEnt;
            for (auto e : showcaseScene.GetRegistry().view<TagComponent>()) {
                const auto& tag = showcaseScene.GetRegistry().get<TagComponent>(e).Tag;
                if (tag == "SmokeFire_A") smokeA = Entity{ e, &showcaseScene };
                else if (tag == "SmokeFire_B") smokeB = Entity{ e, &showcaseScene };
                else if (tag == "RibbonOrbit") ribbonEnt = Entity{ e, &showcaseScene };
                else if (tag == "SocketImpact") impactEnt = Entity{ e, &showcaseScene };
            }
            DETACH_VFX_CHECK(smokeA && smokeB && ribbonEnt && impactEnt && smokeB.HasComponent<PrefabInstanceComponent>(),
                             "All canonical showcase entities and PrefabInstanceComponent loaded");

            const auto hA = showcaseScene.GetVFXSystem().EnsureInstance(showcaseScene, static_cast<entt::entity>(smokeA), &physics);
            const auto hB = showcaseScene.GetVFXSystem().EnsureInstance(showcaseScene, static_cast<entt::entity>(smokeB), &physics);
            VFXTypedValue valA, valB;
            DETACH_VFX_CHECK(showcaseScene.GetVFXSystem().GetEffectiveParameter(hA, "Intensity", valA) &&
                             showcaseScene.GetVFXSystem().GetEffectiveParameter(hB, "Intensity", valB) &&
                             std::abs(valA.VecVal.x - 1.25f) < 1e-4f && std::abs(valB.VecVal.x - 2.0f) < 1e-4f,
                             "Two SmokeAndFire instances preserve independent per-instance Intensity overrides");

            // Ribbon motion + explicit teleport cut + offscreen pause & return
            const auto hRib = showcaseScene.GetVFXSystem().EnsureInstance(showcaseScene, static_cast<entt::entity>(ribbonEnt), &physics);
            for (int step = 0; step < 5; ++step) {
                ribbonEnt.GetComponent<TransformComponent>().Translation = glm::vec3(1.5f + static_cast<float>(step) * 0.4f, 0.5f, 0.0f);
                showcaseScene.GetVFXSystem().TickFixed(showcaseScene, Timestep(1.0f / 60.0f), &physics);
            }
            showcaseScene.GetVFXSystem().NotifyTeleportCut(hRib);
            ribbonEnt.GetComponent<TransformComponent>().Translation = glm::vec3(51.5f, 0.5f, 0.0f);
            for (int step = 0; step < 3; ++step) {
                ribbonEnt.GetComponent<TransformComponent>().Translation = glm::vec3(51.5f + static_cast<float>(step) * 0.4f, 0.5f, 0.0f);
                showcaseScene.GetVFXSystem().TickFixed(showcaseScene, Timestep(1.0f / 60.0f), &physics);
            }
            const auto* ribInst = showcaseScene.GetVFXSystem().GetInstance(hRib);
            DETACH_VFX_CHECK(ribInst != nullptr && !ribInst->Emitters.empty(), "Ribbon instance active");
            const auto& ribOut = ribInst->Emitters[0].RibbonBuilder.GetOutput();
            DETACH_VFX_CHECK(ribOut.Indices.size() >= 6, "Ribbon builder generated strip indices across orbit + post-teleport");
            for (size_t i = 0; i + 1 < ribOut.Nodes.size(); ++i) {
                const bool endOfStrip = (ribOut.Nodes[i].SegmentFlags & VFXRibbonSegmentFlag_StripEnd) != 0;
                const float dist = glm::length(ribOut.Nodes[i + 1].Position - ribOut.Nodes[i].Position);
                DETACH_VFX_CHECK(endOfStrip || dist < 10.0f, "Ribbon teleport cut prevents cross-map strip bridge");
            }

            // SocketImpactDebris Jolt collision + SceneEventBus callback + CPU->GPU spark child + 2 pooled transient lifetimes
            const auto hImp = showcaseScene.GetVFXSystem().EnsureInstance(showcaseScene, static_cast<entt::entity>(impactEnt), &physics);
            auto* impInst = showcaseScene.GetVFXSystem().GetInstance(hImp);
            DETACH_VFX_CHECK(impInst != nullptr && impInst->Emitters.size() == 2 && impInst->Emitters[0].System != nullptr,
                             "SocketImpactDebris instantiated primary mesh debris + GPU child spark emitter");
            ParticleSpawnData sp;
            sp.Position = glm::vec3(3.2f, 0.25f, 0.0f);
            sp.Velocity = glm::vec3(0.0f, -6.0f, 0.0f);
            sp.Lifetime = 2.0f;
            impInst->Emitters[0].System->GetPool().Spawn(sp);
            showcaseScene.GetVFXSystem().TickFixed(showcaseScene, Timestep(0.1f), &physics);
            const bool childTriggered =
                !impInst->Emitters[1].GpuBridgePositionsAndScales.empty() ||
                (impInst->Emitters[1].System && impInst->Emitters[1].System->GetActiveParticleCount() >= 6u);
            if (!(collisionBusEvents >= 1 && childTriggered)) {
                std::cerr << "  [SocketImpact Debug] collisionBusEvents=" << collisionBusEvents
                          << " sysCollisions=" << impInst->Emitters[0].System->GetCollisionCount()
                          << " gpuBridge=" << impInst->Emitters[1].GpuBridgePositionsAndScales.size()
                          << " childActive=" << (impInst->Emitters[1].System ? impInst->Emitters[1].System->GetActiveParticleCount() : 0u)
                          << "\n";
            }
            DETACH_VFX_CHECK(collisionBusEvents >= 1 && childTriggered,
                             "SocketImpactDebris Jolt collision triggers OnVFXCollision callback AND child spark burst");

            const auto t1 = showcaseScene.GetVFXSystem().SpawnTransientEffect(debrisDef, nullptr, glm::vec3(0.0f, 2.0f, 0.0f));
            const auto t2 = showcaseScene.GetVFXSystem().SpawnTransientEffect(debrisDef, nullptr, glm::vec3(1.0f, 2.0f, 0.0f));
            DETACH_VFX_CHECK(t1.Slot != t2.Slot || t1.Generation != t2.Generation,
                             "Two pooled transient SocketImpactDebris instances run independent handle lifetimes");
        }

        // 4. Cook committed M20_VFXShowcase.kiteproj into Data.kitepak and audit transitive closure & EditorOnly stripping
        {
            const auto outDir = std::filesystem::temp_directory_path() / "kite_m20_d11_committed_cook";
            std::error_code ec;
            std::filesystem::remove_all(outDir, ec);
            TempDirCleanup cleanupCook{ outDir, false };

            CookSettings settings;
            settings.ProjectPath = m20Root / "M20_VFXShowcase.kiteproj";
            settings.AssetDirectory = m20Assets;
            settings.OutputDirectory = outDir;
            settings.PackageName = "Data.kitepak";
            settings.BakeMeshesToBinary = false;
            settings.IncludeShaders = true;
            settings.ShaderDirectory = KITE_SHADER_DIR;
            settings.CopyExecutables = false;
            settings.InspectAssetDependencies = InspectVFXForCook;
            const CookResult cookRes = ProjectCooker::CookProject(settings);
            DETACH_VFX_CHECK(cookRes.Success, ("Cooked committed M20_VFXShowcase cleanly: " + cookRes.ErrorMessage).c_str());

            Package pkg;
            DETACH_VFX_CHECK(pkg.Open(cookRes.PackagePath), "Opened cooked M20_VFXShowcase Data.kitepak");
            const char* mustExist[] = {
                "Project.kiteproj",
                "scenes/VFXShowcase.kitescene",
                "vfx/SmokeAndFire.kiteasset",
                "vfx/MovingRibbonTrail.kiteasset",
                "vfx/SocketImpactDebris.kiteasset",
                "materials/M_VFXSmokeFire.kiteasset",
                "materials/M_VFXRibbonTrail.kiteasset",
                "materials/M_VFXDebrisOpaque.kiteasset",
                "textures/vfx_fire_flipbook.tga",
                "textures/vfx_ribbon_glow.tga",
                "meshes/debris_chunk.kitemesh"
            };
            for (const char* entry : mustExist) {
                DETACH_VFX_CHECK(pkg.HasEntry(entry), (std::string("Committed showcase pak has ") + entry).c_str());
            }
            DETACH_VFX_CHECK(!pkg.HasEntry("textures/editor_guide.tga"),
                             "Committed showcase pak strips EditorOnly textures/editor_guide.tga");
        }

        return true;
    }

    bool RunMode(const std::string& mode) {
        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto tempBase = std::filesystem::temp_directory_path();
        const auto authoringRoot = tempBase / ("kite_m20_b42_author_" + mode + "_" + stamp);
        const auto detachedDir = tempBase / ("kite_m20_b42_detached_" + mode + "_" + stamp);

        // Confirm test directory is outside KiteEngine checkout
        {
            const auto repoCanon = std::filesystem::weakly_canonical(KITE_TEST_SOURCE_DIR);
            const auto detachedCanon = std::filesystem::weakly_canonical(tempBase);
            const auto rel = detachedCanon.lexically_relative(repoCanon);
            DETACH_VFX_CHECK(rel.empty() || rel.is_absolute() || *rel.begin() == "..",
                             "Detached test root resolves outside KiteEngine checkout");
        }

        TempDirCleanup cleanAuthor{ authoringRoot, false };
        TempDirCleanup cleanDetached{ detachedDir, true };
        AssetStateGuard assetGuard;
        JobGuard jobGuard;

        VFXFixtureInfo authored;
        DETACH_VFX_CHECK(AuthorMultiEmitterVFXProject(authoringRoot, authored),
                         "Authored multi-emitter VFX fixture project");

        CookSettings cookSettings;
        cookSettings.ProjectPath = authored.ProjectPath;
        cookSettings.AssetDirectory = authored.AssetsDir;
        cookSettings.OutputDirectory = detachedDir;
        cookSettings.PackageName = "Data.kitepak";
        cookSettings.BakeMeshesToBinary = false;
        cookSettings.IncludeShaders = true;
        cookSettings.ShaderDirectory = KITE_SHADER_DIR;
        cookSettings.ExecutableDirectory = KITE_DETACHED_RUNTIME_DIR;
        cookSettings.CopyExecutables = true;
        cookSettings.RequireScriptsDll = true;
        cookSettings.InspectAssetDependencies = InspectVFXForCook;
        const CookResult cookRes = ProjectCooker::CookProject(cookSettings);
        DETACH_VFX_CHECK(cookRes.Success && cookRes.RuntimeCopied && cookRes.ScriptsCopied,
                         ("AssetCooker produced detached package & executables: " + cookRes.ErrorMessage).c_str());

        DETACH_VFX_CHECK(VerifyPackagedEntriesAndExclusions(cookRes.PackagePath, true),
                         "Verified Data.kitepak transitive VFX closure, shaders, and EditorOnly stripping");

        if (mode == "cook") {
            DETACH_VFX_CHECK(VerifyCommittedM20CanonicalAndNegativeFixtures(),
                             "Verified committed M20 canonical/negative fixtures and Data.kitepak transitive closure");
            const auto negRoot = tempBase / ("kite_m20_b42_neg_" + stamp);
            TempDirCleanup cleanNeg{ negRoot, false };
            DETACH_VFX_CHECK(RunMissingReferencedVFXNegativeCheck(authored.AssetsDir, authored.ProjectPath, negRoot),
                             "Verified missing referenced MultiBurst.kiteasset fails explicitly without hidden fallback");
            std::filesystem::remove_all(authoringRoot);
            cleanDetached.KeepOnExit = false;
            return true;
        }

        // Capture loose Runtime reference frame BEFORE deleting authoringRoot so loose vs packaged parity is verified
        std::filesystem::path looseFramePath = detachedDir / "loose_vfx_frame.png";
        const std::string runtimeBackendArg = (mode == "gl") ? "opengl" : ((mode == "vulkan") ? "vulkan" : "d3d12");
        const std::string expectedBackend = (mode == "gl") ? "OpenGL" : ((mode == "vulkan") ? "Vulkan" : "Direct3D 12");
#ifdef _WIN32
        const auto runtimeExe = detachedDir / "KiteRuntime.exe";
        if (mode != "gl") {
            uint32_t looseExit = 1;
            std::string looseLog;
            const std::string looseArgs = "--project=" + PathToUtf8(authored.ProjectPath) +
                                          " --backend=" + runtimeBackendArg +
                                          " --no-fallback --frames=12 --capture-frame=" + PathToUtf8(looseFramePath);
            DETACH_VFX_CHECK(RunDetachedExecutable(runtimeExe, std::filesystem::path(KITE_TEST_SOURCE_DIR), looseArgs, detachedDir / "loose_run.log", 90000u, looseExit, looseLog),
                             "Executed loose KiteRuntime VFX capture for parity check");
            DETACH_VFX_CHECK(looseExit == 0u && VerifyDetachedVFXCapturePng(looseFramePath, mode + "-loose"),
                             "Verified loose KiteRuntime VFX capture before detached Data.kitepak launch");
        }
#endif

        // Delete authoring tree AND remove any loose Resources/Shaders from detachedDir BEFORE launching KiteRuntime.exe!
        std::error_code ec;
        std::filesystem::remove_all(authoringRoot, ec);
        DETACH_VFX_CHECK(!std::filesystem::exists(authoringRoot), "Removed authoring tree before launching KiteRuntime");
        if (std::filesystem::exists(detachedDir / "Resources/Shaders", ec)) {
            std::filesystem::remove_all(detachedDir / "Resources/Shaders", ec);
        }
        DETACH_VFX_CHECK(!std::filesystem::exists(detachedDir / "Resources/Shaders"),
                         "Verified detached directory has zero loose Resources/Shaders folder");
        DETACH_VFX_CHECK(!std::filesystem::exists(detachedDir / "Project.kiteproj") &&
                         !std::filesystem::exists(detachedDir / "assets"),
                         "Verified detached directory has zero loose Project.kiteproj or assets/");

        FileSystem::UnmountPackage();
        AssetManager::Shutdown();

#ifdef _WIN32
        {
            uint32_t exitCode = 1;
            std::string log;
            DETACH_VFX_CHECK(RunDetachedExecutable(runtimeExe, detachedDir, "--check-content", detachedDir / "preflight.log", 60000u, exitCode, log),
                             "Executed detached KiteRuntime --check-content");
            DETACH_VFX_CHECK(exitCode == 0u && log.find("Compiled Runtime content preflight passed") != std::string::npos,
                             ("Detached --check-content exited 0 (code=" + std::to_string(exitCode) + ")").c_str());
        }

        {
            uint32_t exitCode = 1;
            std::string log;
            const std::string extraVal = (mode == "gl") ? "" : " --rhi-validation";
            const std::string args = "--backend=" + runtimeBackendArg + " --no-fallback" + extraVal + " --frames=12 --capture-frame=vfx_frame.png";
            DETACH_VFX_CHECK(RunDetachedExecutable(runtimeExe, detachedDir, args, detachedDir / "vfx_run.log", 90000u, exitCode, log),
                             "Executed detached KiteRuntime VFX capture");
            const char* captureToken = (mode == "gl") ? "RUNTIME_FRAME_CAPTURED_GL" : "RUNTIME_FRAME_CAPTURED";
            const bool frameCheck = (mode == "gl")
                ? (log.find("Runtime: Simulation lifecycle started successfully.") != std::string::npos)
                : (log.find("Runtime frames presented: 12") != std::string::npos);
            DETACH_VFX_CHECK(exitCode == 0u &&
                             frameCheck &&
                             log.find(captureToken) != std::string::npos &&
                             log.find("ok=true") != std::string::npos,
                             ("Detached VFX run exited cleanly and captured vfx_frame.png (code=" + std::to_string(exitCode) + ")").c_str());
            DETACH_VFX_CHECK(VerifyNoGPUValidationErrors(log, expectedBackend, mode),
                             "Detached VFX run passed strict backend and zero-validation-error checks");
            DETACH_VFX_CHECK(VerifyDetachedVFXCapturePng(detachedDir / "vfx_frame.png", mode),
                             "Verified multi-emitter VFX red+blue pixels from detached Data.kitepak");
        }
#else
        std::cerr << "Detached Runtime process launch is only implemented on Win32.\n";
        return false;
#endif

        cleanDetached.KeepOnExit = false;
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    Log::Init();
    std::string mode = (argc > 1 && argv[1]) ? ToLowerCopy(argv[1]) : "cook";
    if (mode == "generate-fixtures") {
        const std::filesystem::path targetDir = (argc > 2 && argv[2])
            ? std::filesystem::path(argv[2])
            : (std::filesystem::path(KITE_TEST_SOURCE_DIR) / "Tests/Fixtures/M20");
        JobGuard jobGuard;
        if (!GenerateCommittedM20Fixtures(targetDir)) {
            std::cerr << "[DetachedRuntimeVFX] generate-fixtures FAIL\n";
            return 1;
        }
        std::cout << "[DetachedRuntimeVFX] generate-fixtures PASS -> " << targetDir << "\n";
        return 0;
    }
    if (mode != "cook" && mode != "dx12" && mode != "vulkan" && mode != "gl") {
        std::cerr << "Usage: KiteDetachedRuntimeVFXTests [cook|dx12|vulkan|gl|generate-fixtures <dir>]\n";
        return 1;
    }
    if (!RunMode(mode)) {
        std::cerr << "[DetachedRuntimeVFX] " << mode << " FAIL\n";
        return 1;
    }
    std::cout << "[DetachedRuntimeVFX] " << mode << " PASS\n";
    return 0;
}
