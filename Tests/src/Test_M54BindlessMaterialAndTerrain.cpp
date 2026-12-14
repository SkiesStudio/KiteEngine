#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

#include "Test_ImageParityHelper.hpp"
#include "Test_MinimalRenderSettings.hpp"

#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <KiteTerrain/NativeTerrain.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#ifndef KITE_SOURCE_DIR
#define KITE_SOURCE_DIR "."
#endif

namespace {

using namespace Kite;
using namespace Kite::RHI;

bool Check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
    }
    return cond;
}

struct ScopedTempDir {
    std::filesystem::path Root;
    explicit ScopedTempDir(const char* stem) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        Root = std::filesystem::temp_directory_path() / (std::string("KiteM54Wave2_") + stem + "_" + std::to_string(stamp));
        std::error_code ec;
        std::filesystem::create_directories(Root, ec);
    }
    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(Root, ec);
    }
};

struct ScopedAssetDir {
    std::filesystem::path Prev;
    explicit ScopedAssetDir(const std::filesystem::path& next) : Prev(FileSystem::GetAssetDirectory()) {
        FileSystem::SetAssetDirectory(next);
    }
    ~ScopedAssetDir() {
        FileSystem::SetAssetDirectory(Prev);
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

std::vector<std::string> MakePluginSectionLines(std::uint32_t schema, bool required, bool entityRefs, const std::string& payload) {
    return {
        "      Schema: " + std::to_string(schema),
        std::string("      Required: ") + (required ? "true" : "false"),
        std::string("      EntityReferences: ") + (entityRefs ? "true" : "false"),
        "      Payload: " + HexEncode(payload)
    };
}

RHIResourceLayout FromNRILayout(nri::Layout layout) {
    switch (layout) {
        case nri::Layout::COLOR_ATTACHMENT:         return RHIResourceLayout::ColorAttachment;
        case nri::Layout::DEPTH_STENCIL_ATTACHMENT: return RHIResourceLayout::DepthStencilWrite;
        case nri::Layout::DEPTH_STENCIL_READONLY:   return RHIResourceLayout::DepthStencilRead;
        case nri::Layout::SHADER_RESOURCE:          return RHIResourceLayout::ShaderResource;
        case nri::Layout::SHADER_RESOURCE_STORAGE:  return RHIResourceLayout::ShaderResourceStorage;
        case nri::Layout::COPY_SOURCE:              return RHIResourceLayout::CopySource;
        case nri::Layout::COPY_DESTINATION:         return RHIResourceLayout::CopyDest;
        case nri::Layout::PRESENT:                  return RHIResourceLayout::Present;
        case nri::Layout::UNDEFINED:
        default:                                    return RHIResourceLayout::Undefined;
    }
}

bool ReadbackRGBA8Texture(RHIDevice& device, RHITexture& tex, std::vector<uint32_t>& outPixels) {
    if (!tex.IsValid()) return false;
    const uint32_t w = tex.GetWidth();
    const uint32_t h = tex.GetHeight();
    const uint32_t rowAlign = (std::max)(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
    const uint32_t rowPitch = ((w * 4u) + rowAlign - 1u) & ~(rowAlign - 1u);
    const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

    RHIBuffer rb;
    RHIBufferDesc rbDesc{};
    rbDesc.Size = bufSize;
    rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
    rbDesc.DebugName = "M54Wave2Readback";
    if (!rb.Init(rbDesc)) return false;

    const auto lease = device.GetResources().AcquireNative(tex.GetNative());
    const auto state = lease
        ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
        : std::nullopt;
    const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : RHIResourceLayout::ShaderResource;

    RHICommandBuffer cmd;
    if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
    cmd.KeepAlive(tex.AcquireLease());
    cmd.KeepAlive(rb.AcquireLease());
    cmd.TransitionTexture(tex.GetNative(), curLayout, RHIResourceLayout::CopySource);

    nri::TextureRegionDesc region{};
    region.width = static_cast<nri::Dim_t>(w);
    region.height = static_cast<nri::Dim_t>(h);
    region.depth = 1u;
    nri::TextureDataLayoutDesc dstLayout{};
    dstLayout.rowPitch = rowPitch;
    dstLayout.slicePitch = bufSize;
    cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
    cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, curLayout);
    if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

    const void* mapped = rb.Map();
    if (!mapped) return false;
    outPixels.resize(static_cast<size_t>(w) * h);
    const auto* src = static_cast<const uint8_t*>(mapped);
    for (uint32_t y = 0u; y < h; ++y) {
        std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                    src + static_cast<size_t>(y) * rowPitch,
                    static_cast<size_t>(w) * 4u);
    }
    rb.Unmap();
    return true;
}

double ComputePSNRRGBA8(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b, uint32_t w, uint32_t h) {
    if (a.size() != b.size() || a.empty()) return 0.0;
    return Kite::TestParity::ComputeImageParityRGBA8(
        reinterpret_cast<const uint8_t*>(a.data()),
        reinterpret_cast<const uint8_t*>(b.data()),
        w, h).PSNR;
}

MaterialGraphDocument BuildColorParamGraph() {
    MaterialGraphDocument doc = MaterialGraph::Create("M54ColorParamGraph");
    uint64_t outId = 0u;
    for (const auto& n : doc.Nodes) {
        if (n.Type == "PBRMasterOutput") {
            outId = n.ID;
            break;
        }
    }

    MaterialGraphParameter tintParam{};
    tintParam.Name = "TintColor";
    tintParam.Default = MaterialValue{ MaterialValueType::Float3, { 0.25f, 0.80f, 0.35f } };
    doc.Parameters.push_back(tintParam);

    MaterialGraphNode tintNode{};
    tintNode.ID = 101u;
    tintNode.Type = "ParameterRef";
    tintNode.Attributes = { { "parameter", MaterialNodePropertyValue{ std::string("TintColor") } } };
    tintNode.Outputs = { { "value", MaterialValueType::Float3 } };
    doc.Nodes.push_back(tintNode);

    doc.Connections.push_back({ { tintNode.ID, "value" }, { outId, "BaseColor" }, {} });
    return doc;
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
    ~LoadedTerrainDll() { Unload(); }
#endif
};

bool RunCPUContracts() {
    bool ok = true;

    // 1. P09 bindless space9 Texture2DArray constants
    ok &= Check(kBindlessSpace9Tex2DArrayBaseReg == 512u, "kBindlessSpace9Tex2DArrayBaseReg must equal 512");
    ok &= Check(kBindlessMaxTextures2DArray == 256u, "kBindlessMaxTextures2DArray must equal 256");
    ok &= Check(kBindlessSpace9RangeCount == 5u, "kBindlessSpace9RangeCount must equal 5");

    // 2. P10-P13 MaterialGraph compile + prewarm parity on DXIL & SPIR-V
    RHIShaderLibrary::Get().SetShaderRootDirectory(std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
    if (!RHIShaderCompiler::Get().IsInitialized() && !RHIShaderCompiler::Get().Init()) {
        std::cerr << "[FAIL] RHIShaderCompiler::Init failed\n";
        return false;
    }

    const MaterialGraphDocument* terrainDoc = BuiltinMasterMaterials::FindBuiltin(BuiltinMasterMaterials::kTerrainSplat);
    ok &= Check(terrainDoc != nullptr, "BuiltinMasterMaterials::FindBuiltin(kTerrainSplat) returned null");
    const MaterialGraphDocument colorDoc = BuildColorParamGraph();

    auto verifyDocBackend = [&](const MaterialGraphDocument& doc, RHIType backend, RHIShaderFormat fmt, const char* label) {
        CompiledMaterialGraphProgram prog{};
        MaterialGraphDiagnostic diag{};
        const bool compOk = MaterialGraphProgram::Compile(
            doc, fmt, prog, &diag, MaterialNodeRegistry::Builtins(), MaterialHLSLRegistry::Builtins(),
            MaterialGraphCompilerBackend::DXC, backend);
        ok &= Check(compOk, std::string(label) + ": Compile failed: " + diag.Code + ": " + diag.Message);
        if (!compOk) return;

        ok &= Check(prog.BindlessEligibility.Eligible,
                    std::string(label) + ": expected BindlessEligibility.Eligible=true (" + prog.BindlessEligibility.Reason + ")");
        ok &= Check(prog.BindlessVertex.IsValid(), std::string(label) + ": BindlessVertex invalid");
        ok &= Check(prog.BindlessIndirectVertex.IsValid(), std::string(label) + ": BindlessIndirectVertex invalid");
        ok &= Check(prog.BindlessFragment.IsValid(), std::string(label) + ": BindlessFragment invalid");
        ok &= Check(prog.BindlessNormalFragment.IsValid(), std::string(label) + ": BindlessNormalFragment invalid");
        ok &= Check(prog.BindlessReflectionFragment.IsValid(), std::string(label) + ": BindlessReflectionFragment invalid");
        ok &= Check(prog.BindlessSSSFragment.IsValid(), std::string(label) + ": BindlessSSSFragment invalid");
        ok &= Check(prog.BindlessReflectionSSSFragment.IsValid(), std::string(label) + ": BindlessReflectionSSSFragment invalid");
        ok &= Check(prog.BindlessReceiverPrepFragment.IsValid(), std::string(label) + ": BindlessReceiverPrepFragment invalid");

        const RHIAutoPipelineLayout autoLayout = prog.BindlessReflection.BuildPipelineLayoutDesc(10u);
        const uint32_t rootDwords = ComputeAutoPipelineLayoutRootDwords(autoLayout);
        ok &= Check(rootDwords <= 64u,
                    std::string(label) + ": NRI D3D12 root DWORD budget exceeded (" + std::to_string(rootDwords) + " > 64)");
        ok &= Check(autoLayout.RootConstants.size() == 1u && autoLayout.RootConstants[0].size == 16u,
                    std::string(label) + ": expected 16-byte BindlessGraphPushConstants");

        std::vector<RHIShaderCompileDesc> descs;
        ok &= Check(MaterialGraphProgram::EnumerateCompileDescs(
                        doc, fmt, descs, &diag, MaterialNodeRegistry::Builtins(), MaterialHLSLRegistry::Builtins(), backend),
                    std::string(label) + ": EnumerateCompileDescs failed");
        std::vector<RHIShaderReflection> refls(descs.size());
        bool allCompiled = true;
        for (size_t i = 0u; i < descs.size(); ++i) {
            const auto cr = RHIShaderCompiler::Get().Compile(descs[i]);
            if (!cr.Success || !cr.Bytecode.IsValid()) {
                std::cerr << "[FAIL] " << label << ": prewarm compile failed (" << descs[i].EntryPoint << "): " << cr.ErrorMessage << "\n";
                allCompiled = false;
                break;
            }
            refls[i] = cr.Reflection;
        }
        ok &= Check(allCompiled, std::string(label) + ": prewarm shader compile failed");
        if (allCompiled) {
            ok &= Check(MaterialGraphProgram::ValidatePrewarmedReflections(
                            doc, fmt, refls, &diag, MaterialNodeRegistry::Builtins(), MaterialHLSLRegistry::Builtins(), backend),
                        std::string(label) + ": ValidatePrewarmedReflections failed: " + diag.Message);
        }
    };

    if (terrainDoc) {
        verifyDocBackend(*terrainDoc, RHIType::Direct3D12, RHIShaderFormat::DXIL, "M_TerrainSplat_DXIL");
        verifyDocBackend(*terrainDoc, RHIType::Vulkan, RHIShaderFormat::SPIRV, "M_TerrainSplat_SPIRV");
    }
    verifyDocBackend(colorDoc, RHIType::Direct3D12, RHIShaderFormat::DXIL, "ColorParam_DXIL");
    verifyDocBackend(colorDoc, RHIType::Vulkan, RHIShaderFormat::SPIRV, "ColorParam_SPIRV");

    RHIShaderCompiler::Get().Shutdown();
    if (ok) {
        std::cout << "[PASS] M54 Wave 2 CPU contracts\n";
    }
    return ok;
}

struct BackendGPUCapture {
    bool Executed = false;
    bool Passed = true;
    uint32_t Terrain1ChunkSpace0Updates = 0u;
    uint32_t Terrain16ChunkSpace0Updates = 0u;
    uint32_t Terrain16BatchedDraws = 0u;
    uint32_t Terrain16CollapsedDraws = 0u;
    uint32_t PathABatchedDraws = 0u;
    uint32_t PathACollapsedDraws = 0u;
    std::vector<uint32_t> Terrain16Px;
    std::vector<uint32_t> PathAPx;
};

BackendGPUCapture RunBackendGPU(RHIType backend, const char* tag) {
    BackendGPUCapture cap{};
    RHIShaderLibrary::Get().SetShaderRootDirectory(std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

    auto& device = RHIDevice::Get();
    RHIDeviceDesc devDesc{};
    devDesc.PreferredBackend = backend;
    devDesc.AllowFallback = false;
    devDesc.Headless = true;
    devDesc.EnableValidation = true;
    if (!device.Init(devDesc)) {
        std::cout << "[WARN] Headless " << tag << " unavailable; skipping.\n";
        return cap;
    }
    struct DevGuard {
        ~DevGuard() {
            RHIBindlessRegistry::Get().Shutdown();
            RHIPipelineCache::Get().Clear();
            RHIDevice::Get().Shutdown();
            if (RHIShaderCompiler::Get().IsInitialized()) RHIShaderCompiler::Get().Shutdown();
        }
    } devGuard;

    cap.Executed = true;
    const uint64_t valStart = GetRHIValidationErrorCount();

    constexpr uint32_t kW = 256u, kH = 256u;
    RHITexture col, dep;
    auto colDesc = RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "M54Wave2Col");
    colDesc.Usage = colDesc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
    if (!Check(col.Init(colDesc) && dep.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "M54Wave2Dep")),
               std::string(tag) + ": targets failed")) {
        cap.Passed = false;
        return cap;
    }

