#if defined(_WIN32)
#include <Windows.h>
#endif

#include "Test_MinimalRenderSettings.hpp"

#include <Kite/AssetImportCommon.hpp>
#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <KiteTerrain/NativeTerrain.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {
    using namespace Kite;
    using namespace Kite::RHI;

    bool Check(bool cond, const std::string& msg) {
        if (!cond) std::cerr << "[FAIL] " << msg << "\n";
        return cond;
    }

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const char* stem) {
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            Root = std::filesystem::temp_directory_path() / (std::string("KiteM51Wave2_") + stem + "_" + std::to_string(stamp));
            std::error_code ec;
            std::filesystem::create_directories(Root, ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    bool WriteTextFile(const std::filesystem::path& path, const std::string& content) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f.is_open()) return false;
        f.write(content.data(), static_cast<std::streamsize>(content.size()));
        return f.good();
    }

    std::string HexEncode(std::string_view bytes) {
        static constexpr char kHex[] = "0123456789abcdef";
        std::string out;
        out.reserve(bytes.size() * 2u);
        for (unsigned char b : bytes) {
            out.push_back(kHex[b >> 4u]);
            out.push_back(kHex[b & 0x0Fu]);
        }
        return out;
    }

    std::string MakePluginSectionName(std::string_view typeId) {
        return std::string("KitePlugin_") + HexEncode(typeId);
    }

    std::vector<std::string> MakePluginSectionLines(std::uint32_t schema, bool required, bool containsEntityRefs, const std::string& payload) {
        return {
            "      Schema: " + std::to_string(schema),
            std::string("      Required: ") + (required ? "true" : "false"),
            std::string("      EntityReferences: ") + (containsEntityRefs ? "true" : "false"),
            "      Payload: " + HexEncode(payload)
        };
    }

    struct LoadedTerrainDll {
#if defined(_WIN32)
        HMODULE Handle = nullptr;
        PluginRuntime::NativePlugin Plugin;
        std::uint64_t Owner = 0ull;

        using FnDescriptor = const PluginRuntime::PluginDescriptor* (*)() noexcept;
        using FnStart = bool (*)(const PluginRuntime::PluginHostApi*) noexcept;
        using FnStop = void (*)() noexcept;

        static inline FnDescriptor s_Desc = nullptr;
        static inline FnStart s_Start = nullptr;
        static inline FnStop s_Stop = nullptr;

        static const char* CurrentBuildConfig() noexcept {
#if defined(_DEBUG)
            return "Debug";
#else
            return "Release";
#endif
        }

        bool Load(const char* utf8Path, const char* sdkFp, PluginServiceSession& session, PluginRuntime::RegistrationRegistry& reg) {
            const int wLen = MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, nullptr, 0);
            if (wLen <= 0) return false;
            std::wstring wPath(static_cast<std::size_t>(wLen), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, wPath.data(), wLen);
            Handle = LoadLibraryExW(wPath.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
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
            if (!Plugin.LoadStatic(req, mod, reg, diag)) {
                std::cerr << "[FAIL] Load TerrainRuntime static plugin failed: " << diag << "\n";
                return false;
            }
            Owner = Plugin.GetHostApi()->owner_id;
            return true;
        }

        template <typename Fn>
        Fn Resolve(const char* name) const {
            return Handle ? reinterpret_cast<Fn>(GetProcAddress(Handle, name)) : nullptr;
        }

        void Unload() {
            if (Owner != 0ull) { Plugin.Stop(); Owner = 0ull; }
            if (Handle) { FreeLibrary(Handle); Handle = nullptr; }
        }
        ~LoadedTerrainDll() { Unload(); }
#endif
    };

    struct RGBStats {
        double MeanR = 0.0;
        double MeanG = 0.0;
        double MeanB = 0.0;
    };

    RGBStats InspectRegionRGB(const std::vector<uint32_t>& pixels, uint32_t w, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
        RGBStats st{};
        size_t n = 0u;
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x < x1; ++x) {
                const uint32_t c = pixels[static_cast<size_t>(y) * w + x];
                st.MeanR += static_cast<double>((c >> 0u) & 0xFFu);
                st.MeanG += static_cast<double>((c >> 8u) & 0xFFu);
                st.MeanB += static_cast<double>((c >> 16u) & 0xFFu);
                ++n;
            }
        }
        if (n > 0u) {
            st.MeanR /= static_cast<double>(n);
            st.MeanG /= static_cast<double>(n);
            st.MeanB /= static_cast<double>(n);
        }
        return st;
    }

    double ComputePSNRRGBA8(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double mseSum = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            for (int ch = 0; ch < 3; ++ch) {
                const double d = static_cast<double>((a[i] >> (ch * 8)) & 0xFFu) - static_cast<double>((b[i] >> (ch * 8)) & 0xFFu);
                mseSum += d * d;
            }
        }
        const double mse = mseSum / (static_cast<double>(a.size()) * 3.0);
        return (mse <= 1e-12) ? 120.0 : 10.0 * std::log10((255.0 * 255.0) / mse);
    }

} // namespace

