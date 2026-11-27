#include <Axle/AssetCooker.hpp>
#include <Axle/AssetDSL.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/CameraComponents.hpp>
#include <Axle/Components.hpp>
#include <Axle/Entity.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/ImageSource.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/LightingComponents.hpp>
#include <Axle/Log.hpp>
#include <Axle/MaterialGraph.hpp>
#include <Axle/Package.hpp>
#include <Axle/ParticleEffectDefinition.hpp>
#include <Axle/ParticleModules.hpp>
#include <Axle/Path.hpp>
#include <Axle/PerspectiveCamera.hpp>
#include <Axle/Project.hpp>
#include <Axle/ProjectSerializer.hpp>
#include <Axle/Scene.hpp>
#include <Axle/SceneSerializer.hpp>
#include <Axle/SceneVFXSystem.hpp>
#include <Axle/VFXAssetCodec.hpp>
#include <Axle/VFXComponents.hpp>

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

using namespace Axle;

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
        outInfo.ProjectPath = authoringRoot / "Project.axleproj";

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
            cfg.StartScene = "scenes/VFXDetachedSmoke.axlescene";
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
            DETACH_VFX_CHECK(projSer.Serialize(outInfo.ProjectPath), "Serialized authoring Project.axleproj");
        }

        // 2. Runtime white texture + EditorOnly texture + forbidden raw FBX
        DETACH_VFX_CHECK(WriteSolidTGA(assets / "textures/vfx_spark.tga", { 255, 255, 255, 255 }),
                         "Created runtime texture vfx_spark.tga");
        DETACH_VFX_CHECK(WriteSolidTGA(assets / "textures/editor_guide.tga", { 255, 255, 0, 255 }),
                         "Created EditorOnly texture editor_guide.tga");
        DETACH_VFX_CHECK(WriteDummyText(assets / "raw/unused.fbx", "FBX raw authoring stub"),
                         "Created raw/unused.fbx");

        // 3. Unlit particle MaterialGraph (materials/M_VFXRed.axleasset) referencing textures/vfx_spark.tga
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
            DETACH_VFX_CHECK(MaterialGraph::Save(assets / "materials/M_VFXRed.axleasset", doc, &mgDiag),
                             ("Saved MaterialGraph M_VFXRed.axleasset: " + mgDiag.Message).c_str());
        }

        // 4. Multi-emitter VFX effect (vfx/MultiBurst.axleasset)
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
            redEmitter.Resources.MaterialPath = "materials/M_VFXRed.axleasset";
            redEmitter.MaterialAssetUUID = 92004201ULL;

            EmitterDefinition blueEmitter = makeStaticEmitter(
                "em_blue_flat", "BlueFlat", glm::vec3(+2.0f, 0.0f, 0.0f), glm::vec4(0.0f, 0.15f, 1.0f, 1.0f));
            blueEmitter.Resources.UseTexture = true;
            blueEmitter.Resources.TexturePath = "textures/vfx_spark.tga";
            blueEmitter.Config.ColorOverLifetime = ColorGradient(
                glm::vec4(0.0f, 0.15f, 1.0f, 1.0f), glm::vec4(0.0f, 0.15f, 1.0f, 1.0f));

            effect.Emitters = { redEmitter, blueEmitter };

            std::vector<VFXDiagnostic> diags;
            DETACH_VFX_CHECK(VFXAssetCodec::SaveToFile(PathToUtf8(assets / "vfx/MultiBurst.axleasset"),
                                                       effect, &outInfo.EffectUUID, &diags, true) &&
                             outInfo.EffectUUID != 0,
                             "Saved MultiBurst.axleasset with AF-01 identity UUID");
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
            vfx.AssetPath = "vfx/MultiBurst.axleasset";
            vfx.AutoPlay = true;
            vfx.Visible = true;
            vfx.InlineDefinition = {};

            DETACH_VFX_CHECK(SceneSerializer(&scene).Serialize(assets / "scenes/VFXDetachedSmoke.axlescene"),
                             "Serialized VFXDetachedSmoke.axlescene");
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
        DETACH_VFX_CHECK(pkg.Open(pakPath), "Opened cooked Data.axlepak");
        const char* requiredAssets[] = {
            "Project.axleproj",
            "scenes/VFXDetachedSmoke.axlescene",
            "materials/M_VFXRed.axleasset",
            "textures/vfx_spark.tga",
            "shaders/VFXParticleUber.hlsl",
            "shaders/VFXVertexPullCommon.hlsli",
            "shaders/MaterialSurface.hlsl"
        };
        for (const char* entry : requiredAssets) {
            DETACH_VFX_CHECK(pkg.HasEntry(entry), (std::string("Data.axlepak contains required entry: ") + entry).c_str());
        }
        DETACH_VFX_CHECK(pkg.HasEntry("vfx/MultiBurst.axleasset") == expectMultiBurstPresent,
                         expectMultiBurstPresent ? "Data.axlepak contains vfx/MultiBurst.axleasset"
                                                 : "Negative Data.axlepak omits vfx/MultiBurst.axleasset");

        if (expectMultiBurstPresent) {
            DETACH_VFX_CHECK(!pkg.HasEntry("textures/editor_guide.tga"),
                             "Data.axlepak strips EditorOnly entry: textures/editor_guide.tga");
        }
        DETACH_VFX_CHECK(!pkg.HasEntry("raw/unused.fbx"),
                         "Data.axlepak strips raw entry: raw/unused.fbx");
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
        DETACH_VFX_CHECK(std::filesystem::remove(brokenAssets / "vfx/MultiBurst.axleasset", ec),
                         "Deleted MultiBurst.axleasset prior to negative cook");

        CookSettings settings;
        settings.ProjectPath = projectPath;
        settings.AssetDirectory = brokenAssets;
        settings.OutputDirectory = brokenExport;
        settings.PackageName = "Data.axlepak";
        settings.BakeMeshesToBinary = false;
        settings.IncludeShaders = true;
        settings.ShaderDirectory = AXLE_SHADER_DIR;
        settings.CopyExecutables = false;
        settings.InspectAssetDependencies = InspectVFXForCook;
        const CookResult res = AssetCooker::CookProject(settings);
        DETACH_VFX_CHECK(res.Success, ("Negative fixture cooked cleanly: " + res.ErrorMessage).c_str());
        DETACH_VFX_CHECK(VerifyPackagedEntriesAndExclusions(res.PackagePath, false),
                         "Verified negative Data.axlepak omits MultiBurst.axleasset and excludes EditorOnly/raw");

        std::filesystem::remove_all(brokenAssets, ec);
        FileSystem::UnmountPackage();
        AssetManager::Shutdown();
        DETACH_VFX_CHECK(FileSystem::MountPackage(res.PackagePath), "Mounted negative Data.axlepak");
        const auto virtualRoot = brokenExport / "assets";
        FileSystem::SetAssetDirectory(virtualRoot);
        AssetManager::Init(virtualRoot);

        Scene brokenScene;
        SceneSerializer ser(&brokenScene);
        DETACH_VFX_CHECK(ser.Deserialize(virtualRoot / "scenes/VFXDetachedSmoke.axlescene"),
                         "Deserialized scene schema referencing missing MultiBurst.axleasset");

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
            std::cerr << "Detached AxleRuntime timed out after " << timeoutMs << "ms\n";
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
        DETACH_VFX_CHECK(logText.find("Runtime render context: Native sampled presentation") != std::string::npos,
                         ("Detached " + label + " used native sampled presentation").c_str());
        const std::string lower = ToLowerCopy(logText);
        DETACH_VFX_CHECK(logText.find("[NRI Error]") == std::string::npos &&
                         logText.find("D3D12 ERROR") == std::string::npos &&
                         logText.find("VUID-") == std::string::npos &&
                         lower.find("validation error") == std::string::npos &&
                         lower.find("falling back to opengl") == std::string::npos,
                         ("Detached " + label + " produced zero NRI/validation errors or OpenGL fallbacks").c_str());
        return true;
    }

    bool RunMode(const std::string& mode) {
        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto tempBase = std::filesystem::temp_directory_path();
        const auto authoringRoot = tempBase / ("axle_m20_b42_author_" + mode + "_" + stamp);
        const auto detachedDir = tempBase / ("axle_m20_b42_detached_" + mode + "_" + stamp);

        // Confirm test directory is outside AxleEngine checkout
        {
            const auto repoCanon = std::filesystem::weakly_canonical(AXLE_TEST_SOURCE_DIR);
            const auto detachedCanon = std::filesystem::weakly_canonical(tempBase);
            const auto rel = detachedCanon.lexically_relative(repoCanon);
            DETACH_VFX_CHECK(rel.empty() || rel.is_absolute() || *rel.begin() == "..",
                             "Detached test root resolves outside AxleEngine checkout");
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
        cookSettings.PackageName = "Data.axlepak";
        cookSettings.BakeMeshesToBinary = false;
        cookSettings.IncludeShaders = true;
        cookSettings.ShaderDirectory = AXLE_SHADER_DIR;
        cookSettings.ExecutableDirectory = AXLE_DETACHED_RUNTIME_DIR;
        cookSettings.CopyExecutables = true;
        cookSettings.RequireScriptsDll = true;
        cookSettings.InspectAssetDependencies = InspectVFXForCook;
        const CookResult cookRes = AssetCooker::CookProject(cookSettings);
        DETACH_VFX_CHECK(cookRes.Success && cookRes.RuntimeCopied && cookRes.ScriptsCopied,
                         ("AssetCooker produced detached package & executables: " + cookRes.ErrorMessage).c_str());

        DETACH_VFX_CHECK(VerifyPackagedEntriesAndExclusions(cookRes.PackagePath, true),
                         "Verified Data.axlepak transitive VFX closure, shaders, and EditorOnly stripping");

        if (mode == "cook") {
            const auto negRoot = tempBase / ("axle_m20_b42_neg_" + stamp);
            TempDirCleanup cleanNeg{ negRoot, false };
            DETACH_VFX_CHECK(RunMissingReferencedVFXNegativeCheck(authored.AssetsDir, authored.ProjectPath, negRoot),
                             "Verified missing referenced MultiBurst.axleasset fails explicitly without hidden fallback");
            std::filesystem::remove_all(authoringRoot);
            cleanDetached.KeepOnExit = false;
            return true;
        }

        // Delete authoring tree AND remove any loose Resources/Shaders from detachedDir BEFORE launching AxleRuntime.exe!
        std::error_code ec;
        std::filesystem::remove_all(authoringRoot, ec);
        DETACH_VFX_CHECK(!std::filesystem::exists(authoringRoot), "Removed authoring tree before launching AxleRuntime");
        if (std::filesystem::exists(detachedDir / "Resources/Shaders", ec)) {
            std::filesystem::remove_all(detachedDir / "Resources/Shaders", ec);
        }
        DETACH_VFX_CHECK(!std::filesystem::exists(detachedDir / "Resources/Shaders"),
                         "Verified detached directory has zero loose Resources/Shaders folder");
        DETACH_VFX_CHECK(!std::filesystem::exists(detachedDir / "Project.axleproj") &&
                         !std::filesystem::exists(detachedDir / "assets"),
                         "Verified detached directory has zero loose Project.axleproj or assets/");

        FileSystem::UnmountPackage();
        AssetManager::Shutdown();

#ifdef _WIN32
        const std::string backendFlag = (mode == "vulkan") ? "vulkan" : "d3d12";
        const std::string expectedBackend = (mode == "vulkan") ? "Vulkan" : "Direct3D 12";
        const auto runtimeExe = detachedDir / "AxleRuntime.exe";

        {
            uint32_t exitCode = 1;
            std::string log;
            DETACH_VFX_CHECK(RunDetachedExecutable(runtimeExe, detachedDir, "--check-content", detachedDir / "preflight.log", 60000u, exitCode, log),
                             "Executed detached AxleRuntime --check-content");
            DETACH_VFX_CHECK(exitCode == 0u && log.find("Compiled Runtime content preflight passed") != std::string::npos,
                             ("Detached --check-content exited 0 (code=" + std::to_string(exitCode) + ")").c_str());
        }

        {
            uint32_t exitCode = 1;
            std::string log;
            const std::string args = "--backend=" + backendFlag + " --no-fallback --rhi-validation --frames=12 --capture-frame=vfx_frame.png";
            DETACH_VFX_CHECK(RunDetachedExecutable(runtimeExe, detachedDir, args, detachedDir / "vfx_run.log", 90000u, exitCode, log),
                             "Executed detached AxleRuntime VFX capture");
            DETACH_VFX_CHECK(exitCode == 0u &&
                             log.find("Runtime frames presented: 12") != std::string::npos &&
                             log.find("RUNTIME_FRAME_CAPTURED") != std::string::npos &&
                             log.find("ok=true") != std::string::npos,
                             ("Detached VFX run exited cleanly and captured vfx_frame.png (code=" + std::to_string(exitCode) + ")").c_str());
            DETACH_VFX_CHECK(VerifyNoGPUValidationErrors(log, expectedBackend, mode),
                             "Detached VFX run passed strict backend and zero-validation-error checks");
            DETACH_VFX_CHECK(VerifyDetachedVFXCapturePng(detachedDir / "vfx_frame.png", mode),
                             "Verified multi-emitter VFX red+blue pixels from detached Data.axlepak");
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
    if (mode != "cook" && mode != "dx12" && mode != "vulkan") {
        std::cerr << "Usage: AxleDetachedRuntimeVFXTests [cook|dx12|vulkan]\n";
        return 1;
    }
    if (!RunMode(mode)) {
        std::cerr << "[DetachedRuntimeVFX] " << mode << " FAIL\n";
        return 1;
    }
    std::cout << "[DetachedRuntimeVFX] " << mode << " PASS\n";
    return 0;
}