    ScopedTempDir tmpDir("gpu");
    {
        MaterialGraphDocument colorDoc = BuildColorParamGraph();
        MaterialGraphDiagnostic saveDiag{};
        cap.Passed &= Check(MaterialGraph::Save(tmpDir.Root / "materials/M54_ColorParam.kiteasset", colorDoc, &saveDiag),
                            std::string(tag) + ": save M54_ColorParam graph");
    }
    ScopedAssetDir assetGuard(tmpDir.Root);

    auto readback = [&](std::vector<uint32_t>& outPx) {
        return ReadbackRGBA8Texture(device, col, outPx);
    };

    // Part A: 1-chunk vs 16-chunk M_TerrainSplat (Path B Multi-Draw Indirect)
    RegisterCoreEngineSubsystems();
    std::string initErr;
    const bool initOk = EngineSubsystemRegistry::Get().InitAll(&initErr);
    cap.Passed &= Check(initOk, std::string(tag) + ": InitAll: " + initErr);
    if (initOk) {
        PluginRuntime::RegistrationRegistry reg;
        PluginServiceSession session(reg);
        std::string bindErr;
        cap.Passed &= Check(session.Bind(bindErr), std::string(tag) + ": session.Bind: " + bindErr);

        LoadedTerrainDll terrainDll;
        cap.Passed &= Check(terrainDll.Load(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, KiteRuntimeHost_SdkFingerprint(), session, reg),
                            std::string(tag) + ": load TerrainRuntime");

        {
            RHISceneRenderer renderer;
            cap.Passed &= Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed");
            struct RenGuard {
                RHIDevice* Dev;
                RHISceneRenderer* Ren;
                ~RenGuard() { Dev->WaitIdle(); Ren->Shutdown(); }
            } renGuard{ &device, &renderer };

            auto renderTerrainGrid = [&](uint32_t sideVerts, uint32_t chunkSize, std::vector<uint32_t>* outPx,
                                         RHISceneRenderer::DrawBatchStats& outStats) {
                PhysicsScene phys{};
                Scene scene;
                Entity sunEnt = scene.CreateEntity("Sun");
                auto& sc = sunEnt.AddComponent<DirectionalLightComponent>();
                sc.DirectionMode = SunDirectionMode::AzimuthElevation;
                sc.Azimuth = 45.0f;
                sc.Elevation = 58.0f;
                sc.Intensity = 3.2f;
                sc.AmbientIntensity = 0.25f;
                sc.CastShadows = false;

                Entity terrEnt = scene.CreateEntity("Terrain");
                auto& tc = terrEnt.GetComponent<TransformComponent>();
                KiteTerrain::NativeTerrain init{};
                init.Width = sideVerts;
                init.Depth = sideVerts;
                init.ChunkSize = chunkSize;
                init.Spacing = 0.5f;
                const float halfSpan = 0.5f * static_cast<float>(sideVerts - 1u) * init.Spacing;
                tc.Translation = { -halfSpan, 0.0f, -halfSpan };
                init.MaterialPath = BuiltinMasterMaterials::kTerrainSplat;
                init.RenderMode = KiteTerrain::TerrainRenderMode::MeshLODOrNanite;
                init.EnsureRuntimeStorage(true);
                cap.Passed &= Check(scene.DeserializeExtension(terrEnt, "KitePlugin_6b6974652e7465727261696e2f5465727261696e",
                                                               MakePluginSectionLines(2u, true, false, init.Write())),
                                    std::string(tag) + ": attach Terrain");

                scene.OnRuntimeStart(&phys);
                session.Drain();
                scene.OnUpdateRuntime(0.016f, &phys);
                session.Drain();

                RenderWorld rw = ExtractRenderWorld(scene);
                cap.Passed &= Check(ResolveRenderWorldResources(rw), std::string(tag) + ": ResolveRenderWorldResources failed");

                PerspectiveCamera cam(52.0f, 1.0f, 0.1f, 300.0f);
                cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 38.0f, 52.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                  glm::vec3(0.0f, 38.0f, 52.0f));
                SceneRenderSettings settings = TestSupport::MakeMinimalRenderSettings();
                settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
                settings.EnableBindlessMaterials = true;
                settings.EnableGTAO = true;
                settings.EnableShadows = false;

                for (int f = 0; f < 3; ++f) {
                    renderer.RenderWorldView(rw, cam, &col, &dep, settings, nullptr, {}, f == 0);
                }
                if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) {
                    scene.OnRuntimeStop();
                    return false;
                }
                outStats = renderer.GetLastDrawBatchStats();
                if (outPx && !readback(*outPx)) {
                    scene.OnRuntimeStop();
                    return false;
                }
                scene.OnRuntimeStop();
                return true;
            };

