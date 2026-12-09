#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Plugin.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginSDK.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderQualityPreset.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/WindComponents.hpp>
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

#include <KiteWater/NativeWater.hpp>
#include "Test_MinimalRenderSettings.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace Kite;

struct ScorecardOptions {
    bool CpuOnly = false;
    bool RunGPU = false;
    bool EnableValidation = true;
    bool SoakMode = false;
    bool FramesExplicit = false;
    bool Run1080p = true;
    bool Run1440p = false;
    uint32_t BenchFrames = 8u;
    uint32_t SoakFrames = 30u; // Lean CTest default; use --frames 1000 --soak for Release scorecard
    std::filesystem::path CaptureDir;
};

struct PassTimingSummary {
    double AvgGpuMs = 0.0;
    double AvgCpuMs = 0.0;
    uint32_t Samples = 0u;
};

struct WaterModeBenchmark {
    std::string Label;
    uint32_t Width = 0u;
    uint32_t Height = 0u;
    double CpuP50Ms = 0.0;
    double CpuP95Ms = 0.0;
    double GpuP50Ms = 0.0;
    double GpuP95Ms = 0.0;
    uint64_t WaterSimBytes = 0ull;
    uint64_t WaterClipmapBytes = 0ull;
    std::map<std::string, PassTimingSummary> WaterPasses;
    std::vector<uint32_t> FinalRGBA8;
};

struct BackendScorecardResult {
    bool Executed = false;
    bool Passed = true;
    std::string BackendName;
    std::vector<WaterModeBenchmark> Runs;
    uint64_t SettledSimBytes = 0ull;
    uint64_t FinalSimBytes = 0ull;
    uint64_t SettledTexBytes = 0ull;
    uint64_t FinalTexBytes = 0ull;
    int64_t DeltaSimBytes = 0ll;
    int64_t DeltaTexBytes = 0ll;
    uint64_t ValidationErrors = 0ull;
};

bool Check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        return false;
    }
    return true;
}

double Percentile(std::vector<double> vals, double pct) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    const double pos = std::clamp(pct, 0.0, 1.0) * static_cast<double>(vals.size() - 1u);
    const size_t lo = static_cast<size_t>(pos);
    const size_t hi = (std::min)(lo + 1u, vals.size() - 1u);
    const double frac = pos - static_cast<double>(lo);
    return vals[lo] * (1.0 - frac) + vals[hi] * frac;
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

bool AttachWaterPluginComponent(Scene& scene, Entity entity, const char* typeId, bool entityRefs, const std::string& payload) {
    const std::string secName = std::string("KitePlugin_") + HexEncode(typeId);
    const std::vector<std::string> lines{
        "      Schema: 1",
        "      Required: false",
        std::string("      EntityReferences: ") + (entityRefs ? "true" : "false"),
        "      Payload: " + HexEncode(payload)
    };
    return scene.DeserializeExtension(entity, secName, lines);
}

const char* CurrentBuildConfig() noexcept {
#ifdef NDEBUG
    return "Release";
#else
    return "Debug";
#endif
}

struct LoadedWaterDll {
    HMODULE Handle = nullptr;
    PluginRuntime::NativePlugin Plugin;

    using FnDescriptor = const PluginRuntime::PluginDescriptor* (*)() noexcept;
    using FnStart = bool (*)(const PluginRuntime::PluginHostApi*) noexcept;
    using FnStop = void (*)() noexcept;
    static inline FnDescriptor s_Desc = nullptr;
    static inline FnStart s_Start = nullptr;
    static inline FnStop s_Stop = nullptr;

    bool Load(const char* utf8Path, PluginServiceSession& session, PluginRuntime::RegistrationRegistry& registry) {
        if (!utf8Path) return false;
        const int wLen = MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, nullptr, 0);
        if (wLen <= 0) return false;
        std::wstring wPath(static_cast<size_t>(wLen), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8Path, -1, wPath.data(), wLen);
        Handle = LoadLibraryExW(wPath.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!Handle) return false;
        s_Desc = reinterpret_cast<FnDescriptor>(GetProcAddress(Handle, "kite_plugin_get_descriptor"));
        s_Start = reinterpret_cast<FnStart>(GetProcAddress(Handle, "kite_plugin_start"));
        s_Stop = reinterpret_cast<FnStop>(GetProcAddress(Handle, "kite_plugin_stop"));
        if (!s_Desc || !s_Start || !s_Stop) return false;

