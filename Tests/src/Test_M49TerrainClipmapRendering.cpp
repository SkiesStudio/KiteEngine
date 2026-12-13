#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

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
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainHeightfieldAtlas.hpp>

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

namespace Kite::TestM49AsyncWorker {
    bool RunGPUChecks();
}

namespace {
    using namespace Kite;

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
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

    bool LoadShaderText(const std::filesystem::path& path, std::string& outSource) {
        std::ifstream f(path, std::ios::in | std::ios::binary);
        if (!f.is_open()) return false;
        std::ostringstream ss;
        ss << f.rdbuf();
        outSource = ss.str();
        return !outSource.empty();
    }

    uint32_t ComputeRootSigDwords(const RHI::RHIShaderReflection& merged,
                                  uint32_t rootConstantCount32Bit = 0u,
                                  uint32_t rootCBVsCount = 1u) {
        const auto layout = merged.BuildPipelineLayoutDesc(0u);
        uint32_t dwords = 0u;
        dwords += rootCBVsCount * 2u; // b0.. root CBVs = 2 DWORDs each
        dwords += rootConstantCount32Bit;
        for (const auto& set : layout.DescriptorSets) {
            if (set.RegisterSpace == 0u) continue;
            bool hasRes = false;
            bool hasSmp = false;
            for (const auto& r : set.Ranges) {
                if (r.descriptorType == nri::DescriptorType::SAMPLER) hasSmp = true;
                else hasRes = true;
            }
            if (hasRes) ++dwords;
            if (hasSmp) ++dwords;
        }
        return dwords;
    }