            RHISceneRenderer::DrawBatchStats stats1{}, stats16{};
            cap.Passed &= Check(renderTerrainGrid(33u, 33u, nullptr, stats1), std::string(tag) + ": 1-chunk terrain failed");
            cap.Passed &= Check(renderTerrainGrid(129u, 33u, &cap.Terrain16Px, stats16), std::string(tag) + ": 16-chunk terrain failed");

            cap.Terrain1ChunkSpace0Updates = stats1.BindlessCustomSpace0Updates;
            cap.Terrain16ChunkSpace0Updates = stats16.BindlessCustomSpace0Updates;
            cap.Terrain16BatchedDraws = stats16.BindlessCustomBatchedDrawCalls;
            cap.Terrain16CollapsedDraws = stats16.BindlessCustomCollapsedDraws;

            std::cout << "[INFO] " << tag << " Terrain Batching: 1chunkSpace0=" << stats1.BindlessCustomSpace0Updates
                      << " 16chunkSpace0=" << stats16.BindlessCustomSpace0Updates
                      << " BatchedCalls=" << stats16.BindlessCustomBatchedDrawCalls
                      << " CollapsedDraws=" << stats16.BindlessCustomCollapsedDraws << "\n";

            cap.Passed &= Check(stats16.BindlessCustomSpace0Updates == stats1.BindlessCustomSpace0Updates,
                                std::string(tag) + ": adding 15 terrain chunks must produce +0 space0 updates");
            cap.Passed &= Check(stats16.BindlessCustomBatchedDrawCalls >= 1u && stats16.BindlessCustomCollapsedDraws >= 15u,
                                std::string(tag) + ": expected 16 terrain chunks collapsed into 1 batched draw call");