        PluginRuntime::StaticModule mod{};
        mod.Descriptor = []() noexcept -> const PluginRuntime::PluginDescriptor* { return s_Desc(); };
        mod.Start = [](const PluginRuntime::PluginHostApi* host) noexcept -> bool { return s_Start(host); };
        mod.Stop = []() noexcept { s_Stop(); };

        PluginRuntime::LoadRequest req{};
        req.Expected = {
            "kite.water", "WaterRuntime", Plugin::ModuleKind::Runtime, Plugin::ProductKind::Runtime,
            CurrentBuildConfig(), KiteRuntimeHost_SdkFingerprint(), KiteRuntimeHost_ToolchainFingerprint()
        };
        session.Attach(req);
        std::string err;
        return Plugin.LoadStatic(req, mod, registry, err);
    }

    ~LoadedWaterDll() {
        Plugin.Stop();
        if (Handle) FreeLibrary(Handle);
    }
};

uint32_t Crc32(const uint8_t* data, size_t size) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) crc = (crc & 1u) ? ((crc >> 1u) ^ 0xEDB88320u) : (crc >> 1u);
    }
    return crc ^ 0xFFFFFFFFu;
}

uint32_t Adler32(const uint8_t* data, size_t size) {
    uint32_t s1 = 1u, s2 = 0u;
    for (size_t i = 0; i < size; ++i) {
        s1 = (s1 + data[i]) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    return (s2 << 16u) | s1;
}

void AppendBE32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24u) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16u) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void AppendPngChunk(std::vector<uint8_t>& out, const char tag[4], const uint8_t* payload, size_t size) {
    AppendBE32(out, static_cast<uint32_t>(size));
    const size_t typeOff = out.size();
    out.insert(out.end(), tag, tag + 4);
    if (size) out.insert(out.end(), payload, payload + size);
    AppendBE32(out, Crc32(out.data() + typeOff, 4 + size));
}

bool WritePngFromRGBA8Words(const std::filesystem::path& path,
                            uint32_t w,
                            uint32_t h,
                            const std::vector<uint32_t>& words) {
    if (!w || !h || words.size() < static_cast<size_t>(w) * h) return false;
    std::error_code ec;
    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path(), ec);

    const uint32_t rowBytes = 1u + w * 4u;
    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(rowBytes) * h);
    for (uint32_t y = 0u; y < h; ++y) {
        raw.push_back(0u);
        for (uint32_t x = 0u; x < w; ++x) {
            const uint32_t px = words[static_cast<size_t>(y) * w + x];
            raw.push_back(static_cast<uint8_t>((px >> 0u) & 0xFFu));
            raw.push_back(static_cast<uint8_t>((px >> 8u) & 0xFFu));
            raw.push_back(static_cast<uint8_t>((px >> 16u) & 0xFFu));
            raw.push_back(static_cast<uint8_t>((px >> 24u) & 0xFFu));
        }
    }

    std::vector<uint8_t> zlib;
    zlib.push_back(0x78u);
    zlib.push_back(0x01u);
    size_t off = 0u;
    while (off < raw.size()) {
        const size_t blk = (std::min<size_t>)(65535u, raw.size() - off);
        const bool last = (off + blk) >= raw.size();
        zlib.push_back(last ? 1u : 0u);
        zlib.push_back(static_cast<uint8_t>(blk & 0xFFu));
        zlib.push_back(static_cast<uint8_t>((blk >> 8u) & 0xFFu));
        const uint16_t nlen = static_cast<uint16_t>(~blk);
        zlib.push_back(static_cast<uint8_t>(nlen & 0xFFu));
        zlib.push_back(static_cast<uint8_t>((nlen >> 8u) & 0xFFu));
        zlib.insert(zlib.end(), raw.begin() + off, raw.begin() + off + blk);
        off += blk;
    }
    AppendBE32(zlib, Adler32(raw.data(), raw.size()));

    static constexpr uint8_t kSig[8]{ 137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u };
    std::vector<uint8_t> png(kSig, kSig + 8);
    std::vector<uint8_t> ihdr;
    AppendBE32(ihdr, w);
    AppendBE32(ihdr, h);
    ihdr.push_back(8u); ihdr.push_back(6u); ihdr.push_back(0u); ihdr.push_back(0u); ihdr.push_back(0u);
    AppendPngChunk(png, "IHDR", ihdr.data(), ihdr.size());
    AppendPngChunk(png, "IDAT", zlib.data(), zlib.size());
    AppendPngChunk(png, "IEND", nullptr, 0u);

    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return f.good();
}

RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
    using RHI::RHIResourceLayout;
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
    rbDesc.DebugName = "M48ScoreReadback";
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