void RunM51TerrainSyncHotReloadPartBGPU(
    Kite::RHI::RHIDevice& device,
    Kite::RHI::RHITexture& col,
    Kite::RHI::RHITexture& dep,
    uint32_t width,
    const char* tag,
    const std::function<bool(Kite::RHI::RHITexture&, std::vector<uint32_t>&)>& readbackFn,
    bool& ioPassed,
    std::vector<uint32_t>& outBeforePx,
    std::vector<uint32_t>& outAfterPx) {
    using namespace Kite;
    using namespace Kite::RHI;

    ScopedTempDir tmp("GpuTerrainSync");
    const std::filesystem::path assetsDir = tmp.Root / "assets";
    std::string imgErr;
    std::vector<uint8_t> green(16u * 16u * 4u), orange(16u * 16u * 4u), flatN(16u * 16u * 4u), domeH(16u * 16u * 4u), ormA(16u * 16u * 4u);
    for (uint32_t y = 0u; y < 16u; ++y) {
        for (uint32_t x = 0u; x < 16u; ++x) {
            const size_t i = (static_cast<size_t>(y) * 16u + x) * 4u;
            const float sx = std::sin(3.14159265f * static_cast<float>(x) / 15.0f);
            const float sy = std::sin(3.14159265f * static_cast<float>(y) / 15.0f);
            const uint8_t hb = static_cast<uint8_t>(std::clamp(std::lround(sx * sy * 220.0f), 10l, 240l));
            green[i + 0u] = 45u;  green[i + 1u] = 210u; green[i + 2u] = 60u;  green[i + 3u] = 255u;
            orange[i + 0u] = 235u; orange[i + 1u] = 90u;  orange[i + 2u] = 35u;  orange[i + 3u] = 255u;
            flatN[i + 0u] = 128u; flatN[i + 1u] = 128u; flatN[i + 2u] = 255u; flatN[i + 3u] = 255u;
            domeH[i + 0u] = hb;   domeH[i + 1u] = hb;   domeH[i + 2u] = hb;   domeH[i + 3u] = 255u;
            ormA[i + 0u] = 230u;  ormA[i + 1u] = 190u;  ormA[i + 2u] = 0u;   ormA[i + 3u] = hb;
        }
    }
    ioPassed &= Check(
        AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/live_green.png", 16u, 16u, green, imgErr) &&
        AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/live_orange.png", 16u, 16u, orange, imgErr) &&
        AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/live_nrm.png", 16u, 16u, flatN, imgErr) &&
        AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/live_h.png", 16u, 16u, domeH, imgErr) &&
        AssetImportCommon::WriteRgba8PngFile(assetsDir / "textures/live_orm.png", 16u, 16u, ormA, imgErr),
        std::string(tag) + ": write terrain sync textures: " + imgErr);

    const std::filesystem::path matAssetPath = assetsDir / "materials/M51_LiveTerrain.kiteasset";
    const std::string liveMatV1 =
        "Material {\n"
        "  Name: \"M51_LiveTerrain\"\n"
        "  TextureMode: \"PackedORM\"\n"
        "  AlbedoMap: \"textures/live_green.png\"\n"
        "  NormalMap: \"textures/live_nrm.png\"\n"
        "  ORMMap: \"textures/live_orm.png\"\n"
        "  HeightMap: \"textures/live_h.png\"\n"
        "  UseAlbedoMap: true\n"
        "  UseNormalMap: true\n"
        "  UseORMMap: true\n"
        "  UseHeightMap: true\n"
        "  HeightScale: 0.06\n"
        "  DisplacementMagnitude: 0.25\n"
        "  DisplacementCenter: 0.0\n"
        "  ReliefMode: \"NaniteTessellation\"\n"
        "}\n";
    ioPassed &= Check(WriteTextFile(matAssetPath, liveMatV1), std::string(tag) + ": write M51_LiveTerrain v1");

    const std::filesystem::path prevAssetDir = FileSystem::GetAssetDirectory();
    FileSystem::SetAssetDirectory(assetsDir);

    RegisterCoreEngineSubsystems();
    std::string initErr;
    const bool initOk = EngineSubsystemRegistry::Get().InitAll(&initErr);
    ioPassed &= Check(initOk, std::string(tag) + ": InitAll: " + initErr);

    if (initOk) {
        PluginRuntime::RegistrationRegistry reg;
        PluginServiceSession session(reg);
        std::string bindErr;
        ioPassed &= Check(session.Bind(bindErr), std::string(tag) + ": session.Bind: " + bindErr);

        LoadedTerrainDll terrainDll;
        ioPassed &= Check(terrainDll.Load(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, KiteRuntimeHost_SdkFingerprint(), session, reg),
                          std::string(tag) + ": load TerrainRuntime");
        auto fnSetMatAsset = terrainDll.Resolve<bool (*)(void*, uint32_t, const char*, bool) noexcept>("kite_terrain_set_layer_material_asset");
        ioPassed &= Check(fnSetMatAsset != nullptr, std::string(tag) + ": resolve kite_terrain_set_layer_material_asset");

        {
            RHISceneRenderer renderer;
            ioPassed &= Check(renderer.Init(device, false), std::string(tag) + ": terrain RHISceneRenderer::Init failed");
            struct RenGuard {
                RHIDevice* Dev;
                RHISceneRenderer* Ren;
                ~RenGuard() { Dev->WaitIdle(); Ren->Shutdown(); }
            } renGuard{ &device, &renderer };

            PhysicsScene phys{};
            Scene scene;
            RHIShaderLibrary::Get().SetShaderRootDirectory(std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
            Entity sunEnt = scene.CreateEntity("Sun");
            auto& sc = sunEnt.AddComponent<DirectionalLightComponent>();
            sc.DirectionMode = SunDirectionMode::AzimuthElevation;
            sc.Azimuth = 45.0f;
            sc.Elevation = 60.0f;
            sc.Intensity = 3.2f;
            sc.AmbientIntensity = 0.28f;
            sc.CastShadows = false;

            Entity terrEnt = scene.CreateEntity("M51SyncTerrain");
            terrEnt.AddComponent<TransformComponent>();
            KiteTerrain::NativeTerrain init{};
            init.Width = 33u; init.Depth = 33u; init.ChunkSize = 33u; init.Spacing = 1.0f;
            init.MaterialPath = BuiltinMasterMaterials::kTerrainSplat;
            init.RenderMode = KiteTerrain::TerrainRenderMode::MeshLODOrNanite;
            init.EnsureRuntimeStorage(true);
            ioPassed &= Check(scene.DeserializeExtension(terrEnt, MakePluginSectionName("kite.terrain/Terrain"),
                                                         MakePluginSectionLines(2u, true, false, init.Write())),
                              std::string(tag) + ": attach M51 terrain");

            scene.OnRuntimeStart(&phys);
            void* tComp = KiteRuntimeHost_GetV1()->GetComponent(
                KiteRuntimeHost_GetV1()->User, terrainDll.Owner,
                { scene.GetInstanceId(), static_cast<uint64_t>(terrEnt.GetUUID()) }, "kite.terrain/Terrain");
            ioPassed &= Check(tComp != nullptr, std::string(tag) + ": resolve Terrain component");
            if (tComp && fnSetMatAsset) {
                ioPassed &= Check(fnSetMatAsset(tComp, 0u, "materials/M51_LiveTerrain.kiteasset", true),
                                  std::string(tag) + ": link Layer 0 MaterialPath");
            }

            PerspectiveCamera cam(52.0f, 1.0f, 0.1f, 200.0f);
            cam.SetViewMatrix(glm::lookAt(glm::vec3(16.0f, 6.0f, 24.0f), glm::vec3(16.0f, 0.0f, 14.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                              glm::vec3(16.0f, 6.0f, 24.0f));
            SceneRenderSettings settings = TestSupport::MakeMinimalRenderSettings();
            settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            settings.EnableBindlessMaterials = true;
            settings.EnableNaniteTessellation = true;
            settings.NaniteTessellationTargetEdgePx = 4.0f;
            settings.NaniteTessellationMaxSubdiv = 4u;

            auto stepAndRender = [&](std::vector<uint32_t>& outPx, const char* stepLabel) {
                session.Drain();
                scene.OnUpdateRuntime(0.016f, &phys);
                session.Drain();
                const RenderWorld rw = ExtractRenderWorld(scene);
                RenderWorld rwMut = rw;
                const bool resOk = ResolveRenderWorldResources(rwMut);
                ioPassed &= Check(resOk && rwMut.Meshes.size() >= 1u,
                                  std::string(tag) + ": Terrain RenderWorld resolve failed (" + stepLabel + ")");
                if (!rwMut.Meshes.empty()) {
                    const auto& mr = rwMut.GetMaterialRecord(rwMut.Meshes[0]);
                    ioPassed &= Check(mr.MaterialPath == BuiltinMasterMaterials::kTerrainSplat &&
                                      mr.UseMaterialGraph && mr.UsesDisplacement &&
                                      std::abs(mr.MaxDisplacementExtent - 0.25f) < 1e-4f,
                                      std::string(tag) + ": M_TerrainSplat displacement binding missing");
                }
                for (int f = 0; f < 2; ++f) {
                    renderer.RenderWorldView(rwMut, cam, &col, &dep, settings, nullptr, {}, f == 0);
                }
                if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) return false;
                return readbackFn(col, outPx);
            };

            ioPassed &= Check(stepAndRender(outBeforePx, "V1"), std::string(tag) + ": Terrain live Frame A failed");
            const RGBStats stA = InspectRegionRGB(outBeforePx, width, 48u, 110u, 208u, 232u);
            ioPassed &= Check(stA.MeanG > stA.MeanR + 15.0,
                              std::string(tag) + ": Terrain before hot-reload must appear vividly green");

            const std::string liveMatV2 =
                "Material {\n"
                "  Name: \"M51_LiveTerrain\"\n"
                "  TextureMode: \"PackedORM\"\n"
                "  AlbedoMap: \"textures/live_orange.png\"\n"
                "  NormalMap: \"textures/live_nrm.png\"\n"
                "  ORMMap: \"textures/live_orm.png\"\n"
                "  HeightMap: \"textures/live_h.png\"\n"
                "  UseAlbedoMap: true\n"
                "  UseNormalMap: true\n"
                "  UseORMMap: true\n"
                "  UseHeightMap: true\n"
                "  HeightScale: 0.06\n"
                "  DisplacementMagnitude: 0.25\n"
                "  DisplacementCenter: 0.0\n"
                "  ReliefMode: \"NaniteTessellation\"\n"
                "}\n";
            ioPassed &= Check(WriteTextFile(matAssetPath, liveMatV2), std::string(tag) + ": hot-reload overwrite M51_LiveTerrain v2");
            ioPassed &= Check(stepAndRender(outAfterPx, "V2"), std::string(tag) + ": Terrain live Frame B failed");

            const RGBStats stB = InspectRegionRGB(outAfterPx, width, 48u, 110u, 208u, 232u);
            const double reloadPsnr = ComputePSNRRGBA8(outBeforePx, outAfterPx);
            std::cout << "[INFO] " << tag << " Terrain Live Hot-Reload: before(R=" << stA.MeanR << ",G=" << stA.MeanG
                      << ") after(R=" << stB.MeanR << ",G=" << stB.MeanG << ") diffPSNR=" << reloadPsnr << " dB\n";
            ioPassed &= Check(stB.MeanR > stB.MeanG + 15.0 && reloadPsnr < 35.0,
                              std::string(tag) + ": Terrain must hot-reload orange albedo immediately");

            scene.OnRuntimeStop();
        }

        terrainDll.Unload();
        session.Stop();
    }
    EngineSubsystemRegistry::Get().ShutdownAll();
    FileSystem::SetAssetDirectory(prevAssetDir);
}