            // Part B: Path A (same-mesh 16 instanced MaterialGraph draws) + dirty param-heap mutation
            auto cube = RHIMesh::CreateCube(1.2f);
            cap.Passed &= Check(cube != nullptr, std::string(tag) + ": CreateCube failed");
            auto makeColorWorld = [&](const glm::vec3& tint) {
                RenderWorld w{};
                RenderDirectionalLight sun{};
                sun.Direction = glm::normalize(glm::vec3(0.55f, 0.78f, 0.35f));
                sun.Color = { 1.0f, 1.0f, 1.0f };
                sun.Intensity = 3.0f;
                sun.AmbientIntensity = 0.25f;
                sun.CastsShadows = false;
                w.DirectionalLight = sun;

                for (uint32_t idx = 0u; idx < 16u; ++idx) {
                    RenderMeshRecord rec{};
                    rec.NativeMesh = cube;
                    rec.NativeView = cube->CaptureView();
                    RenderMeshInstance inst{};
                    inst.EntityID = 6000u + idx;
                    inst.StableUUID = 6000ull + idx;
                    const float gx = static_cast<float>(idx % 4u) * 2.2f - 3.3f;
                    const float gz = static_cast<float>(idx / 4u) * 2.2f - 3.3f;
                    inst.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(gx, 0.0f, gz));
                    inst.PrevWorldTransform = inst.WorldTransform;
                    RenderMaterialRecord mat{};
                    mat.MaterialPath = "materials/M54_ColorParam.kiteasset";
                    mat.UseMaterialGraph = true;
                    mat.ContentRevision = 1ull;
                    mat.GraphOverrides = { { "TintColor", RenderGraphOverrideType::Float3, { tint.x, tint.y, tint.z, 0.0f } } };
                    w.EmplaceMeshInstance(inst, rec, mat);
                }
                return w;
            };

            PerspectiveCamera camA(50.0f, 1.0f, 0.1f, 200.0f);
            camA.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 7.5f, 10.5f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                               glm::vec3(0.0f, 7.5f, 10.5f));
            SceneRenderSettings setA = TestSupport::MakeMinimalRenderSettings();
            setA.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            setA.EnableBindlessMaterials = true;
            setA.EnableGTAO = true;
            setA.EnableShadows = false;

            const RenderWorld wGreen = makeColorWorld({ 0.15f, 0.90f, 0.20f });
            const RenderWorld wRed = makeColorWorld({ 0.92f, 0.15f, 0.15f });
            for (int f = 0; f < 2; ++f) {
                renderer.RenderWorldView(wGreen, camA, &col, &dep, setA, nullptr, {}, f == 0);
            }
            cap.Passed &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() && readback(cap.PathAPx),
                                std::string(tag) + ": Path A green render failed");
            const auto statsA = renderer.GetLastDrawBatchStats();
            cap.PathABatchedDraws = statsA.BindlessCustomBatchedDrawCalls;
            cap.PathACollapsedDraws = statsA.BindlessCustomCollapsedDraws;
            cap.Passed &= Check(statsA.BindlessCustomBatchedDrawCalls >= 1u && statsA.BindlessCustomCollapsedDraws >= 15u,
                                std::string(tag) + ": Path A must collapse 16 identical MaterialGraph meshes into 1 instanced draw");

            std::vector<uint32_t> pathARedPx;
            renderer.RenderWorldView(wRed, camA, &col, &dep, setA, nullptr, {}, false);
            cap.Passed &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() && readback(pathARedPx),
                                std::string(tag) + ": Path A red dirty-override render failed");
            const double overridePsnr = ComputePSNRRGBA8(cap.PathAPx, pathARedPx, kW, kH);
            std::cout << "[INFO] " << tag << " PathA BatchedCalls=" << statsA.BindlessCustomBatchedDrawCalls
                      << " Collapsed=" << statsA.BindlessCustomCollapsedDraws
                      << " DirtyOverrideDiffPSNR=" << overridePsnr << " dB\n";
            cap.Passed &= Check(overridePsnr < 35.0,
                                std::string(tag) + ": MaterialGraph scalar override must update param-heap visibly within 1 frame");
        }

        terrainDll.Unload();
        session.Stop();
    }
    EngineSubsystemRegistry::Get().ShutdownAll();

    const uint64_t valErrors = GetRHIValidationErrorCount() - valStart;
    cap.Passed &= Check(valErrors == 0ull,
                        std::string(tag) + ": Expected 0 RHI/NRI validation errors (got " + std::to_string(valErrors) + ")");
    return cap;
}