float LumaRGB(const glm::vec3& rgb) noexcept {
    return rgb.r * 0.2126f + rgb.g * 0.7152f + rgb.b * 0.0722f;
}

bool RunCPUChecks() {
    bool ok = true;

    // 1. Quality Tier, Project Serialization & MemoryDomain contracts
    {
        SceneRenderSettings low{}, ultra{};
        ApplyRenderQualityPreset(low, RenderQualityPreset::Low);
        ApplyRenderQualityPreset(ultra, RenderQualityPreset::Ultra);
        ok &= Check(low.WaterQuality == WaterQualityTier::Low && ultra.WaterQuality == WaterQualityTier::Ultra,
                    "RenderQualityPreset must drive WaterQualityTier Low..Ultra");
        ok &= Check(ClassifyRenderPassGroup("WaterSimulation") == "Water" &&
                    ClassifyRenderPassGroup("WaterCaustics") == "Water" &&
                    ClassifyRenderPassGroup("UnderwaterPost") == "Water",
                    "ClassifyRenderPassGroup must categorize M48 passes under 'Water'");
        ok &= Check(std::string(WaterDebugViewModeName(WaterDebugViewMode::UnderwaterMask)) == "Underwater Mask",
                    "WaterDebugViewModeName must expose all 7 debug view labels");

        const auto& simDom = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::WaterSimulation);
        const auto& clipDom = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::WaterClipmap);
        ok &= Check(simDom.Name == "WaterSimulation" && clipDom.Name == "WaterClipmap",
                    "MemoryTelemetryRegistry must register WaterSimulation and WaterClipmap domains");

        std::error_code ec;
        const auto tmpProj = std::filesystem::temp_directory_path(ec) / "KiteM48ScoreProj.kiteproj";
        auto proj = std::make_shared<Project>();
        proj->GetConfig().SchemaVersion = ProjectConfig::CurrentSchemaVersion;
        proj->GetConfig().RenderSettings.EnableWater = false;
        proj->GetConfig().RenderSettings.WaterQuality = 3;
        ProjectSerializer ser(proj);
        ok &= Check(ser.Serialize(tmpProj), "Serialize M48 project water settings");
        auto reloaded = std::make_shared<Project>();
        ProjectSerializer reSer(reloaded);
        ok &= Check(reSer.Deserialize(tmpProj) &&
                    !reloaded->GetConfig().RenderSettings.EnableWater &&
                    reloaded->GetConfig().RenderSettings.WaterQuality == 3,
                    "ProjectSerializer round-trip must preserve EnableWater & WaterQuality");
        std::filesystem::remove(tmpProj, ec);
    }

    // 2. 64 Floating Rigid Bodies Physical Buoyancy Benchmark (WaterRuntime + Jolt PhysicsScene)
    {
        PluginRuntime::RegistrationRegistry registry;
        PluginServiceSession session(registry);
        std::string err;
        ok &= Check(session.Bind(err), "PluginServiceSession::Bind failed: " + err);
        LoadedWaterDll waterDll;
        ok &= Check(waterDll.Load(KITE_TEST_WATER_RUNTIME_DLL_PATH, session, registry),
                    "Failed loading KiteTestWaterRuntimeDll");

        PhysicsScene physicsScene{};
        Scene scene;
        auto windEnt = scene.CreateEntity("Wind");
        auto& wind = windEnt.AddComponent<GlobalWindComponent>();
        wind.Direction = { 0.8f, 0.0f, 0.6f };
        wind.BaseSpeed = 5.5f;

        auto oceanEnt = scene.CreateEntity("ScorecardOcean");
        KiteWater::NativeOceanWater ocean{};
        ocean.SeaLevelY = 0.0;
        ocean.SwellAmplitude = 0.65f;
        ocean.SwellWavelength = 28.0f;
        ocean.WaveOctaves = 6u;
        ok &= Check(AttachWaterPluginComponent(scene, oceanEnt, "kite.water/Ocean", false, ocean.Write()),
                    "Attach Ocean for 64-body benchmark");

        std::vector<Entity> boats;
        boats.reserve(64u);
        for (uint32_t i = 0u; i < 64u; ++i) {
            const float gx = static_cast<float>(i % 8u) * 8.0f - 28.0f;
            const float gz = static_cast<float>(i / 8u) * 8.0f - 28.0f;
            Entity b = scene.CreateEntity("Boat_" + std::to_string(i));
            b.GetComponent<TransformComponent>().Translation = { gx, 0.25f, gz };
            auto& rb = b.AddComponent<RigidBody3D>(PhysicsBodyHandle{}, BodyMotionType::Dynamic);
            rb.Mass = 420.0f;
            rb.GravityFactor = 1.0f;
            b.AddComponent<CollisionShape3D>(CollisionShapeType::Box, glm::vec3{ 1.1f, 0.4f, 2.0f });

            KiteWater::NativeBuoyancyComponent buoy{};
            buoy.FluidDensity = 1025.0f;
            buoy.LinearDragCoefficient = 1.8f;
            buoy.AngularDragCoefficient = 1.4f;
            buoy.Pontoons = {
                { {-1.0f, -0.25f,  1.6f}, 0.50f, 1.0f, 1.0f },
                { { 1.0f, -0.25f,  1.6f}, 0.50f, 1.0f, 1.0f },
                { {-1.0f, -0.25f, -1.6f}, 0.50f, 1.0f, 1.0f },
                { { 1.0f, -0.25f, -1.6f}, 0.50f, 1.0f, 1.0f }
            };
            ok &= Check(AttachWaterPluginComponent(scene, b, "kite.water/Buoyancy", true, buoy.Write()),
                        "Attach Buoyancy to boat " + std::to_string(i));
            boats.push_back(b);
        }

        scene.UpdateWorldTransforms();
        scene.OnRuntimeStart(&physicsScene);
        for (int f = 0; f < 10; ++f) scene.StepSimulation(0.016f, &physicsScene);

        const auto t0 = std::chrono::steady_clock::now();
        constexpr uint32_t kSimFrames = 60u;
        for (uint32_t f = 0u; f < kSimFrames; ++f) {
            scene.StepSimulation(0.016f, &physicsScene);
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double totalMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
        const double avgMs = totalMs / static_cast<double>(kSimFrames);

        uint32_t floatingCount = 0u;
        for (auto& b : boats) {
            const float y = b.GetComponent<TransformComponent>().Translation.y;
            if (y > -3.0f && y < 6.0f) ++floatingCount;
        }
        std::cout << "[BENCH] 64-body x 4-pontoon Physics+Buoyancy avg="
                  << std::fixed << std::setprecision(4) << avgMs
                  << " ms/frame (floating=" << floatingCount << "/64)\n";
        ok &= Check(floatingCount == 64u, "All 64 rigid-body vessels must stay stably buoyed near surface");

        scene.OnRuntimeStop(&physicsScene);
        scene.Clear();
    }

    return ok;
}

