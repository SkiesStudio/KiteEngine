#if defined(_WIN32)
#include <Windows.h>
#endif
#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/WorldQueryRegistry.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainHeightfieldAtlas.hpp>
#include <KiteWater/NativeWater.hpp>

#include "Test_MinimalRenderSettings.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {
    using namespace Kite;

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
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

    std::string MakePluginSectionName(std::string_view typeId) {
        return std::string("KitePlugin_") + HexEncode(typeId);
    }

    std::vector<std::string> MakePluginSectionLines(std::uint32_t schema,
                                                    bool required,
                                                    bool containsEntityRefs,
                                                    const std::string& payload) {
        return {
            "      Schema: " + std::to_string(schema),
            std::string("      Required: ") + (required ? "true" : "false"),
            std::string("      EntityReferences: ") + (containsEntityRefs ? "true" : "false"),
            "      Payload: " + HexEncode(payload)
        };
    }

    template <int Slot>
    struct LoadedTestDll {
#if defined(_WIN32)
        using FnDescriptor = const Kite::PluginRuntime::PluginDescriptor* (*)() noexcept;
        using FnStart = bool (*)(const Kite::PluginRuntime::PluginHostApi*) noexcept;
        using FnStop = void (*)() noexcept;
        static inline FnDescriptor s_Desc = nullptr;
        static inline FnStart s_Start = nullptr;
        static inline FnStop s_Stop = nullptr;

        HMODULE Handle = nullptr;
        Kite::PluginRuntime::NativePlugin Plugin;
        std::uint64_t Owner = 0ull;

        static const char* CurrentBuildConfig() noexcept {
#if defined(_DEBUG)
            return "Debug";
#else
            return "Release";
#endif
        }

        bool Load(const char* utf8Path,
                  const char* pluginId,
                  const char* moduleName,
                  const char* sdkFp,
                  Kite::PluginServiceSession& session,
                  Kite::PluginRuntime::RegistrationRegistry& registry) {
            const int wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, nullptr, 0);
            if (wideLen <= 0) return false;
            std::wstring widePath(static_cast<std::size_t>(wideLen), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, widePath.data(), wideLen);
            Handle = LoadLibraryExW(widePath.c_str(), nullptr,
                                    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (!Handle) return false;
            s_Desc = reinterpret_cast<FnDescriptor>(GetProcAddress(Handle, "kite_plugin_get_descriptor"));
            s_Start = reinterpret_cast<FnStart>(GetProcAddress(Handle, "kite_plugin_start"));
            s_Stop = reinterpret_cast<FnStop>(GetProcAddress(Handle, "kite_plugin_stop"));
            if (!s_Desc || !s_Start || !s_Stop) return false;

            Kite::PluginRuntime::StaticModule mod{};
            mod.Descriptor = []() noexcept -> const Kite::PluginRuntime::PluginDescriptor* { return s_Desc(); };
            mod.Start = [](const Kite::PluginRuntime::PluginHostApi* h) noexcept -> bool { return s_Start(h); };
            mod.Stop = []() noexcept { s_Stop(); };

            Kite::PluginRuntime::LoadRequest req{};
            req.Expected.PluginId = pluginId;
            req.Expected.ModuleName = moduleName;
            req.Expected.Kind = Kite::Plugin::ModuleKind::Runtime;
            req.Expected.Product = Kite::Plugin::ProductKind::Runtime;
            req.Expected.Configuration = CurrentBuildConfig();
            req.Expected.SdkFingerprint = sdkFp;
            req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
            session.Attach(req);

            std::string err;
            if (!Plugin.LoadStatic(req, mod, registry, err)) {
                std::cerr << "[FAIL] Plugin LoadStatic (" << moduleName << "): " << err << "\n";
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
            if (Owner != 0ull) {
                Plugin.Stop();
                Owner = 0ull;
            }
            if (Handle) {
                FreeLibrary(Handle);
                Handle = nullptr;
            }
        }
        ~LoadedTestDll() { Unload(); }
#endif
    };

    bool LoadShaderText(const std::filesystem::path& path, std::string& outSource) {
        std::ifstream f(path, std::ios::binary);
        if (!f.is_open()) return false;
        std::ostringstream ss;
        ss << f.rdbuf();
        outSource = ss.str();
        return !outSource.empty();
    }

    bool CompileDeformShaderDual(const std::filesystem::path& shaderDir,
                                 const char* filename,
                                 const char* entryPoint,
                                 RHI::RHIShaderStage stage,
                                 const char* shaderModel,
                                 RHI::RHIShaderReflection& outDxilRefl) {
        const std::filesystem::path fullPath = shaderDir / filename;
        std::string src;
        if (!Check(LoadShaderText(fullPath, src), std::string("Missing shader ") + fullPath.string())) {
            return false;
        }
        auto& compiler = RHI::RHIShaderCompiler::Get();
        bool ok = true;
        for (const auto fmt : { RHI::RHIShaderFormat::DXIL, RHI::RHIShaderFormat::SPIRV }) {
            RHI::RHIShaderCompileDesc desc{};
            desc.Source = src;
            desc.SourcePath = fullPath.string();
            desc.IncludeDirs = { shaderDir.string() };
            desc.EntryPoint = entryPoint;
            desc.Stage = stage;
            desc.HLSLVersion = "2021";
            desc.ShaderModel = shaderModel;
            desc.Format = fmt;
            desc.EnableVulkanDXLayout = true;
            desc.VulkanTargetEnv = "vulkan1.3";
            desc.Optimization = true;
            const auto res = compiler.Compile(desc);
            if (!Check(res.Success && res.Bytecode.IsValid(),
                       std::string(filename) + ":" + entryPoint + " (" +
                       (fmt == RHI::RHIShaderFormat::DXIL ? "DXIL" : "SPIRV") + "): " + res.ErrorMessage)) {
                ok = false;
            } else if (fmt == RHI::RHIShaderFormat::DXIL) {
                outDxilRefl = res.Reflection;
            }
        }
        return ok;
    }

    bool ContainsPass(const RenderFrameDiagnostics& diag, std::string_view name) {
        for (const auto& p : diag.Passes) {
            if (p.Name == name) return true;
        }
        return false;
    }

    RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        switch (layout) {
            case nri::Layout::COLOR_ATTACHMENT:         return RHI::RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT: return RHI::RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY:   return RHI::RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE:          return RHI::RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE:  return RHI::RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE:              return RHI::RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION:         return RHI::RHIResourceLayout::CopyDest;
            case nri::Layout::PRESENT:                  return RHI::RHIResourceLayout::Present;
            case nri::Layout::UNDEFINED:
            default:                                    return RHI::RHIResourceLayout::Undefined;
        }
    }

    bool ReadbackRGBA8Texture(RHI::RHIDevice& device, RHI::RHITexture& tex, std::vector<uint32_t>& outPixels) {
        if (!tex.IsValid()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t rowAlign = (std::max)(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 4u) + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = bufSize;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M49DeformReadback";
        if (!rb.Init(rbDesc)) return false;

        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : RHI::RHIResourceLayout::ShaderResource;

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), curLayout, RHI::RHIResourceLayout::CopySource);

        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = bufSize;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, curLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        const auto* srcBytes = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w, srcBytes + static_cast<size_t>(y) * rowPitch, w * 4u);
        }
        rb.Unmap();
        rb.Shutdown();
        return true;
    }

    double ComputePSNRRGBA8(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double mse = 0.0;
        const size_t n = a.size();
        for (size_t i = 0u; i < n; ++i) {
            const uint32_t pa = a[i];
            const uint32_t pb = b[i];
            for (int c = 0; c < 3; ++c) {
                const double va = static_cast<double>((pa >> (c * 8)) & 0xFFu);
                const double vb = static_cast<double>((pb >> (c * 8)) & 0xFFu);
                const double d = va - vb;
                mse += d * d;
            }
        }
        mse /= static_cast<double>(n * 3u);
        if (mse <= 1e-12) return 100.0;
        return 10.0 * std::log10((255.0 * 255.0) / mse);
    }

    RHI::RHITextureDesc MakeTex2DDesc(uint32_t w, uint32_t h, RHI::RHITextureFormat fmt, const char* name) {
        RHI::RHITextureDesc desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = 1u;
        desc.ArrayLayers = 1u;
        desc.SampleCount = 1u;
        desc.IsTextureArray = false;
        desc.Format = fmt;
        desc.Usage = RHI::RHITextureUsage::ShaderResource;
        desc.DebugName = name ? name : "M49DeformTex2D";
        return desc;
    }

    std::shared_ptr<const RHI::RHITexture> CreateAndUploadTex(RHI::RHIDevice& device,
                                                              const RHI::RHITextureDesc& desc,
                                                              const void* const* layerData,
                                                              const uint32_t* layerRowPitches,
                                                              uint32_t layerCount) {
        auto tex = std::make_shared<RHI::RHITexture>();
        if (!tex->Init(desc) || !tex->IsValid() || !tex->GetSRV()) return nullptr;
        std::vector<nri::TextureSubresourceUploadDesc> subs(layerCount);
        for (uint32_t l = 0u; l < layerCount; ++l) {
            subs[l].slices = layerData[l];
            subs[l].sliceNum = 1u;
            subs[l].rowPitch = layerRowPitches[l];
            subs[l].slicePitch = static_cast<uint32_t>(layerRowPitches[l]) * desc.Height;
        }
        nri::TextureUploadDesc up{};
        up.texture = tex->GetNative();
        up.subresources = subs.data();
        up.planes = nri::PlaneBits::COLOR;
        up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
        if (device.UploadData(&up, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
            return nullptr;
        }
        return tex;
    }

    void SetCameraLookAt(PerspectiveCamera& cam, const glm::vec3& eye, const glm::vec3& target, const glm::vec3& up) {
        cam.SetViewMatrix(glm::lookAt(eye, target, up), eye);
    }

    bool RunCPUChecks() {
        bool ok = true;
        const std::filesystem::path shaderDir = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";
        RHI::RHIShaderReflection refl{};
        ok &= CompileDeformShaderDual(shaderDir, "TerrainDeformCS.hlsl", "CSDeformTerrainGrid",
                                      RHI::RHIShaderStage::Compute, "6_0", refl);
        ok &= Check(!refl.ConstantBuffers.empty() && !refl.Resources.empty(),
                    "TerrainDeformCS reflection reports expected CB and SRV/UAV resources");

        // M49-C1.2 CPU Coupling & Persistent Crater Cache Test
        Kite::PluginRuntime::RegistrationRegistry registry;
        Kite::PluginServiceSession session(registry);
        std::string bindErr;
        if (!Check(session.Bind(bindErr), std::string("PluginServiceSession::Bind failed: ") + bindErr)) {
            return false;
        }

        LoadedTestDll<0> terrainRt;
        LoadedTestDll<1> waterRt;
        LoadedTestDll<2> foliageRt;
        ok &= Check(terrainRt.Load(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, "kite.terrain", "TerrainRuntime",
                                   KiteRuntimeHost_SdkFingerprint(), session, registry),
                    "Load KiteTestTerrainRuntimeDll");
        ok &= Check(waterRt.Load(KITE_TEST_WATER_RUNTIME_DLL_PATH, "kite.water", "WaterRuntime",
                                 KiteRuntimeHost_SdkFingerprint(), session, registry),
                    "Load KiteTestWaterRuntimeDll");
        ok &= Check(foliageRt.Load(KITE_TEST_FOLIAGE_RUNTIME_DLL_PATH, "kite.foliage", "FoliageRuntime",
                                   KiteRuntimeHost_SdkFingerprint(), session, registry),
                    "Load KiteTestFoliageRuntimeDll");
        if (!ok) {
            session.Stop();
            return false;
        }

        auto fnPushDeform = terrainRt.Resolve<bool (*)(
            void*, double, double, double, double, double, double,
            float, float, float, float, std::uint32_t, std::uint32_t, bool) noexcept>("kite_terrain_push_deform_stamp");
        auto fnClearDeform = terrainRt.Resolve<bool (*)(void*) noexcept>("kite_terrain_clear_deform_stamps");
        auto fnGetDeformStats = terrainRt.Resolve<bool (*)(
            const void*, std::uint32_t*, std::uint32_t*, std::uint32_t*, std::uint32_t*) noexcept>("kite_terrain_get_deform_stats");
        ok &= Check(fnPushDeform && fnClearDeform && fnGetDeformStats,
                    "Resolve M49-C1.2 Terrain C-ABI deform exports");
        if (!ok) {
            session.Stop();
            return false;
        }

        {
            Kite::PhysicsScene phys{};
            Kite::Scene scene;

            Kite::Entity terrainEnt = scene.CreateEntity("DeformTerrain");
            terrainEnt.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f, 0.25f, 0.0f });
            KiteTerrain::NativeTerrain terrainInit{};
            terrainInit.Width = 65u;
            terrainInit.Depth = 65u;
            terrainInit.ChunkSize = 33u;
            terrainInit.Spacing = 2.0f;
            terrainInit.RenderMode = KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap;
            terrainInit.ClipmapConfig.Enabled = true;
            terrainInit.ClipmapConfig.DeformResolution = 1024u;
            terrainInit.ClipmapConfig.DeformGridMeters = 256.0f;
            terrainInit.EnsureRuntimeStorage(true);
            ok &= Check(scene.DeserializeExtension(terrainEnt, MakePluginSectionName("kite.terrain/Terrain"),
                                                   MakePluginSectionLines(2u, true, false, terrainInit.Write())),
                        "Attach GPUHeightfieldClipmap terrain for deform coupling");

            Kite::Entity lakeEnt = scene.CreateEntity("ShoreLake");
            lakeEnt.AddComponent<Kite::TransformComponent>(glm::vec3{ 64.0f, 0.0f, 64.0f });
            KiteWater::NativeLakeWater lakeInit{};
            lakeInit.ElevationY = 0.0;
            lakeInit.DepthMeters = 8.0f;
            lakeInit.CarveTerrainBasin = false;
            lakeInit.BoundaryPoints = { { -50.0f, -50.0f, 2.0f }, { 50.0f, -50.0f, 2.0f }, { 50.0f, 50.0f, 2.0f }, { -50.0f, 50.0f, 2.0f } };
            ok &= Check(scene.DeserializeExtension(lakeEnt, MakePluginSectionName("kite.water/Lake"),
                                                   MakePluginSectionLines(1u, false, false, lakeInit.Write())),
                        "Attach NativeLakeWater shoreline volume");

            scene.OnRuntimeStart(&phys);

            const std::uint64_t terrainUuid = static_cast<std::uint64_t>(terrainEnt.GetUUID());
            void* terrainComp = KiteRuntimeHost_GetV1()->GetComponent(
                KiteRuntimeHost_GetV1()->User, terrainRt.Owner, { scene.GetInstanceId(), terrainUuid }, "kite.terrain/Terrain");
            ok &= Check(terrainComp != nullptr, "Resolve terrain component handle");

            const auto baseSurf = Kite::WorldQueryRegistry::SampleTerrainSurfaceD(scene.GetInstanceId(), 64.0, 64.0);
            ok &= Check(baseSurf.Valid && std::abs(baseSurf.Height - 0.25f) < 0.05f,
                        "Baseline WorldQuery height at (64, 64) == 0.25m (got " +
                        (baseSurf.Valid ? std::to_string(baseSurf.Height) : std::string("invalid")) + ")");

            // Push explosion crater intersecting shoreline (depth -1.4m < lake 0.0m) + debris VFX + foliage flatten
            const std::uint32_t fullFlags =
                Kite::SDK::TerrainDeformFlagAffectsPhysics |
                Kite::SDK::TerrainDeformFlagPersistDelta |
                Kite::SDK::TerrainDeformFlagFlattenFoliage |
                Kite::SDK::TerrainDeformFlagSpawnDebris;
            ok &= Check(fnPushDeform(terrainComp, 64.0, 0.25, 64.0, 64.0, 0.25, 64.0,
                                     4.5f, -1.4f, 0.35f, 0.9f, 0u, fullFlags, true),
                        "Push explosion crater stamp with flushImmediately");

            // Also push swept vehicle wheel track
            ok &= Check(fnPushDeform(terrainComp, 42.0, 0.25, 44.0, 38.0, 0.25, 42.0,
                                     0.65f, -0.14f, 0.05f, 0.7f, 1u, fullFlags, true),
                        "Push swept WheelTrack stamp");

            std::uint32_t persistCnt = 0u, pendingCnt = 0u, folCnt = 0u, waterCnt = 0u;
            ok &= Check(fnGetDeformStats(terrainComp, &persistCnt, &pendingCnt, &folCnt, &waterCnt),
                        "Read terrain deform coupling stats");
            ok &= Check(persistCnt == 2u && pendingCnt == 0u,
                        "Persistent delta ring recorded 2 entries and flushed cleanly");
            ok &= Check(folCnt >= 2u, "Cross-plugin M45 Foliage bend/flatten coupling emitted");
            ok &= Check(waterCnt >= 1u, "Cross-plugin M48 Water crater splash coupling emitted near shoreline");

            const auto craterSurf = Kite::WorldQueryRegistry::SampleTerrainSurfaceD(scene.GetInstanceId(), 64.0, 64.0);
            ok &= Check(craterSurf.Valid && craterSurf.Height < baseSurf.Height - 1.0f,
                        "WorldQuerySampleTerrainD reflects persistent crater depth (-1.4m)");

            const auto extStamps = scene.ExtractExtensionTerrainDeformStamps();
            const auto extBends = scene.ExtractExtensionFoliageBendStamps();
            const auto extWakes = scene.ExtractExtensionWaterWakeStamps();
            ok &= Check(extStamps.size() >= 2u, "SceneData extracted flushed RenderTerrainDeformStamps");
            ok &= Check(extBends.size() >= 2u, "SceneData extracted coupled FoliageBendStamps");
            ok &= Check(extWakes.size() >= 1u, "SceneData extracted coupled WaterWakeStamps from crater splash");
            ok &= Check(scene.GetVFXSystem().GetTotalActiveParticleCount() > 0u,
                        "M39 SceneVFXSystem emitted active explosion debris burst particles");

            const uint32_t beforeDedupe = scene.GetVFXSystem().GetTotalActiveParticleCount();
            ok &= Check(fnPushDeform(terrainComp, 64.0, 0.25, 64.0, 64.0, 0.25, 64.0,
                                     4.5f, -1.4f, 0.35f, 0.9f, 0u, fullFlags, true),
                        "Re-push identical explosion crater for VFX dedupe verification");
            ok &= Check(scene.GetVFXSystem().GetTotalActiveParticleCount() == beforeDedupe,
                        "Repeating identical crater stamp does not double-spawn explosion VFX");

            // Verify persistent ring eviction cap at 2048 entries
            for (int k = 0; k < 2100; ++k) {
                const double wx = 20.0 + static_cast<double>(k % 100);
                const double wz = 20.0 + static_cast<double>((k / 100) % 100);
                fnPushDeform(terrainComp, wx, 0.25, wz, wx, 0.25, wz, 2.0f, -0.5f, 0.1f, 0.5f,
                             0u, Kite::SDK::TerrainDeformFlagPersistDelta, false);
            }
            fnGetDeformStats(terrainComp, &persistCnt, &pendingCnt, &folCnt, &waterCnt);
            ok &= Check(persistCnt == 2048u, "Persistent delta ring cache strictly bounded at 2048 entries");
            ok &= Check(fnClearDeform(terrainComp), "Clear deform stamps succeeds");

            scene.OnRuntimeStop(&phys);
        }

        // M49-C2.1 + C2.2: CollisionDeformThreshold gating, MaxPhysicsPatchesPerStep budget,
        // async enkiTS Jolt HeightFieldShape::Clone()+SetHeights() stress test (64 craters + 16 vehicles)
        {
            auto fnPumpPhysics = terrainRt.Resolve<bool (*)(void*, std::uint32_t, bool) noexcept>("kite_terrain_pump_physics_deform");
            auto fnGetPhysStats = terrainRt.Resolve<bool (*)(
                const void*, std::uint64_t*, std::uint64_t*, std::uint64_t*, std::uint32_t*, std::uint32_t*) noexcept>(
                "kite_terrain_get_physics_deform_stats");
            ok &= Check(fnPumpPhysics && fnGetPhysStats, "Resolve M49-C2 physics deform C-ABI exports");

            Kite::PhysicsScene phys{};
            Kite::Scene scene;
            Kite::Entity terrainEnt = scene.CreateEntity("DeformPhysicsTerrain");
            terrainEnt.AddComponent<Kite::TransformComponent>(glm::vec3{ 0.0f, 2.0f, 0.0f });
            KiteTerrain::NativeTerrain terrainInit{};
            terrainInit.Width = 129u;
            terrainInit.Depth = 129u;
            terrainInit.ChunkSize = 33u; // 4x4 = 16 Jolt HeightFieldShape chunks covering 256m x 256m
            terrainInit.Spacing = 2.0f;
            terrainInit.MinHeight = -24.0f;
            terrainInit.MaxHeight = 60.0f;
            terrainInit.RenderMode = KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap;
            terrainInit.ClipmapConfig.Enabled = true;
            terrainInit.ClipmapConfig.DeformResolution = 1024u;
            terrainInit.ClipmapConfig.DeformGridMeters = 256.0f;
            terrainInit.ClipmapConfig.CollisionDeformThreshold = 0.25f;
            terrainInit.ClipmapConfig.MaxPhysicsPatchesPerStep = 4u;
            terrainInit.EnsureRuntimeStorage(true);
            ok &= Check(scene.DeserializeExtension(terrainEnt, MakePluginSectionName("kite.terrain/Terrain"),
                                                   MakePluginSectionLines(2u, true, false, terrainInit.Write())),
                        "Attach 16-chunk M49-C2 deformable terrain");
            scene.OnRuntimeStart(&phys);
            const std::uint64_t terrainUuid = static_cast<std::uint64_t>(terrainEnt.GetUUID());
            void* terrainComp = KiteRuntimeHost_GetV1()->GetComponent(
                KiteRuntimeHost_GetV1()->User, terrainRt.Owner, { scene.GetInstanceId(), terrainUuid }, "kite.terrain/Terrain");
            ok &= Check(terrainComp != nullptr, "Resolve M49-C2 terrain component handle");
            scene.OnUpdateRuntime(0.016f, &phys);

            Kite::RayCastHit baseRay{};
            ok &= Check(phys.CastRay({ 128.0f, 25.0f, 128.0f }, { 0.0f, -1.0f, 0.0f }, 50.0f, baseRay) &&
                        std::abs(baseRay.Position.y - 2.0f) < 0.08f,
                        "Baseline Jolt raycast hits 16-chunk terrain at y=2.0m");

            // 16 vehicles x 4 wheels = 64 swept shallow wheel tracks (< 0.25m threshold -> 0 physics rebuilds)
            const std::uint32_t vehFlags =
                Kite::SDK::TerrainDeformFlagAffectsPhysics |
                Kite::SDK::TerrainDeformFlagPersistDelta;
            for (int v = 0; v < 16; ++v) {
                const double baseX = 24.0 + static_cast<double>(v % 4) * 52.0;
                const double baseZ = 24.0 + static_cast<double>(v / 4) * 52.0;
                for (int w = 0; w < 4; ++w) {
                    const double wx = baseX + (w % 2) * 1.8;
                    const double wz = baseZ + (w / 2) * 2.6;
                    fnPushDeform(terrainComp, wx, 2.0, wz + 2.0, wx, 2.0, wz,
                                 0.55f, -0.14f, 0.04f, 0.65f, 1u, vehFlags, false);
                }
            }
            scene.OnUpdateRuntime(0.016f, &phys);

            std::uint64_t qCnt = 0u, dCnt = 0u, skipCnt = 0u;
            std::uint32_t pendQ = 0u, inFlight = 0u;
            ok &= Check(fnGetPhysStats(terrainComp, &qCnt, &dCnt, &skipCnt, &pendQ, &inFlight),
                        "Read M49-C2 threshold gate stats");
            ok &= Check(skipCnt >= 64ull && qCnt == 0ull && dCnt == 0ull &&
                        phys.GetAsyncHeightFieldPatchesQueuedCount() == 0ull,
                        "16-vehicle shallow wheel tracks below 0.25m trigger 0 Jolt heightfield rebuilds");

            // 64 deep explosion craters across all 16 chunks (> 0.25m threshold -> queued + budgeted <= 4/step)
            const std::uint32_t craterFlags =
                Kite::SDK::TerrainDeformFlagAffectsPhysics |
                Kite::SDK::TerrainDeformFlagPersistDelta |
                Kite::SDK::TerrainDeformFlagFlattenFoliage |
                Kite::SDK::TerrainDeformFlagSpawnDebris;
            std::vector<glm::vec2> craterCenters;
            craterCenters.reserve(64u);
            for (int iz = 0; iz < 8; ++iz) {
                for (int ix = 0; ix < 8; ++ix) {
                    const float cx = 22.0f + static_cast<float>(ix) * 30.0f;
                    const float cz = 22.0f + static_cast<float>(iz) * 30.0f;
                    craterCenters.push_back({ cx, cz });
                    fnPushDeform(terrainComp, cx, 2.0, cz, cx, 2.0, cz,
                                 4.2f, -1.6f, 0.30f, 0.9f, 0u, craterFlags, false);
                }
            }

            // Step 1 frame -> respects MaxPhysicsPatchesPerStep = 4 budget
            scene.OnUpdateRuntime(0.016f, &phys);
            ok &= Check(fnGetPhysStats(terrainComp, &qCnt, &dCnt, &skipCnt, &pendQ, &inFlight),
                        "Read M49-C2 budget stats after 1 step");
            ok &= Check(qCnt > 4ull && dCnt <= 4ull && pendQ > 0u,
                        "64-crater burst respects MaxPhysicsPatchesPerStep=4 per-step budget");

            // Drop 16 dynamic physics spheres into sampled craters while remaining patches drain asynchronously
            std::vector<Kite::PhysicsBodyHandle> dropBodies;
            for (size_t i = 0; i < 16u; ++i) {
                const auto& c = craterCenters[i * 4u];
                Kite::BodyDesc bd{};
                bd.Shape.Kind = Kite::PhysicsShapeKind::Sphere;
                bd.Shape.Radius = 0.35f;
                bd.Position = { c.x, 3.2f, c.y };
                bd.IsDynamic = true;
                bd.AllowSleeping = false;
                const auto bh = phys.CreateBody(bd);
                if (!bh.IsInvalid()) dropBodies.push_back(bh);
            }
            ok &= Check(dropBodies.size() == 16u, "Spawned 16 dynamic physics probe spheres over crater grid");

            for (int step = 0; step < 60; ++step) {
                scene.OnUpdateRuntime(1.0f / 60.0f, &phys);
                phys.Step(Kite::Timestep(1.0f / 60.0f));
            }
            ok &= Check(fnPumpPhysics(terrainComp, 0u, true), "Wait-drain async heightfield patch queue");
            ok &= Check(fnGetPhysStats(terrainComp, &qCnt, &dCnt, &skipCnt, &pendQ, &inFlight) &&
                        pendQ == 0u && inFlight == 0u && dCnt == qCnt &&
                        phys.GetAsyncHeightFieldPatchesQueuedCount() == dCnt &&
                        phys.GetAsyncHeightFieldPatchesAppliedCount() == dCnt,
                        "All async enkiTS Jolt HeightFieldShape::Clone()+SetHeights() patches completed and swapped");

            // Extra physics steps so spheres settle onto newly lowered Jolt crater bowls
            for (int step = 0; step < 30; ++step) {
                scene.OnUpdateRuntime(1.0f / 60.0f, &phys);
                phys.Step(Kite::Timestep(1.0f / 60.0f));
            }

            Kite::PhysicsQueryFilter staticTerrainFilter{};
            staticTerrainFilter.MotionTypeMask = Kite::PhysicsMotionTypeMask::Static;
            Kite::RayCastHit craterRay{};
            Kite::RayCastHit sphereRay{};
            bool rayOk = true;
            for (size_t i : { size_t(0u), size_t(21u), size_t(43u), size_t(63u) }) {
                const auto& c = craterCenters[i];
                const bool hitR = phys.CastRay({ c.x, 25.0f, c.y }, { 0.0f, -1.0f, 0.0f }, 50.0f, craterRay, staticTerrainFilter);
                const bool hitS = phys.SphereCast({ c.x, 25.0f, c.y }, 0.30f, { 0.0f, -1.0f, 0.0f }, 50.0f, sphereRay, staticTerrainFilter);
                rayOk &= (hitR && craterRay.Position.y < 1.15f && hitS && sphereRay.Position.y < 1.25f);
            }
            ok &= Check(rayOk, "Jolt CastRay & SphereCast hit carved crater bowls (< 1.15m across chunks)");

            bool allSettledInside = !dropBodies.empty();
            float minSphereY = 999.f;
            float maxSphereY = -999.f;
            for (const auto& bh : dropBodies) {
                const glm::vec3 pos = phys.GetBodyPosition(bh);
                minSphereY = std::min(minSphereY, pos.y);
                maxSphereY = std::max(maxSphereY, pos.y);
                if (!(pos.y < 1.25f && pos.y > 0.40f)) {
                    allSettledInside = false;
                }
            }
            std::cout << "[INFO] M49-C2 Physics Deform: skippedRuts=" << skipCnt << ", patches=" << dCnt
                      << ", queuedAsync=" << phys.GetAsyncHeightFieldPatchesQueuedCount()
                      << ", appliedAsync=" << phys.GetAsyncHeightFieldPatchesAppliedCount()
                      << ", sphereY=[" << minSphereY << ", " << maxSphereY << "]\n";
            ok &= Check(allSettledInside, "All 16 dynamic Jolt rigid bodies settled cleanly inside carved crater bowls");
            ok &= Check(phys.GetTempAllocatorStats().MallocFallbackCount == 0ull,
                        "Main physics TempAllocator saw zero worker contention or fallback allocations");

            // Queue one more crater burst & teardown immediately to prove async worker Shutdown safety
            fnPushDeform(terrainComp, 96.0, 2.0, 96.0, 96.0, 2.0, 96.0, 4.5f, -1.6f, 0.3f, 0.9f, 0u, craterFlags, false);
            scene.OnUpdateRuntime(0.016f, &phys);
            scene.OnRuntimeStop(&phys);
        }
        session.Stop();
        terrainRt.Unload();
        waterRt.Unload();
        foliageRt.Unload();
        return ok;
    }

    struct BackendGPUResult {
        bool Executed = false;
        bool Passed = true;
        std::vector<uint32_t> DeformedPixels;
    };

    BackendGPUResult RunBackendGPU(RHI::RHIType backend) {
        BackendGPUResult res{};
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";

        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping.\n";
            return res;
        }
        struct DeviceGuard {
            ~DeviceGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) RHI::RHIShaderCompiler::Get().Shutdown();
            }
        } devGuard;

        res.Executed = true;
        const uint64_t valStart = RHI::GetRHIValidationErrorCount();

        RHISceneRenderer renderer;
        if (!Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) {
            res.Passed = false;
            return res;
        }
        struct RendererGuard {
            RHI::RHIDevice* Dev = nullptr;
            RHISceneRenderer* Ren = nullptr;
            ~RendererGuard() {
                if (Dev) Dev->WaitIdle();
                if (Ren) Ren->Shutdown();
            }
        } renGuard{ &device, &renderer };

        constexpr uint32_t kW = 512u;
        constexpr uint32_t kH = 320u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M49DeformCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) &&
                   dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M49DeformDep")),
                   std::string(tag) + ": Render targets failed")) {
            res.Passed = false;
            return res;
        }

        // Build clean 128x128 heightmap, splat, and 16x16x8 PBR arrays
        constexpr uint32_t kGrid = 128u;
        std::vector<uint16_t> heights(kGrid * kGrid, static_cast<uint16_t>((2.0f - (-6.0f)) / 30.0f * 65535.0f));
        const void* hmPtr = heights.data();
        const uint32_t hmPitch = kGrid * 2u;
        auto hmDesc = MakeTex2DDesc(kGrid, kGrid, RHI::RHITextureFormat::R16_UNORM, "M49DefHM");
        auto hmTex = CreateAndUploadTex(device, hmDesc, &hmPtr, &hmPitch, 1u);

        std::vector<uint8_t> sp0(kGrid * kGrid * 4u, 0u);
        for (size_t i = 0u; i < kGrid * kGrid; ++i) sp0[i * 4u] = 255u;
        const void* spPtr = sp0.data();
        const uint32_t spPitch = kGrid * 4u;
        auto spDesc = MakeTex2DDesc(kGrid, kGrid, RHI::RHITextureFormat::RGBA8_UNORM, "M49DefSp0");
        auto sp0Tex = CreateAndUploadTex(device, spDesc, &spPtr, &spPitch, 1u);

        constexpr uint32_t kL = 8u;
        constexpr uint32_t kMatDim = 16u;
        std::vector<uint8_t> albSlice(kMatDim * kMatDim * 4u), nrmSlice(kMatDim * kMatDim * 4u), ormSlice(kMatDim * kMatDim * 4u);
        for (uint32_t i = 0u; i < kMatDim * kMatDim; ++i) {
            albSlice[i * 4u + 0u] = 110u; albSlice[i * 4u + 1u] = 165u; albSlice[i * 4u + 2u] = 92u; albSlice[i * 4u + 3u] = 255u;
            nrmSlice[i * 4u + 0u] = 128u; nrmSlice[i * 4u + 1u] = 128u; nrmSlice[i * 4u + 2u] = 255u; nrmSlice[i * 4u + 3u] = 255u;
            ormSlice[i * 4u + 0u] = 240u; ormSlice[i * 4u + 1u] = 200u; ormSlice[i * 4u + 2u] = 0u; ormSlice[i * 4u + 3u] = 255u;
        }
        std::array<const void*, kL> albP{}, nrmP{}, ormP{};
        std::array<uint32_t, kL> pitches{};
        for (uint32_t l = 0u; l < kL; ++l) {
            albP[l] = albSlice.data(); nrmP[l] = nrmSlice.data(); ormP[l] = ormSlice.data(); pitches[l] = kMatDim * 4u;
        }
        auto arrDesc = RHI::RHITextureDesc::Texture2DArray(kMatDim, kMatDim, kL, 1u, RHI::RHITextureFormat::RGBA8_UNORM, "M49DefArr");
        arrDesc.Usage = RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopyDest;
        auto albArr = CreateAndUploadTex(device, arrDesc, albP.data(), pitches.data(), kL);
        auto nrmArr = CreateAndUploadTex(device, arrDesc, nrmP.data(), pitches.data(), kL);
        auto ormArr = CreateAndUploadTex(device, arrDesc, ormP.data(), pitches.data(), kL);

        if (!Check(hmTex && sp0Tex && albArr && nrmArr && ormArr, std::string(tag) + ": texture upload failed")) {
            res.Passed = false;
            return res;
        }

        auto buildWorld = [&](bool withDeform) {
            RenderWorld w;
            w.HasViewOrigin = true;
            w.ViewOriginD = { 0.0, 0.0, 0.0 };
            w.SceneTime = 1.0f;
            w.PrevSceneTime = 1.0f;
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.45f, 0.78f, 0.43f));
            sun.Color = { 1.0f, 0.96f, 0.90f };
            sun.Intensity = 3.2f;
            sun.AmbientIntensity = 0.45f;
            sun.CastsShadows = true;
            w.DirectionalLight = sun;

            RenderTerrainClipmap tc{};
            tc.OwnerId = 49u;
            tc.ClipmapId = 1u;
            tc.Flags = RenderTerrainClipmapFlagVisible | RenderTerrainClipmapFlagCastsShadows | RenderTerrainClipmapFlagEnableAsyncDeform;
            tc.ClipmapRings = 6u;
            tc.Position = { 0.0f, 0.0f, 0.0f };
            tc.BoundsMin = { 0.0f, -6.0f, 0.0f };
            tc.BoundsMax = { 256.0f, 24.0f, 256.0f };
            tc.SpacingMeters = 2.0f;
            tc.BaseCellMeters = 0.5f;
            tc.ClipmapRadiusMeters = 4096.0f;
            tc.MinHeightMeters = -6.0f;
            tc.MaxHeightMeters = 24.0f;
            tc.AtlasTexWidth = kGrid;
            tc.AtlasTexHeight = kGrid;
            tc.DeformResolution = 1024u;
            tc.DeformGridMeters = 128.0f;
            tc.LayerCount = kL;
            tc.HeightmapAtlasTex = hmTex;
            tc.Splat0AtlasTex = sp0Tex;
            tc.AlbedoArrayTex = albArr;
            tc.NormalArrayTex = nrmArr;
            tc.ORMArrayTex = ormArr;
            w.TerrainClipmaps.push_back(std::move(tc));

            if (withDeform) {
                RenderTerrainDeformStamp crater{};
                crater.OwnerId = 49u;
                crater.StampId = 1001u;
                crater.Position = { 128.0f, 2.0f, 128.0f };
                crater.PrevPosition = crater.Position;
                crater.RadiusMeters = 7.0f;
                crater.DepthDeltaMeters = -1.6f;
                crater.RimHeightMeters = 0.45f;
                crater.ScorchOrMudFactor = 0.95f;
                crater.Kind = RenderTerrainDeformKind::Crater;
                crater.Flags = RenderTerrainDeformFlagPersistDelta;
                w.TerrainDeformStamps.push_back(crater);

                RenderTerrainDeformStamp track{};
                track.OwnerId = 49u;
                track.StampId = 1002u;
                track.PrevPosition = { 114.0f, 2.0f, 118.0f };
                track.Position = { 142.0f, 2.0f, 134.0f };
                track.RadiusMeters = 1.2f;
                track.DepthDeltaMeters = -0.25f;
                track.RimHeightMeters = 0.09f;
                track.ScorchOrMudFactor = 0.85f;
                track.Kind = RenderTerrainDeformKind::WheelTrack;
                track.Flags = RenderTerrainDeformFlagPersistDelta;
                w.TerrainDeformStamps.push_back(track);
            }
            return w;
        };

        auto renderAndRead = [&](const RenderWorld& w,
                                 const PerspectiveCamera& cam,
                                 const SceneRenderSettings& s,
                                 bool resetHist,
                                 std::vector<uint32_t>& outPx,
                                 RenderFrameDiagnostics& outDiag) {
            renderer.RenderWorldView(w, cam, &col, &dep, s, nullptr, {}, resetHist);
            device.WaitIdle();
            if (!renderer.WasLastRenderSuccessful()) {
                std::cerr << "[FAIL] " << tag << " RenderWorldView failed\n";
                return false;
            }
            outDiag = renderer.GetDiagnostics().GetFrame();
            return ReadbackRGBA8Texture(device, col, outPx);
        };

        auto settings = Kite::TestSupport::MakeMinimalRenderSettings();
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        settings.EnableVirtualShadowMaps = true;
        settings.EnableAsyncCompute = true;

        PerspectiveCamera cam(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.25f, 2000.0f);
        SetCameraLookAt(cam, { 128.0f, 26.0f, 98.0f }, { 128.0f, 2.0f, 128.0f }, { 0.0f, 1.0f, 0.0f });

        std::vector<uint32_t> pxFlat, pxDeformF1, pxDeformF6, pxScrolledBack;
        RenderFrameDiagnostics dFlat{}, dDef{};
        res.Passed &= Check(renderAndRead(buildWorld(false), cam, settings, true, pxFlat, dFlat),
                            std::string(tag) + ": Flat clipmap render failed");
        res.Passed &= Check(ContainsPass(dFlat, "TerrainDeformation"),
                            std::string(tag) + ": Missing TerrainDeformation pass in frame graph");

        const auto memDuring = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::TerrainDeformGrid);
        res.Passed &= Check(memDuring.CurrentBytes >= 4ull * 1024ull * 1024ull,
                            std::string(tag) + ": Expected active TerrainDeformGrid VRAM telemetry >= 4 MiB");

        const RenderWorld wDef = buildWorld(true);
        res.Passed &= Check(renderAndRead(wDef, cam, settings, true, pxDeformF1, dDef),
                            std::string(tag) + ": Deformed clipmap F1 failed");
        res.Passed &= Check(renderAndRead(wDef, cam, settings, false, res.DeformedPixels, dDef),
                            std::string(tag) + ": Deformed clipmap F2 failed");
        for (int f = 0; f < 4; ++f) {
            res.Passed &= Check(renderAndRead(wDef, cam, settings, false, pxDeformF6, dDef),
                                std::string(tag) + ": Stationary multi-frame deform failed");
        }

        const double psnrFlatVsDeform = ComputePSNRRGBA8(pxFlat, res.DeformedPixels);
        const double psnrIdempotent = ComputePSNRRGBA8(res.DeformedPixels, pxDeformF6);
        res.Passed &= Check(psnrFlatVsDeform < 42.0,
                            std::string(tag) + ": Deformed crater + track visually indistinguishable from flat (PSNR=" + std::to_string(psnrFlatVsDeform) + ")");
        res.Passed &= Check(psnrIdempotent >= 60.0,
                            std::string(tag) + ": Stationary craters double-carved across frames (PSNR F2 vs F6=" + std::to_string(psnrIdempotent) + ")");

        // Toroidal scroll excursion & return: move camera +48m then back to start
        PerspectiveCamera camMoved = cam;
        SetCameraLookAt(camMoved, { 176.0f, 26.0f, 146.0f }, { 176.0f, 2.0f, 176.0f }, { 0.0f, 1.0f, 0.0f });
        res.Passed &= Check(renderAndRead(wDef, camMoved, settings, false, pxScrolledBack, dDef),
                            std::string(tag) + ": Toroidal scroll away failed");
        res.Passed &= Check(renderAndRead(wDef, cam, settings, false, pxScrolledBack, dDef),
                            std::string(tag) + ": Toroidal scroll return failed");
        const double psnrScrollReturn = ComputePSNRRGBA8(res.DeformedPixels, pxScrolledBack);
        res.Passed &= Check(psnrScrollReturn >= 45.0,
                            std::string(tag) + ": Rolling DeformGrid scroll lost crater precision (PSNR=" + std::to_string(psnrScrollReturn) + ")");

        // M49-C2.2 GPU stress frame: 64 craters + 16 vehicles (64 wheels = 128 stamps) on D3D12 & Vulkan
        {
            RenderWorld wStress = buildWorld(true);
            for (int iz = 0; iz < 8; ++iz) {
                for (int ix = 0; ix < 8; ++ix) {
                    RenderTerrainDeformStamp cr{};
                    cr.OwnerId = 49u;
                    cr.StampId = 2000u + static_cast<uint64_t>(iz * 8 + ix);
                    cr.Position = { 20.0f + ix * 30.0f, 2.0f, 20.0f + iz * 30.0f };
                    cr.PrevPosition = cr.Position;
                    cr.RadiusMeters = 4.0f;
                    cr.DepthDeltaMeters = -1.4f;
                    cr.RimHeightMeters = 0.25f;
                    cr.ScorchOrMudFactor = 0.9f;
                    cr.Kind = RenderTerrainDeformKind::Crater;
                    cr.Flags = RenderTerrainDeformFlagPersistDelta;
                    wStress.TerrainDeformStamps.push_back(cr);
                }
            }
            for (int v = 0; v < 16; ++v) {
                for (int w = 0; w < 4; ++w) {
                    RenderTerrainDeformStamp wt{};
                    wt.OwnerId = 49u;
                    wt.StampId = 3000u + static_cast<uint64_t>(v * 4 + w);
                    const float vx = 24.0f + (v % 4) * 52.0f + (w % 2) * 1.8f;
                    const float vz = 24.0f + (v / 4) * 52.0f + (w / 2) * 2.4f;
                    wt.PrevPosition = { vx, 2.0f, vz };
                    wt.Position = { vx + 2.5f, 2.0f, vz + 2.5f };
                    wt.RadiusMeters = 0.6f;
                    wt.DepthDeltaMeters = -0.14f;
                    wt.RimHeightMeters = 0.04f;
                    wt.ScorchOrMudFactor = 0.7f;
                    wt.Kind = RenderTerrainDeformKind::WheelTrack;
                    wt.Flags = RenderTerrainDeformFlagPersistDelta;
                    wStress.TerrainDeformStamps.push_back(wt);
                }
            }
            std::vector<uint32_t> pxStress;
            RenderFrameDiagnostics dStress{};
            res.Passed &= Check(renderAndRead(wStress, cam, settings, false, pxStress, dStress),
                                std::string(tag) + ": 64-crater + 16-vehicle stress frame render failed");
        }

        col.Shutdown();
        dep.Shutdown();
        device.WaitIdle();
        renderer.Shutdown();

        const auto memAfter = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::TerrainDeformGrid);
        res.Passed &= Check(memAfter.CurrentBytes == 0ull,
                            std::string(tag) + ": TerrainDeformGrid telemetry leaked after shutdown");

        const uint64_t valEnd = RHI::GetRHIValidationErrorCount();
        res.Passed &= Check(valEnd == valStart, std::string(tag) + ": Validation errors observed during deform GPU test");

        std::cout << "[INFO] " << tag << " Deform PSNR(Flat vs Def)=" << psnrFlatVsDeform
                  << " dB, Idempotent(F2 vs F6)=" << psnrIdempotent
                  << " dB, ScrollReturn=" << psnrScrollReturn << " dB, asyncBatches="
                  << renderer.GetLastAsyncComputeBatchCount() << "\n";
        return res;
    }

    bool RunGPUChecks() {
        const auto d3d = RunBackendGPU(RHI::RHIType::Direct3D12);
        const auto vk = RunBackendGPU(RHI::RHIType::Vulkan);
        bool ok = d3d.Passed && vk.Passed && Check(d3d.Executed, "Direct3D12 deform GPU check did not execute");
        if (d3d.Executed && vk.Executed && !d3d.DeformedPixels.empty() && !vk.DeformedPixels.empty()) {
            const double parity = ComputePSNRRGBA8(d3d.DeformedPixels, vk.DeformedPixels);
            std::cout << "[INFO] D3D12 <-> Vulkan M49 Deform PSNR = " << parity << " dB\n";
            ok &= Check(parity >= 45.0, "D3D12 <-> Vulkan M49 Deform visual parity < 45 dB");
        }
        return ok;
    }
} // namespace

int main(int argc, char** argv) {
    bool runCPU = true;
    bool runGPU = true;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--cpu-only") runGPU = false;
        else if (arg == "--gpu-only" || arg == "--gpu") runCPU = false;
    }

    Kite::RegisterCoreEngineSubsystems();
    std::string initErr;
    bool ok = Check(Kite::EngineSubsystemRegistry::Get().InitAll(&initErr), "EngineSubsystemRegistry::InitAll: " + initErr);
    if (ok) {
        if (runCPU) ok &= RunCPUChecks();
        if (runGPU) ok &= RunGPUChecks();
    }
    Kite::EngineSubsystemRegistry::Get().ShutdownAll();
    return ok ? 0 : 1;
}