bool RunGPUParity() {
    bool ok = true;
    const auto dx12 = RunBackendGPU(RHIType::Direct3D12, "Direct3D12");
    const auto vk = RunBackendGPU(RHIType::Vulkan, "Vulkan");
    ok &= Check(dx12.Executed && vk.Executed, "Both D3D12 and Vulkan headless devices must execute M54 Wave 2 GPU parity tests");
    ok &= dx12.Passed;
    ok &= vk.Passed;

    if (dx12.Executed && vk.Executed && dx12.Passed && vk.Passed) {
        const double terrainPsnr = ComputePSNRRGBA8(dx12.Terrain16Px, vk.Terrain16Px, 256u, 256u);
        const double pathAPsnr = ComputePSNRRGBA8(dx12.PathAPx, vk.PathAPx, 256u, 256u);
        std::cout << "[PARITY] D3D12 <-> Vulkan M54 Wave 2 PSNR: Terrain16=" << terrainPsnr
                  << " dB, PathAInstanced=" << pathAPsnr << " dB\n";
        ok &= Check(terrainPsnr >= 45.0, "16-chunk M_TerrainSplat D3D12 <-> Vulkan parity PSNR must be >= 45 dB");
        ok &= Check(pathAPsnr >= 45.0, "Path A 16-instance MaterialGraph D3D12 <-> Vulkan parity PSNR must be >= 45 dB");
    }
    return ok;
}