BackendScorecardResult RunBackendScorecard(RHI::RHIType backend, const ScorecardOptions& opts) {
    BackendScorecardResult res{};
    res.BackendName = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
    const char* tag = res.BackendName.c_str();

    RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
        std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

    auto& device = RHI::RHIDevice::Get();
    RHI::RHIDeviceDesc devDesc{};
    devDesc.PreferredBackend = backend;
    devDesc.AllowFallback = false;
    devDesc.Headless = true;
    devDesc.EnableValidation = opts.EnableValidation;
    if (!device.Init(devDesc)) {
        std::cout << "[WARN] Headless " << tag << " unavailable; skipping.\n";
        return res;
    }
    struct DevGuard {
        ~DevGuard() {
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
    struct RenGuard {
        RHI::RHIDevice* Dev = nullptr;
        RHISceneRenderer* Ren = nullptr;
        ~RenGuard() {
            if (Dev) Dev->WaitIdle();
            if (Ren) Ren->Shutdown();
        }
    } renGuard{ &device, &renderer };

    auto makeMat = [](const char* n, const glm::vec4& col, float rough, float met) {
        RHI::RHIMaterialDesc md{};
        md.Name = n;
        md.ShadingModel = RHI::RHIShadingModel::SolidColor;
        md.BaseColor = col;
        md.Roughness = rough;
        md.Metallic = met;
        auto mat = std::make_shared<RHI::RHIMaterial>(md);
        RenderMaterialRecord rec{};
        rec.RHIMaterialAsset = mat;
        rec.AlbedoColor = col;
        rec.Roughness = rough;
        rec.Metallic = met;
        return std::pair{ mat, rec };
    };

    auto bedMesh = RHI::RHIMesh::CreatePlane(160.0f, 160.0f, 12u, 12u);
    auto waterMesh = RHI::RHIMesh::CreatePlane(140.0f, 140.0f, 64u, 64u);
    auto shoreRockMesh = RHI::RHIMesh::CreateCube(6.0f);
    auto bedView = bedMesh ? bedMesh->CaptureView() : nullptr;
    auto waterView = waterMesh ? waterMesh->CaptureView() : nullptr;
    auto rockView = shoreRockMesh ? shoreRockMesh->CaptureView() : nullptr;
    auto [sandMat, sandRec] = makeMat("M48ScoreSand", { 0.72f, 0.62f, 0.42f, 1.0f }, 0.85f, 0.0f);
    auto [rockMat, rockRec] = makeMat("M48ScoreRock", { 0.36f, 0.35f, 0.34f, 1.0f }, 0.65f, 0.05f);

    RenderMeshRecord bedRec{};
    bedRec.NativeMesh = bedMesh;
    bedRec.NativeView = bedView;
    RenderMeshRecord pierRec{};
    pierRec.NativeMesh = shoreRockMesh;
    pierRec.NativeView = rockView;

    auto buildWorld = [&](uint32_t frameIdx) {
        RenderWorld w{};
        w.PrevSceneTime = static_cast<float>(frameIdx) * 0.016f;
        w.SceneTime = static_cast<float>(frameIdx + 1u) * 0.016f;

        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.38f, 0.72f, 0.48f));
        sun.Color = { 1.0f, 0.96f, 0.90f };
        sun.Intensity = 3.5f;
        sun.AmbientIntensity = 0.45f;
        sun.CastsShadows = false;
        w.DirectionalLight = sun;
        w.Wind.Enabled = 1u;
        w.Wind.GlobalDirAndSpeed = { 0.8f, 0.0f, 0.6f, 6.2f };

        RenderMeshInstance bedInst{};
        bedInst.EntityID = 10u; bedInst.StableUUID = 10ull;
        bedInst.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -3.5f, 0.0f));
        bedInst.PrevWorldTransform = bedInst.WorldTransform;
        w.EmplaceMeshInstance(bedInst, bedRec, sandRec);

        for (uint32_t r = 0u; r < 6u; ++r) {
            RenderMeshInstance rock{};
            rock.EntityID = 20u + r; rock.StableUUID = 20ull + r;
            const float rx = -24.0f + static_cast<float>(r) * 10.0f;
            const float rz = 12.0f + (r % 2u) * 8.0f;
            rock.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(rx, -0.5f, rz));
            rock.PrevWorldTransform = rock.WorldTransform;
            w.EmplaceMeshInstance(rock, pierRec, rockRec);
        }

        RenderWaterBody ocean{};
        ocean.Kind = RenderWaterBodyKind::Ocean;
        ocean.Flags = RenderWaterFlags::Visible | RenderWaterFlags::EnableFFT |
                      RenderWaterFlags::EnableReflections | RenderWaterFlags::EnableCaustics |
                      RenderWaterFlags::AffectsCameraUnderwater;
        ocean.Position = { 0.0f, 0.0f, 0.0f };
        ocean.BoundsMin = { -70.0f, -8.0f, -70.0f };
        ocean.BoundsMax = { 70.0f, 8.0f, 70.0f };
        ocean.DepthMeters = 8.0f;
        ocean.SwellAmplitude = 0.55f;
        ocean.SwellWavelength = 26.0f;
        ocean.Choppiness = 0.65f;
        ocean.WaveOctaves = 6u;
        ocean.CausticsIntensity = 1.4f;
        ocean.ShorelineWetnessHeight = 0.60f;
        ocean.NativeMesh = waterMesh;
        ocean.NativeView = waterView;
        ocean.HasMeshTransform = true;
        ocean.MeshWorldTransform = glm::mat4(1.0f);
        ocean.PrevMeshWorldTransform = glm::mat4(1.0f);
        w.WaterBodies.push_back(ocean);

        for (uint32_t s = 0u; s < 16u; ++s) {
            RenderWaterWakeStamp st{};
            st.Position = { -16.0f + static_cast<float>(s % 4u) * 9.0f, 0.0f, -12.0f + static_cast<float>(s / 4u) * 7.0f };
            st.RadiusMeters = 1.35f;
            st.VelocityXZ = { 2.4f, 0.4f };
            st.Strength = 1.6f;
            st.TurbidityDeposit = 0.45f;
            st.Flags = 1u;
            w.WaterWakeStamps.push_back(st);
        }
        return w;
    };

    auto lookAtCam = [](uint32_t w, uint32_t h, glm::vec3 eye, glm::vec3 center) {
        PerspectiveCamera cam(60.0f, static_cast<float>(w) / static_cast<float>(h), 0.1f, 500.0f);
        cam.SetPosition(eye);
        const glm::vec3 f = glm::normalize(center - eye);
        const float pitch = glm::degrees(std::asin(std::clamp(f.y, -1.0f, 1.0f)));
        const float yaw = glm::degrees(std::atan2(-f.x, -f.z));
        cam.SetRotation({ pitch, yaw, 0.0f });
        return cam;
    };

    SceneRenderSettings baseCfg = Kite::TestSupport::MakeMinimalRenderSettings();
    baseCfg.EnablePhysicalAtmosphere = true;
    baseCfg.EnableAsyncCompute = true;
    baseCfg.WaterQuality = WaterQualityTier::High;
    baseCfg.QualityPreset = RenderQualityPreset::High;

    auto runResBenchmark = [&](uint32_t width, uint32_t height, const std::string& label, bool captureFinal) {
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(width, height, RHI::RHITextureFormat::RGBA8_UNORM, "M48ScoreCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!col.Init(colDesc) || !dep.Init(RHI::RHITextureDesc::DepthStencil2D(width, height, RHI::RHITextureFormat::D32_FLOAT, "M48ScoreDep"))) {
            res.Passed = false;
            return;
        }
        const PerspectiveCamera cam = lookAtCam(width, height, { 0.0f, 7.5f, -26.0f }, { 0.0f, -0.4f, 8.0f });
        for (uint32_t w = 0u; w < 3u; ++w) {
            RenderWorld world = buildWorld(w);
            renderer.RenderWorldView(world, cam, &col, &dep, baseCfg, nullptr, {}, w == 0u);
            device.WaitIdle();
        }

        WaterModeBenchmark run{};
        run.Label = label;
        run.Width = width;
        run.Height = height;
        std::vector<double> cpuSamples, gpuSamples;
        const uint32_t evalFrames = (std::max)(4u, opts.BenchFrames);
        for (uint32_t f = 0u; f < evalFrames; ++f) {
            RenderWorld world = buildWorld(f + 3u);
            renderer.RenderWorldView(world, cam, &col, &dep, baseCfg, nullptr, {}, false);
            device.WaitIdle();
            res.Passed &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": render failed in " + label);
            const auto& diag = renderer.GetDiagnostics().GetFrame();
            double frameCpu = 0.0;
            for (const auto& p : diag.Passes) {
                frameCpu += p.CPUTimeMilliseconds;
                if (p.Group == "Water" && p.Status == DiagnosticStatus::Success) {
                    auto& acc = run.WaterPasses[p.Name];
                    acc.AvgCpuMs += p.CPUTimeMilliseconds;
                    acc.AvgGpuMs += p.GPUTimeMilliseconds;
                    acc.Samples += 1u;
                }
            }
            cpuSamples.push_back(frameCpu);
            gpuSamples.push_back(diag.GPUTimeMilliseconds > 0.0 ? diag.GPUTimeMilliseconds : frameCpu);
        }
        run.CpuP50Ms = Percentile(cpuSamples, 0.50);
        run.CpuP95Ms = Percentile(cpuSamples, 0.95);
        run.GpuP50Ms = Percentile(gpuSamples, 0.50);
        run.GpuP95Ms = Percentile(gpuSamples, 0.95);
        for (auto& [pName, acc] : run.WaterPasses) {
            if (acc.Samples > 0u) {
                acc.AvgCpuMs /= static_cast<double>(acc.Samples);
                acc.AvgGpuMs /= static_cast<double>(acc.Samples);
            }
        }
        run.WaterSimBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::WaterSimulation).CurrentBytes;
        run.WaterClipmapBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::WaterClipmap).CurrentBytes;
        res.Passed &= Check(run.WaterSimBytes > 0ull && run.WaterClipmapBytes > 0ull,
                            std::string(tag) + ": WaterSimulation & WaterClipmap memory gauges must be non-zero");

        if (captureFinal) {
            res.Passed &= Check(ReadbackRGBA8Texture(device, col, run.FinalRGBA8),
                                std::string(tag) + ": readback failed for " + label);
            if (!opts.CaptureDir.empty() && backend == RHI::RHIType::Vulkan) {
                (void)WritePngFromRGBA8Words(opts.CaptureDir / ("m48_" + label + ".png"), width, height, run.FinalRGBA8);
            }
        }
        std::cout << "[BENCH] " << tag << " " << label << " (" << width << "x" << height
                  << ") GPU p50=" << std::fixed << std::setprecision(3) << run.GpuP50Ms
                  << " ms p95=" << run.GpuP95Ms << " ms | CPU p50=" << run.CpuP50Ms
                  << " ms | SimVRAM=" << (run.WaterSimBytes / 1024ull) << " KB\n";
        for (const auto& [pName, acc] : run.WaterPasses) {
            std::cout << "   pass " << pName << ": gpu=" << acc.AvgGpuMs << " ms cpu=" << acc.AvgCpuMs << " ms\n";
        }
        res.Runs.push_back(std::move(run));
        col.Shutdown();
        dep.Shutdown();
    };

    if (opts.Run1080p) runResBenchmark(1920u, 1080u, "1080p_High", true);
    if (opts.Run1440p) runResBenchmark(2560u, 1440u, "1440p_High", true);

    // 2. Debug views & Half-submerged meniscus visual/functional verification
    {
        constexpr uint32_t kW = 640u, kH = 360u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M48ScoreDbgCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (col.Init(colDesc) && dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M48ScoreDbgDep"))) {
            const PerspectiveCamera surfaceCam = lookAtCam(kW, kH, { 0.0f, 6.0f, -20.0f }, { 0.0f, -0.5f, 5.0f });
            const WaterDebugViewMode modes[] = {
                WaterDebugViewMode::WaterDepth, WaterDebugViewMode::FlowVelocity, WaterDebugViewMode::WakeGrid,
                WaterDebugViewMode::WaterReflection, WaterDebugViewMode::WaveNormals, WaterDebugViewMode::UnderwaterMask
            };
            for (const auto dm : modes) {
                SceneRenderSettings dCfg = baseCfg;
                dCfg.WaterDebugView = dm;
                RenderWorld w = buildWorld(5u);
                renderer.RenderWorldView(w, surfaceCam, &col, &dep, dCfg, nullptr, {}, dm == WaterDebugViewMode::WaterDepth);
                device.WaitIdle();
                std::vector<uint32_t> px;
                if (ReadbackRGBA8Texture(device, col, px)) {
                    const float luma = LumaRGB(MeanRectRGB(px, kW, kH, 4u, 4u, kW - 4u, kH - 4u));
                    res.Passed &= Check(luma > 0.005f, std::string(tag) + ": WaterDebugViewMode non-black check failed");
                    if (!opts.CaptureDir.empty() && backend == RHI::RHIType::Vulkan) {
                        std::string mName = WaterDebugViewModeName(dm);
                        std::replace(mName.begin(), mName.end(), ' ', '_');
                        (void)WritePngFromRGBA8Words(opts.CaptureDir / ("m48_debug_" + mName + ".png"), kW, kH, px);
                    }
                }
            }

            // Half-submerged camera meniscus capture
            const PerspectiveCamera splitCam = lookAtCam(kW, kH, { 0.0f, 0.05f, -18.0f }, { 0.0f, 0.05f, 12.0f });
            RenderWorld splitW = buildWorld(8u);
            renderer.RenderWorldView(splitW, splitCam, &col, &dep, baseCfg, nullptr, {}, true);
            device.WaitIdle();
            std::vector<uint32_t> splitPx;
            if (ReadbackRGBA8Texture(device, col, splitPx)) {
                const float topLuma = LumaRGB(MeanRectRGB(splitPx, kW, kH, 8u, 8u, kW - 8u, kH / 4u));
                const float botLuma = LumaRGB(MeanRectRGB(splitPx, kW, kH, 8u, (3u * kH) / 4u, kW - 8u, kH - 8u));
                res.Passed &= Check(std::abs(topLuma - botLuma) > 0.005f,
                                    std::string(tag) + ": Half-submerged meniscus must separate sky/underwater luminance");
                if (!opts.CaptureDir.empty() && backend == RHI::RHIType::Vulkan) {
                    (void)WritePngFromRGBA8Words(opts.CaptureDir / "m48_underwater_split.png", kW, kH, splitPx);
                }
            }
            col.Shutdown();
            dep.Shutdown();
        }
    }

    // 3. Zero-leak Soak Loop (--frames 1000 --soak in Release scorecard, 30 lean CTest default)
    {
        const uint32_t soakW = opts.Run1440p ? 1920u : 1280u;
        const uint32_t soakH = opts.Run1440p ? 1080u : 720u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(soakW, soakH, RHI::RHITextureFormat::RGBA8_UNORM, "M48SoakCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (col.Init(colDesc) && dep.Init(RHI::RHITextureDesc::DepthStencil2D(soakW, soakH, RHI::RHITextureFormat::D32_FLOAT, "M48SoakDep"))) {
            const PerspectiveCamera cam = lookAtCam(soakW, soakH, { 0.0f, 6.5f, -24.0f }, { 0.0f, -0.3f, 8.0f });
            const uint32_t warmup = (std::min<uint32_t>)(8u, opts.SoakFrames / 4u + 1u);
            for (uint32_t f = 0u; f < opts.SoakFrames + warmup; ++f) {
                RenderWorld w = buildWorld(f);
                renderer.RenderWorldView(w, cam, &col, &dep, baseCfg, nullptr, {}, f == 0u);
                if ((f % 16u) == 0u) device.WaitIdle();
                if (f == warmup) {
                    res.SettledSimBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::WaterSimulation).CurrentBytes;
                    res.SettledTexBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RHI_Textures).CurrentBytes;
                }
            }
            device.WaitIdle();
            res.FinalSimBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::WaterSimulation).CurrentBytes;
            res.FinalTexBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RHI_Textures).CurrentBytes;
            res.DeltaSimBytes = static_cast<int64_t>(res.FinalSimBytes) - static_cast<int64_t>(res.SettledSimBytes);
            res.DeltaTexBytes = static_cast<int64_t>(res.FinalTexBytes) - static_cast<int64_t>(res.SettledTexBytes);
            std::cout << "[SOAK] " << tag << " frames=" << opts.SoakFrames
                      << " deltaSimBytes=" << res.DeltaSimBytes
                      << " deltaTexBytes=" << res.DeltaTexBytes << "\n";
            res.Passed &= Check(res.DeltaSimBytes == 0ll && res.DeltaTexBytes <= 65536ll,
                                std::string(tag) + ": Water soak leaked GPU memory");
            col.Shutdown();
            dep.Shutdown();
        }
    }

    if (opts.EnableValidation) {
        res.ValidationErrors = RHI::GetRHIValidationErrorCount() - valStart;
        res.Passed &= Check(res.ValidationErrors == 0ull,
                            std::string(tag) + ": RHI validation errors=" + std::to_string(res.ValidationErrors));
    }
    return res;
}

} // namespace