    bool CompileDualAndReflect(const std::filesystem::path& shaderDir,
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
            ok &= Check(res.Success && res.Bytecode.IsValid(),
                        std::string(filename) + ":" + entryPoint + " (" +
                            (fmt == RHI::RHIShaderFormat::DXIL ? "DXIL" : "SPIRV") + "): " + res.ErrorMessage);
            if (fmt == RHI::RHIShaderFormat::DXIL && res.Success) {
                outDxilRefl = res.Reflection;
            }
        }
        return ok;
    }

    struct LoadedTerrainDll {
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

        ~LoadedTerrainDll() { Unload(); }
    };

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
        rbDesc.DebugName = "M49ClipmapReadback";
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
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        srcBytes + static_cast<size_t>(y) * rowPitch,
                        static_cast<size_t>(w) * 4u);
        }
        rb.Unmap();
        return true;
    }

    double ComputePSNRRGBA8(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double mseSum = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            for (int ch = 0; ch < 3; ++ch) {
                const double va = static_cast<double>((a[i] >> (ch * 8)) & 0xFFu);
                const double vb = static_cast<double>((b[i] >> (ch * 8)) & 0xFFu);
                const double d = va - vb;
                mseSum += d * d;
            }
        }
        const double mse = mseSum / (static_cast<double>(a.size()) * 3.0);
        if (mse <= 1e-12) return 100.0;
        return 10.0 * std::log10((255.0 * 255.0) / mse);
    }

    glm::vec3 MeanRectRGB(const std::vector<uint32_t>& px, uint32_t w, uint32_t h,
                          uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
        if (px.size() < static_cast<size_t>(w) * h) return glm::vec3(0.0f);
        glm::vec3 sum(0.0f);
        uint32_t cnt = 0u;
        x1 = (std::min)(x1, w);
        y1 = (std::min)(y1, h);
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x < x1; ++x) {
                const uint32_t c = px[static_cast<size_t>(y) * w + x];
                sum.r += static_cast<float>((c >> 0u) & 0xFFu) / 255.0f;
                sum.g += static_cast<float>((c >> 8u) & 0xFFu) / 255.0f;
                sum.b += static_cast<float>((c >> 16u) & 0xFFu) / 255.0f;
                ++cnt;
            }
        }
        return (cnt > 0u) ? (sum / static_cast<float>(cnt)) : glm::vec3(0.0f);
    }

    float MeanRectLum(const std::vector<uint32_t>& px, uint32_t w, uint32_t h,
                      uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
        const glm::vec3 c = MeanRectRGB(px, w, h, x0, y0, x1, y1);
        return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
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
        desc.DebugName = name ? name : "M49Tex2D";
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
        device.GetResources().DefineViewAccess(tex->GetSRV(), nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE);
        return tex;
    }

    void SetCameraLookAt(PerspectiveCamera& cam, const glm::vec3& eye, const glm::vec3& target, const glm::vec3& up) {
        cam.SetViewMatrix(glm::lookAt(eye, target, up), eye);
    }

    bool RunCPUChecks() {
        bool ok = true;
        const std::filesystem::path shaderDir = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";

        // 1. Dual DXIL SM6.0 + Vulkan 1.3 SPIR-V compile + <= 64 DWORD root signature audit
        RHI::RHIShaderCompiler::Get().Init();
        RHI::RHIShaderReflection vsRefl{}, psVisRefl{}, psFwdRefl{}, csMatRefl{}, csVsmRefl{}, csRtRefl{};
        ok &= CompileDualAndReflect(shaderDir, "TerrainHeightfieldVis.hlsl", "VSMain", RHI::RHIShaderStage::Vertex, "6_0", vsRefl);
        ok &= CompileDualAndReflect(shaderDir, "TerrainHeightfieldVis.hlsl", "PSMainVis", RHI::RHIShaderStage::Fragment, "6_0", psVisRefl);
        ok &= CompileDualAndReflect(shaderDir, "TerrainHeightfieldVis.hlsl", "PSMainForward", RHI::RHIShaderStage::Fragment, "6_0", psFwdRefl);
        ok &= CompileDualAndReflect(shaderDir, "TerrainHeightfieldVis.hlsl", "CSTerrainMaterialEval", RHI::RHIShaderStage::Compute, "6_0", csMatRefl);
        ok &= CompileDualAndReflect(shaderDir, "TerrainShadowDepth.hlsl", "CSRenderTerrainVSMShadows", RHI::RHIShaderStage::Compute, "6_0", csVsmRefl);
        ok &= CompileDualAndReflect(shaderDir, "TerrainShadowDepth.hlsl", "CSBuildTerrainRTProxy", RHI::RHIShaderStage::Compute, "6_0", csRtRefl);

        if (ok) {
            const uint32_t visDwords = ComputeRootSigDwords(RHI::RHIShaderReflection::Merge({ vsRefl, psVisRefl }), 8u, 1u);
            const uint32_t fwdDwords = ComputeRootSigDwords(RHI::RHIShaderReflection::Merge({ vsRefl, psFwdRefl }), 8u, 1u);
            const uint32_t matDwords = ComputeRootSigDwords(csMatRefl, 0u, 1u);
            const uint32_t vsmDwords = ComputeRootSigDwords(csVsmRefl, 0u, 1u);
            const uint32_t rtDwords  = ComputeRootSigDwords(csRtRefl, 0u, 1u);
            ok &= Check(visDwords <= 64u && fwdDwords <= 64u && matDwords <= 64u && vsmDwords <= 64u && rtDwords <= 64u,
                        "All M49 clipmap/shadow/RT root signatures must stay <= 64 DWORDs");
            std::cout << "[INFO] RootSig DWORDs: Vis=" << visDwords << " Fwd=" << fwdDwords
                      << " MatCS=" << matDwords << " VSM=" << vsmDwords << " RTProxy=" << rtDwords << "\n";
        }
        RHI::RHIShaderCompiler::Get().Shutdown();

        // 2. Terrain Plugin 6-layer Splat0/Splat1/Hole/ORM/Normal array sync + Scene Extraction
        Kite::RegisterCoreEngineSubsystems();
        std::string initErr;
        ok &= Check(Kite::EngineSubsystemRegistry::Get().InitAll(&initErr), "EngineSubsystemRegistry::InitAll: " + initErr);
        if (ok) {
            Kite::PluginRuntime::RegistrationRegistry reg;
            Kite::PluginServiceSession session(reg);
            std::string bindErr;
            ok &= Check(session.Bind(bindErr), "PluginServiceSession::Bind: " + bindErr);

            LoadedTerrainDll terrainDll;
            ok &= Check(terrainDll.Load(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, KiteRuntimeHost_SdkFingerprint(), session, reg),
                        "Load KiteTestTerrainRuntimeDll");

            auto fnSetMode = terrainDll.Resolve<bool (*)(void*, std::uint32_t) noexcept>("kite_terrain_set_render_mode");
            auto fnSetHole = terrainDll.Resolve<bool (*)(void*, std::uint32_t, std::uint32_t, bool) noexcept>("kite_terrain_set_hole");
            auto fnSetSplat = terrainDll.Resolve<bool (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint8_t) noexcept>("kite_terrain_set_splat_weight");
            auto fnSetLayer = terrainDll.Resolve<bool (*)(void*, std::uint32_t, const char*, const char*, float, float, float) noexcept>("kite_terrain_set_layer_info");
            auto fnSyncNow = terrainDll.Resolve<bool (*)(void*, double, double, double) noexcept>("kite_terrain_sync_clipmap_now");
            auto fnGetStats = terrainDll.Resolve<bool (*)(const void*, KiteTerrain::TerrainHeightfieldAtlasStats*) noexcept>("kite_terrain_get_clipmap_atlas_stats");
            ok &= Check(fnSetMode && fnSetHole && fnSetSplat && fnSetLayer && fnSyncNow && fnGetStats,
                        "Resolve TerrainRuntime clipmap/hole/splat exports");

            if (ok) {
                Kite::PhysicsScene phys{};
                Kite::Scene scene;
                Kite::Entity clipEnt = scene.CreateEntity("M49SplatClipmap");
                clipEnt.AddComponent<Kite::TransformComponent>(glm::vec3{0.0f});

                KiteTerrain::NativeTerrain init{};
                init.Width = 65u;
                init.Depth = 65u;
                init.ChunkSize = 33u;
                init.Spacing = 2.0f;
                init.RenderMode = KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap;
                init.ClipmapConfig.Enabled = true;
                init.ClipmapConfig.AtlasTileSize = 65u;
                init.ClipmapConfig.AtlasTilesPerSide = 1u;
                init.EnsureRuntimeStorage(true);

                ok &= Check(scene.DeserializeExtension(clipEnt, MakePluginSectionName("kite.terrain/Terrain"),
                                                       MakePluginSectionLines(2u, true, false, init.Write())),
                            "Attach M49SplatClipmap entity");

                const std::uint64_t owner = terrainDll.Plugin.GetHostApi()->owner_id;
                const std::uint64_t uuid = static_cast<std::uint64_t>(clipEnt.GetUUID());
                void* comp = KiteRuntimeHost_GetV1()->GetComponent(
                    KiteRuntimeHost_GetV1()->User, owner, {scene.GetInstanceId(), uuid}, "kite.terrain/Terrain");
                ok &= Check(comp != nullptr, "Resolve Terrain component pointer");
                if (comp) {
                    ok &= Check(fnSetLayer(comp, 0u, "Grass", "Grass", 0.24f, 0.50f, 0.16f) &&
                                fnSetLayer(comp, 4u, "Gravel", "Gravel", 0.42f, 0.40f, 0.36f) &&
                                fnSetLayer(comp, 5u, "Sand", "Sand", 0.72f, 0.62f, 0.40f),
                                "Register 6 terrain material layers (Grass..Sand across Splat0 + Splat1)");
                    ok &= Check(fnSetHole(comp, 10u, 10u, true), "Paint hole quad at (10,10)");
                    ok &= Check(fnSetSplat(comp, 0u, 8u, 8u, 5u, 255u), "Paint Layer 5 (Splat1 bank) onto chunk 0");
                    ok &= Check(fnSyncNow(comp, 64.0, 10.0, 64.0), "Sync clipmap with splats & holes");

                    KiteTerrain::TerrainHeightfieldAtlasStats st{};
                    ok &= Check(fnGetStats(comp, &st) && st.HoleMaskBytes > 0ull && st.SplatAtlasBytes > 0ull,
                                "Atlas stats report allocated HoleMask & Splat0/Splat1 atlases");

                    const auto clips = scene.ExtractExtensionTerrainClipmaps();
                    ok &= Check(clips.size() == 1u && clips[0].HoleMaskTexId != 0u &&
                                clips[0].Splat0AtlasTexId != 0u && clips[0].Splat1AtlasTexId != 0u &&
                                clips[0].AlbedoArrayTexId != 0u && clips[0].NormalArrayTexId != 0u &&
                                clips[0].ORMArrayTexId != 0u && clips[0].LayerCount == 6u,
                                "Extracted clipmap wires HoleMask, Splat0/1, Albedo/Normal/ORM arrays & 6 layers");
                }
                scene.Clear();
            }
            terrainDll.Unload();
            session.Stop();
            Kite::EngineSubsystemRegistry::Get().ShutdownAll();
        }

        if (ok) std::cout << "[PASS] KiteM49TerrainClipmapRenderingTests CPU checks passed.\n";
        return ok;
    }

    struct BackendResult {
        bool Executed = false;
        bool Passed = true;
        std::vector<uint32_t> VisPixels;
        std::vector<uint32_t> FwdPixels;
    };

    BackendResult RunBackendGPU(RHI::RHIType backend) {
        BackendResult res{};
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
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M49ClipCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) &&
                   dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M49ClipDep")),
                   std::string(tag) + ": Render targets failed")) {
            res.Passed = false;
            return res;
        }

        // Build 128x128 heightmap, hole mask, splat0/1 atlases, and 16x16x8 PBR material arrays
        constexpr uint32_t kGrid = 128u;
        constexpr float kSpacing = 2.0f;
        constexpr float kSpan = static_cast<float>(kGrid - 1u) * kSpacing; // 254 m
        std::vector<float> heightData(kGrid * kGrid);
        std::vector<uint8_t> holeData(kGrid * kGrid, 0u);
        std::vector<uint8_t> splat0Data(kGrid * kGrid * 4u, 0u);
        std::vector<uint8_t> splat1Data(kGrid * kGrid * 4u, 0u);

        for (uint32_t z = 0u; z < kGrid; ++z) {
            for (uint32_t x = 0u; x < kGrid; ++x) {
                const float wx = static_cast<float>(x) * kSpacing;
                const float wz = static_cast<float>(z) * kSpacing;
                const float dxPeak = wx - 84.0f;
                const float dzPeak = wz - 136.0f;
                const float peak = 16.0f * std::exp(-(dxPeak * dxPeak + dzPeak * dzPeak) / 1400.0f);
                const float dxBasin = wx - 168.0f;
                const float dzBasin = wz - 128.0f;
                const float basin = -3.0f * std::exp(-(dxBasin * dxBasin + dzBasin * dzBasin) / 1600.0f);
                const float h = peak + basin + 0.8f;
                heightData[static_cast<size_t>(z) * kGrid + x] = h;

                if (x >= 56u && x <= 72u && z >= 56u && z <= 72u) {
                    holeData[static_cast<size_t>(z) * kGrid + x] = 255u;
                }

                const size_t sOff = (static_cast<size_t>(z) * kGrid + x) * 4u;
                if (wx < 110.0f && h > 9.0f) {
                    splat0Data[sOff + 3u] = 255u; // Layer 3: Snow
                } else if (wx < 120.0f && h > 4.0f) {
                    splat0Data[sOff + 2u] = 255u; // Layer 2: Rock
                } else if (wx > 140.0f && wz > 128.0f) {
                    splat1Data[sOff + 1u] = 255u; // Layer 5: Sand (Splat1)
                } else if (wx > 140.0f) {
                    splat1Data[sOff + 3u] = 255u; // Layer 7: Moss (Splat1)
                } else {
                    splat0Data[sOff + 0u] = 255u; // Layer 0: Grass
                }
            }
        }

        const uint32_t pitchHM = kGrid * 4u;
        const void* ptrHM = heightData.data();
        auto hmTex = CreateAndUploadTex(device, MakeTex2DDesc(kGrid, kGrid, RHI::RHITextureFormat::R32_FLOAT, "M49HeightTex"),
            &ptrHM, &pitchHM, 1u);
        const uint32_t pitchHole = kGrid;
        const void* ptrHole = holeData.data();
        auto holeTex = CreateAndUploadTex(device, MakeTex2DDesc(kGrid, kGrid, RHI::RHITextureFormat::R8_UNORM, "M49HoleTex"),
            &ptrHole, &pitchHole, 1u);
        const uint32_t pitchSp = kGrid * 4u;
        const void* ptrSp0 = splat0Data.data();
        const void* ptrSp1 = splat1Data.data();
        auto sp0Tex = CreateAndUploadTex(device, MakeTex2DDesc(kGrid, kGrid, RHI::RHITextureFormat::RGBA8_UNORM, "M49Splat0Tex"),
            &ptrSp0, &pitchSp, 1u);
        auto sp1Tex = CreateAndUploadTex(device, MakeTex2DDesc(kGrid, kGrid, RHI::RHITextureFormat::RGBA8_UNORM, "M49Splat1Tex"),
            &ptrSp1, &pitchSp, 1u);

        constexpr uint32_t kMatSize = 16u;
        constexpr uint32_t kLayers = 8u;
        const std::array<std::array<uint8_t, 4>, 8> kLayerColors{{
            { 60, 145, 52, 255 },  // 0 Grass
            { 118, 88, 58, 255 },  // 1 Dirt
            { 125, 118, 112, 255 },// 2 Rock
            { 225, 232, 240, 255 },// 3 Snow
            { 110, 108, 104, 255 },// 4 Gravel
            { 210, 182, 125, 255 },// 5 Sand
            { 82, 76, 72, 255 },   // 6 Cliff
            { 42, 112, 74, 255 }   // 7 Moss
        }};
        std::array<std::vector<uint8_t>, 8> albLayers, nrmLayers, ormLayers;
        std::array<const void*, 8> albPtrs{}, nrmPtrs{}, ormPtrs{};
        std::array<uint32_t, 8> matPitches{};
        for (uint32_t l = 0u; l < kLayers; ++l) {
            albLayers[l].resize(kMatSize * kMatSize * 4u);
            nrmLayers[l].resize(kMatSize * kMatSize * 4u);
            ormLayers[l].resize(kMatSize * kMatSize * 4u);
            for (uint32_t py = 0u; py < kMatSize; ++py) {
                for (uint32_t px = 0u; px < kMatSize; ++px) {
                    const size_t off = (static_cast<size_t>(py) * kMatSize + px) * 4u;
                    const uint8_t checker = (((px / 4u) ^ (py / 4u)) & 1u) ? 14u : 0u;
                    albLayers[l][off + 0u] = static_cast<uint8_t>(std::min(255, int(kLayerColors[l][0]) + checker));
                    albLayers[l][off + 1u] = static_cast<uint8_t>(std::min(255, int(kLayerColors[l][1]) + checker));
                    albLayers[l][off + 2u] = static_cast<uint8_t>(std::min(255, int(kLayerColors[l][2]) + checker));
                    albLayers[l][off + 3u] = 255u;

                    nrmLayers[l][off + 0u] = (px < kMatSize / 2u) ? 136u : 120u;
                    nrmLayers[l][off + 1u] = (py < kMatSize / 2u) ? 136u : 120u;
                    nrmLayers[l][off + 2u] = 252u;
                    nrmLayers[l][off + 3u] = 255u;

                    ormLayers[l][off + 0u] = 235u;
                    ormLayers[l][off + 1u] = (l == 3u || l == 5u) ? 165u : 205u;
                    ormLayers[l][off + 2u] = 0u;
                    ormLayers[l][off + 3u] = 140u;
                }
            }
            albPtrs[l] = albLayers[l].data();
            nrmPtrs[l] = nrmLayers[l].data();
            ormPtrs[l] = ormLayers[l].data();
            matPitches[l] = kMatSize * 4u;
        }
        auto albArr = CreateAndUploadTex(device, RHI::RHITextureDesc::Texture2DArray(
            kMatSize, kMatSize, kLayers, 1u, RHI::RHITextureFormat::RGBA8_UNORM, "M49AlbArr"),
            albPtrs.data(), matPitches.data(), kLayers);
        auto nrmArr = CreateAndUploadTex(device, RHI::RHITextureDesc::Texture2DArray(
            kMatSize, kMatSize, kLayers, 1u, RHI::RHITextureFormat::RGBA8_UNORM, "M49NrmArr"),
            nrmPtrs.data(), matPitches.data(), kLayers);
        auto ormArr = CreateAndUploadTex(device, RHI::RHITextureDesc::Texture2DArray(
            kMatSize, kMatSize, kLayers, 1u, RHI::RHITextureFormat::RGBA8_UNORM, "M49OrmArr"),
            ormPtrs.data(), matPitches.data(), kLayers);

        if (!Check(hmTex && holeTex && sp0Tex && sp1Tex && albArr && nrmArr && ormArr,
                   std::string(tag) + ": Failed uploading M49 GPU clipmap textures")) {
            res.Passed = false;
            return res;
        }

        auto boxMesh = RHI::RHIMesh::CreateCube(1.0f);
        auto boxView = boxMesh ? boxMesh->CaptureView() : nullptr;
        RenderMeshRecord boxRec{}; boxRec.NativeMesh = boxMesh; boxRec.NativeView = boxView;

        RHI::RHIMaterialDesc markerDesc{};
        markerDesc.Name = "M49HoleMarker";
        markerDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        markerDesc.BaseColor = { 1.0f, 0.0f, 0.90f, 1.0f };
        markerDesc.EmissiveColor = { 1.0f, 0.0f, 0.90f };
        markerDesc.EmissiveIntensity = 1.8f;
        auto markerMat = std::make_shared<RHI::RHIMaterial>(markerDesc);
        RenderMaterialRecord markerWorldMat{};
        markerWorldMat.RHIMaterialAsset = markerMat;
        markerWorldMat.AlbedoColor = markerDesc.BaseColor;
        markerWorldMat.SecondaryColor = glm::vec4(markerDesc.EmissiveColor, markerDesc.EmissiveIntensity);
        markerWorldMat.Emission = markerDesc.EmissiveIntensity;

        auto buildWorld = [&](bool withWaterWetness, bool enableRTProxy, double originX, double originZ, uint64_t rev) {
            RenderWorld w{};
            w.HasViewOrigin = (originX != 0.0 || originZ != 0.0);
            w.ViewOriginD = { originX, 0.0, originZ };
            w.HasPrevViewOrigin = w.HasViewOrigin;
            w.PrevViewOriginD = w.ViewOriginD;
            w.SceneTime = 0.0f;
            w.PrevSceneTime = 0.0f;

            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.42f, 0.85f, 0.32f));
            sun.Color = { 1.0f, 0.96f, 0.90f };
            sun.Intensity = 3.2f;
            sun.AmbientIntensity = 0.45f;
            sun.CastsShadows = true;
            w.DirectionalLight = sun;

            RenderMeshInstance marker{};
            marker.EntityID = 500u;
            marker.StableUUID = 500ull;
            marker.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(128.0f, -5.0f, 142.0f)),
                                               glm::vec3(40.0f, 4.0f, 40.0f));
            marker.PrevWorldTransform = marker.WorldTransform;
            w.EmplaceMeshInstance(marker, boxRec, markerWorldMat);

            RenderTerrainClipmap tc{};
            tc.OwnerId = 1ull;
            tc.ClipmapId = 10ull;
            tc.EntityHandle = 100ull;
            tc.ContentRevision = rev;
            tc.Flags = RenderTerrainClipmapFlagVisible | RenderTerrainClipmapFlagCastsShadows |
                       (enableRTProxy ? RenderTerrainClipmapFlagEnableRTProxy : 0u);
            tc.ClipmapRings = 8u;
            tc.AbsOriginD = { originX, 0.0, originZ };
            tc.Position = { 0.0f, 0.0f, 0.0f };
            tc.BoundsMin = { 0.0f, -6.0f, 0.0f };
            tc.BoundsMax = { kSpan, 24.0f, kSpan };
            tc.SpacingMeters = kSpacing;
            tc.BaseCellMeters = 1.0f;
            tc.ClipmapRadiusMeters = 16384.0f;
            tc.MinHeightMeters = -6.0f;
            tc.MaxHeightMeters = 24.0f;
            tc.AtlasTexWidth = kGrid;
            tc.AtlasTexHeight = kGrid;
            tc.LayerCount = kLayers;
            tc.RTProxyRadiusMeters = 128.0f;
            tc.HeightmapAtlasTex = hmTex;
            tc.HoleMaskTex = holeTex;
            tc.Splat0AtlasTex = sp0Tex;
            tc.Splat1AtlasTex = sp1Tex;
            tc.AlbedoArrayTex = albArr;
            tc.NormalArrayTex = nrmArr;
            tc.ORMArrayTex = ormArr;
            w.TerrainClipmaps.push_back(std::move(tc));

            if (withWaterWetness) {
                RenderWaterBody wb{};
                wb.WaterId = 900ull;
                wb.EntityHandle = 901ull;
                wb.Kind = RenderWaterBodyKind::Lake;
                wb.Flags = RenderWaterFlags::Visible | RenderWaterFlags::Active;
                wb.AbsWorldOriginD = { originX + 168.0, 0.40, originZ + 128.0 };
                wb.Position = { 168.0f, 0.40f, 128.0f };
                wb.BoundsMin = { -16.0f, -4.0f, -16.0f };
                wb.BoundsMax = { 16.0f, 1.0f, 16.0f };
                wb.ShorelineWetnessHeight = 1.2f;
                w.WaterBodies.push_back(wb);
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

        auto baseSettings = Kite::TestSupport::MakeMinimalRenderSettings();
        baseSettings.EnablePhysicalAtmosphere = true;
        SceneRenderSettings visSettings = baseSettings;
        visSettings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        visSettings.EnableVirtualShadowMaps = true;

        PerspectiveCamera cam(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.25f, 2000.0f);
        SetCameraLookAt(cam, { 128.0f, 36.0f, 88.0f }, { 128.0f, 0.8f, 128.0f }, { 0.0f, 1.0f, 0.0f });

        // Test A1: VisBuffer + CSTerrainMaterialEval + VSM + Wetness + HoleMask
        RenderFrameDiagnostics dWet{}, dDry{}, dFwd{}, dLwc{};
        std::vector<uint32_t> pxDry, pxLwc;
        res.Passed &= Check(renderAndRead(buildWorld(true, false, 0.0, 0.0, 1ull), cam, visSettings, true, res.VisPixels, dWet),
                            std::string(tag) + ": VisBuffer clipmap wet render failed");
        if (!ContainsPass(dWet, "TerrainHeightfieldVis") ||
            !ContainsPass(dWet, "TerrainMaterialEvaluate") ||
            !ContainsPass(dWet, "TerrainShadowDepth")) {
            std::cerr << "  [DIAG " << tag << "] passes=(";
            for (size_t i = 0u; i < dWet.Passes.size(); ++i) {
                std::cerr << (i ? "," : "") << dWet.Passes[i].Name;
            }
            std::cerr << ") fallbacks=(";
            for (size_t i = 0u; i < dWet.Fallbacks.size(); ++i) {
                std::cerr << (i ? "; " : "") << dWet.Fallbacks[i];
            }
            std::cerr << ")\n";
        }
        res.Passed &= Check(ContainsPass(dWet, "TerrainHeightfieldVis") &&
                            ContainsPass(dWet, "TerrainMaterialEvaluate") &&
                            ContainsPass(dWet, "TerrainShadowDepth"),
                            std::string(tag) + ": Missing TerrainHeightfieldVis / TerrainMaterialEvaluate / TerrainShadowDepth");

        const glm::vec3 holeCenterRGB = MeanRectRGB(res.VisPixels, kW, kH, 240u, 150u, 272u, 178u);
        res.Passed &= Check(holeCenterRGB.r > 0.30f && holeCenterRGB.b > 0.30f && holeCenterRGB.g < holeCenterRGB.r * 0.55f,
                            std::string(tag) + ": HoleMask cutout did not expose underlying magenta marker (rgb=" +
                                std::to_string(holeCenterRGB.r) + "," + std::to_string(holeCenterRGB.g) + "," +
                                std::to_string(holeCenterRGB.b) + ")");

        // Verify distinct PBR splat response between left Splat0 peak (Snow/Rock) and right Splat1 valley (Sand/Moss)
        const glm::vec3 leftPeakRGB = MeanRectRGB(res.VisPixels, kW, kH, 60u, 90u, 180u, 180u);
        const glm::vec3 rightSplat1RGB = MeanRectRGB(res.VisPixels, kW, kH, 330u, 100u, 450u, 200u);
        const float biomeDiff = std::abs(leftPeakRGB.r - rightSplat1RGB.r) +
                                std::abs(leftPeakRGB.g - rightSplat1RGB.g) +
                                std::abs(leftPeakRGB.b - rightSplat1RGB.b);
        res.Passed &= Check(biomeDiff > 0.05f,
                            std::string(tag) + ": Multi-layer Splat0 vs Splat1 PBR biome response must differ (diff=" +
                                std::to_string(biomeDiff) + ")");

        // Test A2: Dry vs Wet shoreline darkening check on open shoreline bank (168, 0.5..0.8, 96..108)
        PerspectiveCamera camShore(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.25f, 2000.0f);
        SetCameraLookAt(camShore, { 168.0f, 14.0f, 68.0f }, { 168.0f, 0.4f, 102.0f }, { 0.0f, 1.0f, 0.0f });
        std::vector<uint32_t> pxShoreWet, pxShoreDry;
        RenderFrameDiagnostics dShoreW{}, dShoreD{};
        res.Passed &= Check(renderAndRead(buildWorld(true, false, 0.0, 0.0, 2ull), camShore, visSettings, true, pxShoreWet, dShoreW) &&
                            renderAndRead(buildWorld(false, false, 0.0, 0.0, 3ull), camShore, visSettings, true, pxShoreDry, dShoreD),
                            std::string(tag) + ": Wet vs dry shoreline render failed");
        const float lumShoreWet = MeanRectLum(pxShoreWet, kW, kH, 160u, 120u, 352u, 240u);
        const float lumShoreDry = MeanRectLum(pxShoreDry, kW, kH, 160u, 120u, 352u, 240u);
        res.Passed &= Check(lumShoreWet > 0.005f && lumShoreWet < lumShoreDry * 0.90f,
                            std::string(tag) + ": MF_WetnessPuddle shoreline darkening expected (wet=" +
                                std::to_string(lumShoreWet) + ", dry=" + std::to_string(lumShoreDry) + ")");

        // Test B: Forward Clipmap pass
        SceneRenderSettings fwdSettings = baseSettings;
        fwdSettings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        res.Passed &= Check(renderAndRead(buildWorld(true, false, 0.0, 0.0, 4ull), cam, fwdSettings, true, res.FwdPixels, dFwd) &&
                            ContainsPass(dFwd, "TerrainForwardOpaque"),
                            std::string(tag) + ": TerrainForwardOpaque did not execute in CPUForward route");

        // Test C: 32 km x 32 km LWC origin continuity at (16000, y, 16000) vs (0, y, 0)
        PerspectiveCamera camLwc0(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.25f, 2000.0f);
        SetCameraLookAt(camLwc0, { 127.0f, 34.0f, 78.0f }, { 127.0f, 2.0f, 134.0f }, { 0.0f, 1.0f, 0.0f });
        PerspectiveCamera camLwc16k(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.25f, 2000.0f);
        SetCameraLookAt(camLwc16k, { 16127.0f, 34.0f, 16078.0f }, { 16127.0f, 2.0f, 16134.0f }, { 0.0f, 1.0f, 0.0f });
        // Isolate VSM residency per origin so 0m does not inherit cached pages from Tests A1/A2
        // while 16km triggers full invalidation on teleport; both converge from the same clean
        // bootstrap phase to steady-state GPU-driven page residency.
        auto renderLwc = [&](const RenderWorld& w, const PerspectiveCamera& camera,
                             std::vector<uint32_t>& pixels, RenderFrameDiagnostics& diag) {
            RHISceneRenderer lwcRenderer;
            if (!lwcRenderer.Init(device, false)) return false;
            RendererGuard lwcGuard{ &device, &lwcRenderer };
            for (int frame = 0; frame < 4; ++frame) {
                lwcRenderer.RenderWorldView(w, camera, &col, &dep, visSettings, nullptr, {}, frame == 0);
                device.WaitIdle();
                if (!lwcRenderer.WasLastRenderSuccessful()) return false;
                diag = lwcRenderer.GetDiagnostics().GetFrame();
            }
            return ReadbackRGBA8Texture(device, col, pixels);
        };
        res.Passed &= Check(renderLwc(buildWorld(false, false, 0.0, 0.0, 5ull), camLwc0, pxDry, dDry) &&
                            renderLwc(buildWorld(false, false, 16000.0, 16000.0, 6ull), camLwc16k, pxLwc, dLwc),
                            std::string(tag) + ": LWC 16km clipmap render failed");
        const double lwcPsnr = ComputePSNRRGBA8(pxDry, pxLwc);
        std::cout << "[INFO] " << tag << " LWC (0 vs 16000m) PSNR = " << lwcPsnr << " dB\n";
        res.Passed &= Check(lwcPsnr >= 45.0,
                            std::string(tag) + ": LWC 16km PSNR (" + std::to_string(lwcPsnr) + " dB) must be >= 45 dB");

        // Test D: Optional Hardware RayTracing Proxy BLAS pass
        const auto& caps = device.GetCapabilities();
        if (caps.IsRayTracingSupported && caps.SupportsRayQuery && device.HasRayTracingInterface()) {
            SceneRenderSettings rtSettings = visSettings;
            rtSettings.EnableRayTracing = true;
            rtSettings.EnableRTReflections = true;
            rtSettings.EnableBindlessMaterials = true;
            std::vector<uint32_t> pxRt;
            RenderFrameDiagnostics dRt{};
            res.Passed &= Check(renderAndRead(buildWorld(false, true, 0.0, 0.0, 7ull), cam, rtSettings, true, pxRt, dRt) &&
                                ContainsPass(dRt, "TerrainRTProxyBuild"),
                                std::string(tag) + ": TerrainRTProxyBuild must execute when RT is enabled");
        }

        const uint64_t valEnd = RHI::GetRHIValidationErrorCount();
        res.Passed &= Check(valEnd == valStart,
                            std::string(tag) + ": validation errors increased by " + std::to_string(valEnd - valStart));
        return res;
    }

    bool RunGPUChecks() {
        const auto d3d = RunBackendGPU(RHI::RHIType::Direct3D12);
        const auto vk  = RunBackendGPU(RHI::RHIType::Vulkan);

        bool ok = d3d.Passed && vk.Passed;
        ok &= Check(d3d.Executed || vk.Executed, "At least one GPU backend must execute");
        if (d3d.Executed && vk.Executed) {
            const double visPsnr = ComputePSNRRGBA8(d3d.VisPixels, vk.VisPixels);
            const double fwdPsnr = ComputePSNRRGBA8(d3d.FwdPixels, vk.FwdPixels);
            std::cout << "[INFO] D3D12 <-> Vulkan M49 Clipmap PSNR: VisBuffer=" << visPsnr
                      << " dB, Forward=" << fwdPsnr << " dB\n";
            ok &= Check(visPsnr >= 45.0 && fwdPsnr >= 45.0,
                        "D3D12 <-> Vulkan M49 Clipmap PSNR must be >= 45 dB");
        }
        ok &= Kite::TestM49AsyncWorker::RunGPUChecks();
        if (ok) std::cout << "[PASS] KiteM49TerrainClipmapRenderingTests GPU checks passed.\n";
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool runCPU = true;
    bool runGPU = true;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--cpu-only") runGPU = false;
        else if (arg == "--gpu") runCPU = false;
    }
    bool ok = true;
    if (runCPU) ok &= RunCPUChecks();
    if (runGPU) ok &= RunGPUChecks();
    return ok ? 0 : 1;
}