bool RunSandboxBenchmark(const std::filesystem::path& outJsonPath, bool enableValidation) {
    bool ok = true;
    const std::filesystem::path srcRoot = std::filesystem::path(KITE_SOURCE_DIR);
    const std::filesystem::path sandboxContent = srcRoot / "Samples/Sandbox/Content";
    const std::filesystem::path sandboxScene = sandboxContent / "scenes/Test.kitescene";
    if (!Check(std::filesystem::exists(sandboxScene), "Missing Samples/Sandbox/Content/scenes/Test.kitescene")) {
        return false;
    }

    RHIShaderLibrary::Get().SetShaderRootDirectory(srcRoot / "Engine/Resources/Shaders");
    auto& device = RHIDevice::Get();
    RHIDeviceDesc devDesc{};
    devDesc.PreferredBackend = RHIType::Direct3D12;
    devDesc.AllowFallback = false;
    devDesc.Headless = true;
    devDesc.EnableValidation = enableValidation;
    if (!Check(device.Init(devDesc), "Sandbox benchmark: D3D12 RHIDevice::Init failed")) {
        return false;
    }
    struct DevGuard {
        ~DevGuard() {
            RHIBindlessRegistry::Get().Shutdown();
            RHIPipelineCache::Get().Clear();
            RHIDevice::Get().Shutdown();
            if (RHIShaderCompiler::Get().IsInitialized()) RHIShaderCompiler::Get().Shutdown();
        }
    } devGuard;

    const uint64_t valStart = GetRHIValidationErrorCount();
    ScopedAssetDir assetGuard(sandboxContent);

    RegisterCoreEngineSubsystems();
    std::string initErr;
    if (!Check(EngineSubsystemRegistry::Get().InitAll(&initErr), "Sandbox benchmark InitAll: " + initErr)) {
        return false;
    }

    double avgPrepQueueMs = 0.0;
    double avgDescUpdateMs = 0.0;
    double avgDescCalls = 0.0;
    double avgNormalCpuMs = 0.0;
    double avgNormalGpuMs = 0.0;
    double avgOpaqueGpuMs = 0.0;
    uint32_t steadySpace0Updates = 0u;
    uint32_t steadyBatchedCalls = 0u;
    uint32_t steadyCollapsedDraws = 0u;

    {
        PluginRuntime::RegistrationRegistry reg;
        PluginServiceSession session(reg);
        std::string bindErr;
        ok &= Check(session.Bind(bindErr), "Sandbox benchmark session.Bind: " + bindErr);
        LoadedTerrainDll terrainDll;
        ok &= Check(terrainDll.Load(KITE_TEST_TERRAIN_RUNTIME_DLL_PATH, KiteRuntimeHost_SdkFingerprint(), session, reg),
                    "Sandbox benchmark load TerrainRuntime");

        {
            constexpr uint32_t kW = 1103u, kH = 579u;
        RHITexture col, dep;
        auto colDesc = RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "M54BenchCol");
        colDesc.Usage = colDesc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        ok &= Check(col.Init(colDesc) && dep.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "M54BenchDep")),
                    "Sandbox benchmark targets failed");

        RHISceneRenderer renderer;
        ok &= Check(renderer.Init(device, true), "Sandbox benchmark RHISceneRenderer::Init failed");
        struct RenGuard {
            RHIDevice* Dev;
            RHISceneRenderer* Ren;
            ~RenGuard() { Dev->WaitIdle(); Ren->Shutdown(); }
        } renGuard{ &device, &renderer };

        PhysicsScene phys{};
        Scene scene;
        ok &= Check(SceneSerializer(&scene).Deserialize(sandboxScene), "Deserialize Test.kitescene failed");
        scene.OnRuntimeStart(&phys);
        session.Drain();
        scene.OnUpdateRuntime(0.016f, &phys);
        session.Drain();

        RenderWorld rw = ExtractRenderWorld(scene);
        ok &= Check(ResolveRenderWorldResources(rw), "Sandbox benchmark ResolveRenderWorldResources failed");

        PerspectiveCamera cam(52.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 1000.0f);
        cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 20.0f, 52.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 20.0f, 52.0f));
        SceneRenderSettings settings = TestSupport::MakeMinimalRenderSettings();
        settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        settings.EnableBindlessMaterials = true;
        settings.EnableGTAO = true;
        settings.EnableShadows = false;

