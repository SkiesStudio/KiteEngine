#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/RenderWorker.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <KiteTerrain/NativeTerrain.hpp>

#include "Test_MinimalRenderSettings.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace Kite::TestM49AsyncWorker {
namespace {

bool Check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] AsyncRenderWorkerTerrain: " << msg << "\n";
        return false;
    }
    return true;
}

const char* CurrentBuildConfig() noexcept {
#ifdef NDEBUG
    return "Release";
#else
    return "Debug";
#endif
}

std::string HexEncode(std::string_view bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2u);
    for (unsigned char b : bytes) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0Fu]);
    }
    return out;
}

std::string MakePluginSectionName(const char* typeId) {
    return std::string("KitePlugin_") + HexEncode(typeId ? typeId : "");
}

std::vector<std::string> MakePluginSectionLines(std::uint32_t schema,
                                                bool required,
                                                bool entityRefs,
                                                const std::string& payload) {
    return {
        "      Schema: " + std::to_string(schema),
        std::string("      Required: ") + (required ? "true" : "false"),
        std::string("      EntityReferences: ") + (entityRefs ? "true" : "false"),
        "      Payload: " + HexEncode(payload)
    };
}

struct LoadedTerrainPlugin {
    HMODULE Handle = nullptr;
    PluginRuntime::NativePlugin Plugin;
    using FnDescriptor = const PluginRuntime::PluginDescriptor* (*)() noexcept;
    using FnStart = bool (*)(const PluginRuntime::PluginHostApi*) noexcept;
    using FnStop = void (*)() noexcept;
    static inline FnDescriptor s_Desc = nullptr;
    static inline FnStart s_Start = nullptr;
    static inline FnStop s_Stop = nullptr;

    bool Load(const char* utf8Path,
              const char* sdkFp,
              PluginServiceSession& session,
              PluginRuntime::RegistrationRegistry& reg) {
        const int wLen = MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, nullptr, 0);
        if (wLen <= 0) return false;
        std::wstring wPath(static_cast<std::size_t>(wLen), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, wPath.data(), wLen);
        Handle = LoadLibraryExW(wPath.c_str(), nullptr,
                                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!Handle) return false;
        s_Desc = reinterpret_cast<FnDescriptor>(GetProcAddress(Handle, "kite_plugin_get_descriptor"));
        s_Start = reinterpret_cast<FnStart>(GetProcAddress(Handle, "kite_plugin_start"));
        s_Stop = reinterpret_cast<FnStop>(GetProcAddress(Handle, "kite_plugin_stop"));
        if (!s_Desc || !s_Start || !s_Stop) return false;

        PluginRuntime::StaticModule mod{};
        mod.Descriptor = []() noexcept -> const PluginRuntime::PluginDescriptor* { return s_Desc(); };
        mod.Start = [](const PluginRuntime::PluginHostApi* h) noexcept -> bool { return s_Start(h); };
        mod.Stop = []() noexcept { s_Stop(); };

        PluginRuntime::LoadRequest req{};
        req.Expected.PluginId = "kite.terrain";
        req.Expected.ModuleName = "TerrainRuntime";
        req.Expected.Kind = Plugin::ModuleKind::Runtime;
        req.Expected.Product = Plugin::ProductKind::Runtime;
        req.Expected.Configuration = CurrentBuildConfig();
        req.Expected.SdkFingerprint = sdkFp;
        req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
        session.Attach(req);

        std::string diag;
        return Plugin.LoadStatic(req, mod, reg, diag);
    }

    template <typename Fn>
    Fn Resolve(const char* name) const noexcept {
        return Handle ? reinterpret_cast<Fn>(GetProcAddress(Handle, name)) : nullptr;
    }

    void Unload() {
        Plugin.Stop();
        if (Handle) {
            FreeLibrary(Handle);
            Handle = nullptr;
        }
    }

    ~LoadedTerrainPlugin() { Unload(); }
};

bool HasNonBlackPixels(const std::vector<uint8_t>& rgba8) {
    for (size_t i = 0u; i + 3u < rgba8.size(); i += 4u) {
        if (rgba8[i] != 0u || rgba8[i + 1u] != 0u || rgba8[i + 2u] != 0u) {
            return true;
        }
    }
    return false;
}

struct BackendAsyncOutcome {
    bool Executed = false;
    bool Passed = true;
};