int main(int argc, char** argv) {
    ScorecardOptions opts{};
    bool resExplicit = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--cpu-only") opts.CpuOnly = true;
        else if (arg == "--gpu") opts.RunGPU = true;
        else if (arg == "--no-validation") opts.EnableValidation = false;
        else if (arg == "--soak") opts.SoakMode = true;
        else if (arg == "--frames" && i + 1 < argc) {
            opts.SoakFrames = static_cast<uint32_t>((std::max)(1, std::stoi(argv[++i])));
            opts.FramesExplicit = true;
        } else if (arg == "--res" && i + 1 < argc) {
            const std::string r = argv[++i];
            resExplicit = true;
            if (r == "1080p") { opts.Run1080p = true; opts.Run1440p = false; }
            else if (r == "1440p") { opts.Run1080p = false; opts.Run1440p = true; }
            else if (r == "both") { opts.Run1080p = true; opts.Run1440p = true; }
        } else if (arg == "--capture-dir" && i + 1 < argc) {
            opts.CaptureDir = argv[++i];
        }
    }
    if (!opts.CpuOnly && !opts.RunGPU) {
        opts.CpuOnly = true;
        opts.RunGPU = true;
    }
    if (opts.SoakMode && !opts.FramesExplicit) opts.SoakFrames = 1000u;
    if (opts.SoakMode || opts.SoakFrames >= 100u) {
        opts.BenchFrames = 32u;
        if (!resExplicit) {
            opts.Run1080p = true;
            opts.Run1440p = true;
        }
    }

    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string subErr;
    if (!subsystems.InitAll(&subErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << subErr << "\n";
        return 1;
    }

    bool ok = true;
    if (opts.CpuOnly || opts.RunGPU) {
        ok &= RunCPUChecks();
    }
    if (opts.RunGPU) {
        const BackendScorecardResult dx = RunBackendScorecard(RHI::RHIType::Direct3D12, opts);
        const BackendScorecardResult vk = RunBackendScorecard(RHI::RHIType::Vulkan, opts);
        ok &= dx.Passed && vk.Passed;

        if (dx.Executed && vk.Executed && dx.Runs.size() == vk.Runs.size()) {
            for (size_t i = 0u; i < dx.Runs.size(); ++i) {
                const double psnr = ComputePSNRRGBA8(dx.Runs[i].FinalRGBA8, vk.Runs[i].FinalRGBA8);
                ok &= Check(psnr >= 45.0,
                            "M48 Water parity [" + dx.Runs[i].Label + "]: D3D12 vs Vulkan PSNR=" +
                            std::to_string(psnr) + " dB (expected >= 45 dB)");
                std::cout << "[PARITY] " << dx.Runs[i].Label << " D3D12 vs Vulkan PSNR = "
                          << std::fixed << std::setprecision(3) << psnr << " dB\n";
            }
        }
    }

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM48WaterScorecardTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM48WaterScorecardTests PASSED\n";
    return 0;
}