#if KITE_ENABLE_PROFILER
        ProfilerSession::Get().SetEnabled(false);
        ProfilerSession::Get().EndFrame();
        ProfilerSession::Get().ClearHistory();
#endif
        for (int f = 0; f < 6; ++f) {
            renderer.RenderWorldView(rw, cam, &col, &dep, settings, nullptr, {}, f == 0);
        }
        device.WaitIdle();
        renderer.ConsumeReadyGPUTimestamps();

        constexpr int kFrames = 60;
#if KITE_ENABLE_PROFILER
        ProfilerSession::Get().EndFrame();
        ProfilerSession::Get().ClearHistory();
        ProfilerSession::Get().SetEnabled(true);
        ProfilerSession::Get().SetPaused(false);
#endif
        double sumNormalGpu = 0.0;
        double sumOpaqueGpu = 0.0;
        uint32_t gpuSamples = 0u;
        const auto benchStart = std::chrono::steady_clock::now();
        for (int f = 0; f < kFrames; ++f) {
#if KITE_ENABLE_PROFILER
            KITE_PROFILE_FRAME(static_cast<uint64_t>(f + 1));
#endif
            renderer.RenderWorldView(rw, cam, &col, &dep, settings, nullptr, {}, false);
#if KITE_ENABLE_PROFILER
            ProfilerSession::Get().EndFrame();
#endif
            device.WaitIdle();
            renderer.ConsumeReadyGPUTimestamps();
            if (renderer.IsLastGPUTimestampValid()) {
                for (const auto& pass : renderer.GetLastGPUTimingFrame().Passes) {
                    if (pass.Name == "SurfaceNormalPrepass" || pass.Name == "SurfaceNormal" || pass.Name == "SurfaceNormals") {
                        sumNormalGpu += pass.Milliseconds;
                    } else if (pass.Name == "OpaqueAndSky") {
                        sumOpaqueGpu += pass.Milliseconds;
                    }
                }
                ++gpuSamples;
            }
            const auto stats = renderer.GetLastDrawBatchStats();
            steadySpace0Updates = stats.BindlessCustomSpace0Updates;
            steadyBatchedCalls = stats.BindlessCustomBatchedDrawCalls;
            steadyCollapsedDraws = stats.BindlessCustomCollapsedDraws;
        }
        const double benchWallMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - benchStart).count();
        std::cout << "[BENCH-DBG] frames=" << kFrames << " wallTotalMs=" << benchWallMs
                  << " avgWallMs=" << (benchWallMs / static_cast<double>(kFrames))
                  << " gpuSamples=" << gpuSamples << "\n";
        if (gpuSamples > 0u) {
            avgNormalGpuMs = sumNormalGpu / static_cast<double>(gpuSamples);
            avgOpaqueGpuMs = sumOpaqueGpu / static_cast<double>(gpuSamples);
        }

#if KITE_ENABLE_PROFILER
        const auto recent = ProfilerSession::Get().GetRecentFrames(static_cast<size_t>(kFrames));
        ProfilerSession::Get().SetEnabled(false);
        double sumPrep = 0.0;
        double sumDesc = 0.0;
        uint64_t sumPrepCalls = 0ull;
        uint64_t sumDescCalls = 0ull;
        double sumNormalCpu = 0.0;
        size_t normalCpuSamples = 0u;
        size_t counted = 0u;
        for (const auto& rec : recent) {
            ++counted;
            for (const auto& sc : rec.Scopes) {
                if (!sc.Name) continue;
                const std::string_view sv(sc.Name);
                if (sv == "DrawList::PrepareQueueResources") {
                    sumPrep += static_cast<double>(sc.DurationNs) * 1e-6;
                    ++sumPrepCalls;
                } else if (sv == "RHI::DescriptorUpdate") {
                    sumDesc += static_cast<double>(sc.DurationNs) * 1e-6;
                    ++sumDescCalls;
                }
            }
            if (rec.HasGPUTiming) {
                bool hadNormal = false;
                for (const auto& pass : rec.GPUTiming.Passes) {
                    if (pass.Name == "SurfaceNormalPrepass" || pass.Name == "SurfaceNormal") {
                        sumNormalCpu += pass.CPUTimeMs;
                        hadNormal = true;
                    }
                }
                if (hadNormal) ++normalCpuSamples;
            }
        }
        std::cout << "[BENCH-DBG] recentCount=" << counted << " sumPrep=" << sumPrep
                  << " sumPrepCalls=" << sumPrepCalls << " sumDesc=" << sumDesc
                  << " sumDescCalls=" << sumDescCalls << " normalCpuSamples=" << normalCpuSamples << "\n";
        if (counted > 0u) {
            avgPrepQueueMs = sumPrep / static_cast<double>(counted);
            avgDescUpdateMs = sumDesc / static_cast<double>(counted);
            avgDescCalls = static_cast<double>(sumDescCalls) / static_cast<double>(counted);
        }
        if (normalCpuSamples > 0u) {
            avgNormalCpuMs = sumNormalCpu / static_cast<double>(normalCpuSamples);
        }
        ProfilerSession::Get().ClearHistory();