BackendAsyncOutcome RunBackendAsyncWorker(RHI::RHIType backend, const char* tag) {
    BackendAsyncOutcome outcome{};
    RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
        std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

    RegisterCoreEngineSubsystems();
    std::string initErr;
    if (!Check(EngineSubsystemRegistry::Get().InitAll(&initErr), std::string(tag) + " InitAll: " + initErr)) {
        outcome.Passed = false;
        return outcome;
    }

    const uint64_t valBefore = RHI::GetRHIValidationErrorCount();
    bool ok = true;

    {
        RenderWorker worker;
        RenderWorkerConfig wcfg{};
        wcfg.Device.PreferredBackend = backend;
        wcfg.Device.AllowFallback = false;
        wcfg.Device.Headless = true;
        wcfg.Device.EnableValidation = true;
        wcfg.QueueCapacity = 2u;
        wcfg.InitializeDevice = true;
        wcfg.AdoptExistingDevice = false;

        if (!worker.Start(wcfg) || !worker.WaitUntilReady(30000u)) {
            worker.Stop();
            if (RHI::RHIShaderCompiler::Get().IsInitialized()) RHI::RHIShaderCompiler::Get().Shutdown();
            EngineSubsystemRegistry::Get().ShutdownAll();
            std::cout << "[WARN] AsyncWorker " << tag << " unavailable; skipping.\n";
            return outcome;
        }

        outcome.Executed = true;
        ok &= Check(RHI::RHIDevice::Get().IsNativeReady() && !RHI::RHIDevice::Get().CanCreateResources(),
                    std::string(tag) + ": Main thread must see native device active without owner rights");

        {
            PluginRuntime::RegistrationRegistry reg;
            PluginServiceSession session(reg);
            std::string bindErr;
            ok &= Check(session.Bind(bindErr), std::string(tag) + " PluginServiceSession::Bind: " + bindErr);

            LoadedTerrainPlugin terrainDll;
            ok &= Check(terrainDll.Load(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, KiteRuntimeHost_SdkFingerprint(), session, reg),
                        std::string(tag) + " Load KiteTestTerrainRuntimeDll");
            auto fnSyncNow = terrainDll.Resolve<bool (*)(void*, double, double, double) noexcept>("kite_terrain_sync_clipmap_now");
            ok &= Check(fnSyncNow != nullptr, std::string(tag) + " Resolve kite_terrain_sync_clipmap_now");

            if (ok) {
                PhysicsScene phys{};
                auto scene = std::make_unique<Scene>();

                // Lighting for visible terrain render
                Entity sunEnt = scene->CreateEntity("AsyncTerrainSun");
                auto& sun = scene->GetRegistry().emplace<DirectionalLightComponent>(static_cast<entt::entity>(sunEnt));
                sun.Color = { 1.0f, 0.96f, 0.92f };
                sun.Intensity = 3.0f;
                scene->GetRegistry().get<TransformComponent>(static_cast<entt::entity>(sunEnt)).Rotation =
                    glm::quat(glm::radians(glm::vec3{ -45.0f, 35.0f, 0.0f }));
                scene->MarkTransformDirty(static_cast<entt::entity>(sunEnt));

                // 1) Default MeshLODOrNanite Terrain entity (procedural:// chunks & texture arrays)
                Entity meshTerrainEnt = scene->CreateEntity("AsyncMeshTerrain");
                meshTerrainEnt.AddComponent<TransformComponent>(glm::vec3{ 0.0f });
                KiteTerrain::NativeTerrain meshInit{};
                meshInit.Width = 65u;
                meshInit.Depth = 65u;
                meshInit.ChunkSize = 33u;
                meshInit.Spacing = 2.0f;
                meshInit.RenderMode = KiteTerrain::TerrainRenderMode::MeshLODOrNanite;
                meshInit.EnsureRuntimeStorage(true);
                ok &= Check(scene->DeserializeExtension(
                                meshTerrainEnt, MakePluginSectionName("kite.terrain/Terrain"),
                                MakePluginSectionLines(2u, true, false, meshInit.Write())),
                            std::string(tag) + " Attach MeshLODOrNanite Terrain");

                // 2) GPUHeightfieldClipmap Terrain entity (deferred clipmap atlas textures)
                Entity clipTerrainEnt = scene->CreateEntity("AsyncClipmapTerrain");
                clipTerrainEnt.AddComponent<TransformComponent>(glm::vec3{ 0.0f, 1.5f, 0.0f });
                KiteTerrain::NativeTerrain clipInit{};
                clipInit.Width = 65u;
                clipInit.Depth = 65u;
                clipInit.ChunkSize = 33u;
                clipInit.Spacing = 2.0f;
                clipInit.RenderMode = KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap;
                clipInit.ClipmapConfig.Enabled = true;
                clipInit.ClipmapConfig.AtlasTileSize = 65u;
                clipInit.ClipmapConfig.AtlasTilesPerSide = 1u;
                clipInit.EnsureRuntimeStorage(true);
                ok &= Check(scene->DeserializeExtension(
                                clipTerrainEnt, MakePluginSectionName("kite.terrain/Terrain"),
                                MakePluginSectionLines(2u, true, false, clipInit.Write())),
                            std::string(tag) + " Attach GPUHeightfieldClipmap Terrain");

                if (auto* hostApi = terrainDll.Plugin.GetHostApi()) {
                    void* clipComp = KiteRuntimeHost_GetV1()->GetComponent(
                        KiteRuntimeHost_GetV1()->User,
                        hostApi->owner_id,
                        { scene->GetInstanceId(), static_cast<std::uint64_t>(clipTerrainEnt.GetUUID()) },
                        "kite.terrain/Terrain");
                    if (clipComp) {
                        (void)fnSyncNow(clipComp, 64.0, 10.0, 64.0);
                    }
                }

                constexpr uint32_t kW = 320u;
                constexpr uint32_t kH = 180u;
                PerspectiveCamera cam(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.25f, 2000.0f);
                cam.SetViewMatrix(glm::lookAt(glm::vec3{ 64.0f, 44.0f, -24.0f },
                                              glm::vec3{ 64.0f, 0.0f, 64.0f },
                                              glm::vec3{ 0.0f, 1.0f, 0.0f }),
                                  glm::vec3{ 64.0f, 44.0f, -24.0f });

                bool sawDeferredFirstFrame = false;
                uint32_t completed = 0u;
                uint32_t succeeded = 0u;
                RenderCpuImage captured{};
                constexpr uint32_t kFrames = 2u;

                for (uint32_t f = 0u; f < kFrames && ok; ++f) {
                    if (worker.GetInFlightCount() >= wcfg.QueueCapacity) {
                        (void)worker.WaitForAvailableSlot(5000u);
                    }
                    RenderWorkerFrame wf{};
                    (void)worker.AcquireRecycledWorld(wf.World);
                    ExtractRenderWorldInto(*scene, wf.World, {});
                    if (f == 0u) {
                        sawDeferredFirstFrame = (wf.World.PendingProceduralResources != nullptr);
                    }
                    wf.Request.Kind = RenderViewKind::Main;
                    wf.Request.Width = kW;
                    wf.Request.Height = kH;
                    wf.Request.Camera = cam;
                    wf.Request.CameraCut = (f == 0u);
                    wf.Request.ViewInstanceKey = 0x49A501ull;
                    wf.Request.Settings = Kite::TestSupport::MakeMinimalRenderSettings();
                    wf.Request.Settings.GeometryRouteMode = (f == 0u)
                        ? GeometryVisibilityMode::VisibilityIndexed
                        : GeometryVisibilityMode::CPUForward;
                    wf.RequestId = static_cast<uint64_t>(f) + 1ull;
                    wf.CaptureRgba8 = true;
                    ok &= Check(worker.Submit(std::move(wf)), std::string(tag) + " Submit failed on frame " + std::to_string(f));
                    // Drain frame 0 before extracting frame 1 so frame 1 also exercises steady-state cache hit.
                    ok &= Check(worker.DrainAndWait(15000u, false), std::string(tag) + " DrainAndWait failed");
                    RenderWorkerResult res{};
                    while (worker.Poll(res)) {
                        ++completed;
                        if (res.Result.Success && res.DidMainView) {
                            ++succeeded;
                        } else {
                            std::cerr << "[FAIL] AsyncRenderWorkerTerrain " << tag
                                      << " frame render error: " << res.Result.ErrorMessage << "\n";
                        }
                        captured = std::move(res.Image);
                    }
                }

                ok &= Check(sawDeferredFirstFrame,
                            std::string(tag) + ": Frame 0 extraction must defer procedural resources on non-owner thread");
                ok &= Check(completed == kFrames && succeeded == kFrames,
                            std::string(tag) + ": Expected all async terrain frames to render cleanly");
                ok &= Check(captured.Width == kW && captured.Height == kH && HasNonBlackPixels(captured.Rgba8),
                            std::string(tag) + ": Async rendered terrain frame must be valid non-black RGBA8");

                scene->Clear();
                scene.reset();
            }

            terrainDll.Unload();
            session.Stop();
        }

        RenderWorld discarded{};
        while (worker.AcquireRecycledWorld(discarded)) {}
        worker.Stop();
    }

    ok &= Check(RHI::GetRHIValidationErrorCount() == valBefore,
                std::string(tag) + ": Validation error count increased during async terrain render");

    if (RHI::RHIShaderCompiler::Get().IsInitialized()) RHI::RHIShaderCompiler::Get().Shutdown();
    EngineSubsystemRegistry::Get().ShutdownAll();
    outcome.Passed = ok;
    return outcome;
}

} // namespace

bool RunGPUChecks() {
    const auto d3d = RunBackendAsyncWorker(RHI::RHIType::Direct3D12, "Direct3D12");
    const auto vk = RunBackendAsyncWorker(RHI::RHIType::Vulkan, "Vulkan");
    bool ok = d3d.Passed && vk.Passed;
    ok &= Check(d3d.Executed || vk.Executed, "At least one backend must execute async RenderWorker terrain checks");
    if (ok) {
        std::cout << "[PASS] KiteM49AsyncRenderWorkerTerrain checks passed.\n";
    }
    return ok;
}

} // namespace Kite::TestM49AsyncWorker