#endif
        scene.OnRuntimeStop();
        }
        terrainDll.Unload();
        session.Stop();
    }
    EngineSubsystemRegistry::Get().ShutdownAll();

    const uint64_t valErrors = GetRHIValidationErrorCount() - valStart;
    ok &= Check(valErrors == 0ull, "Sandbox benchmark expected 0 NRI errors");
    ok &= Check(avgPrepQueueMs <= 0.55, "DrawList::PrepareQueueResources must be <= 0.55 ms");
    ok &= Check(avgNormalCpuMs <= 0.55, "SurfaceNormal prep CPU must be <= 0.55 ms");

    if (!outJsonPath.empty()) {
        std::ostringstream js;
        js << std::fixed << std::setprecision(4);
        js << "{\n"
           << "  \"milestone\": \"M54\",\n"
           << "  \"phase\": 83,\n"
           << "  \"wave\": \"Wave2\",\n"
           << "  \"scene\": \"Samples/Sandbox/Content/scenes/Test.kitescene\",\n"
           << "  \"backend\": \"Direct3D 12\",\n"
           << "  \"resolution\": \"1103x579\",\n"
           << "  \"frames\": 60,\n"
           << "  \"nri_validation_errors\": " << valErrors << ",\n"
           << "  \"metrics\": {\n"
           << "    \"drawlist_prepare_queue_ms\": " << avgPrepQueueMs << ",\n"
           << "    \"rhi_descriptor_update_ms\": " << avgDescUpdateMs << ",\n"
           << "    \"rhi_descriptor_update_calls\": " << avgDescCalls << ",\n"
           << "    \"surface_normals_cpu_ms\": " << avgNormalCpuMs << ",\n"
           << "    \"surface_normals_gpu_ms\": " << avgNormalGpuMs << ",\n"
           << "    \"opaque_and_sky_gpu_ms\": " << avgOpaqueGpuMs << ",\n"
           << "    \"bindless_custom_space0_updates\": " << steadySpace0Updates << ",\n"
           << "    \"bindless_custom_batched_draw_calls\": " << steadyBatchedCalls << ",\n"
           << "    \"bindless_custom_collapsed_draws\": " << steadyCollapsedDraws << "\n"
           << "  }\n"
           << "}\n";
        ok &= Check(WriteTextFile(outJsonPath, js.str()), "Failed writing Wave 2 benchmark JSON");
    }

    std::cout << "[BENCH] PrepareQueueMs=" << avgPrepQueueMs
              << " DescUpdateMs=" << avgDescUpdateMs
              << " DescCalls=" << avgDescCalls
              << " SurfaceNormalCPU=" << avgNormalCpuMs
              << " Space0Updates=" << steadySpace0Updates
              << " BatchedCalls=" << steadyBatchedCalls
              << " CollapsedDraws=" << steadyCollapsedDraws
              << " NRIValErr=" << valErrors << "\n";
    return ok;
}

} // namespace

int main(int argc, char** argv) {
    bool cpuOnly = false;
    bool runGpu = false;
    bool runBenchmark = false;
    bool enableValidation = true;
    std::filesystem::path outPath;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--cpu-only") {
            cpuOnly = true;
        } else if (arg == "--gpu") {
            runGpu = true;
        } else if (arg == "--benchmark") {
            runBenchmark = true;
        } else if (arg == "--no-validation") {
            enableValidation = false;
        } else if (arg == "--out" && i + 1 < argc) {
            outPath = argv[++i];
        }
    }

    bool ok = true;
    if (runBenchmark) {
        ok &= RunSandboxBenchmark(outPath, enableValidation);
    } else if (runGpu) {
        ok &= RunGPUParity();
    } else {
        (void)cpuOnly;
        ok &= RunCPUContracts();
    }

    std::cout << (ok ? "[PASS]" : "[FAIL]") << " KiteM54BindlessMaterialAndTerrainTests\n";
    return ok ? 0 : 1;
}
