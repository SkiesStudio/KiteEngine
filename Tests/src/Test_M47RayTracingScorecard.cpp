#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/GIService.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RayTracingASManager.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderQualityPreset.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIAccelerationStructure.hpp>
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

#include "Test_MinimalRenderSettings.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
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
        uint32_t SoakFrames = 30u; // Lean CTest default; use --frames 1000 --soak for Release scorecard
    };

    struct PassTimingSummary {
        std::string Name;
        double AvgMs = 0.0;
        uint32_t Samples = 0u;
    };

    struct ModeBenchmarkResult {
        std::string ModeLabel;
        uint32_t Width = 0u;
        uint32_t Height = 0u;
        uint32_t EvalFrames = 0u;
        double CpuP50Ms = 0.0;
        double CpuP95Ms = 0.0;
        double GpuP50Ms = 0.0;
        double GpuP95Ms = 0.0;
        double ASBuildMs = 0.0;
        double RTShadowsMs = 0.0;
        double RTReflectionsMs = 0.0;
        double DDGIMs = 0.0;
        double SVGFMs = 0.0;
        uint32_t TLASInstances = 0u;
        uint32_t StaticBLASCount = 0u;
        uint64_t BLASMemoryBytes = 0u;
        uint64_t TLASMemoryBytes = 0u;
        uint64_t ScratchMemoryBytes = 0u;
        std::vector<uint32_t> FinalRGBA8;
    };

    struct BackendScorecardResult {
        bool Executed = false;
        bool Passed = true;
        std::string BackendName;
        std::vector<ModeBenchmarkResult> Runs;
        uint64_t SoakSettledASBytes = 0u;
        uint64_t SoakFinalASBytes = 0u;
        int64_t SoakDeltaBytes = 0;
        uint32_t PendingCompactionsEnd = 0u;
        uint64_t ValidationErrors = 0u;
    };

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    double Percentile(std::vector<double> values, double pct) {
        if (values.empty()) return 0.0;
        std::sort(values.begin(), values.end());
        const double pos = std::clamp(pct, 0.0, 1.0) * static_cast<double>(values.size() - 1u);
        const size_t lo = static_cast<size_t>(pos);
        const size_t hi = std::min(lo + 1u, values.size() - 1u);
        const double frac = pos - static_cast<double>(lo);
        return values[lo] * (1.0 - frac) + values[hi] * frac;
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
        const uint32_t rowAlign = std::max(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 4u) + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = bufSize;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M47ScoreReadback";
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

    bool HasNonBlackPixels(const std::vector<uint32_t>& px) {
        for (uint32_t c : px) {
            if ((c & 0x00FFFFFFu) != 0u) return true;
        }
        return false;
    }

    struct MatPair {
        std::shared_ptr<RHI::RHIMaterial> NativeMat;
        RenderMaterialRecord WorldRec{};
    };

    MatPair MakePBRMat(const char* name,
                       const glm::vec4& color,
                       float roughness,
                       float metallic,
                       const glm::vec3& emissive = glm::vec3(0.0f),
                       float emissiveIntensity = 0.0f) {
        RHI::RHIMaterialDesc md{};
        md.Name = name;
        md.ShadingModel = RHI::RHIShadingModel::SolidColor;
        md.SurfaceType = SurfaceType::Opaque;
        md.BaseColor = color;
        md.Roughness = roughness;
        md.Metallic = metallic;
        md.EmissiveColor = emissive;
        md.EmissiveIntensity = emissiveIntensity;

        MatPair out{};
        out.NativeMat = std::make_shared<RHI::RHIMaterial>(md);
        out.WorldRec.RHIMaterialAsset = out.NativeMat;
        out.WorldRec.AlbedoColor = color;
        out.WorldRec.Roughness = roughness;
        out.WorldRec.Metallic = metallic;
        out.WorldRec.SecondaryColor = glm::vec4(emissive, emissiveIntensity);
        out.WorldRec.Emission = emissiveIntensity;
        return out;
    }

    bool RunCPUChecks() {
        bool ok = true;

        // 1. RayTracingQualityPreset contract across Off/Medium/High/Ultra
        SceneRenderSettings s = Kite::TestSupport::MakeMinimalRenderSettings();
        ApplyRayTracingPreset(s, RayTracingQualityPreset::Off);
        ok &= Check(!s.EnableRayTracing && DetectRayTracingPreset(s) == RayTracingQualityPreset::Off,
                    "M47 Scorecard CPU: Off preset must disable RayTracing");

        ApplyRayTracingPreset(s, RayTracingQualityPreset::Ultra);
        ok &= Check(s.EnableRayTracing && s.EnableRTShadows && s.EnableRTReflections &&
                    s.SSRBackend == SSRBackendMode::RTReflection &&
                    DetectRayTracingPreset(s) == RayTracingQualityPreset::Ultra,
                    "M47 Scorecard CPU: Ultra preset must activate RT Shadows + RTReflection");

        const RenderQualityBudgetReport reportOn = ComputeRenderQualityBudgetReport(1920u, 1080u, s);
        ok &= Check(!reportOn.RayTracingPolicy.empty() &&
                    reportOn.RayTracingPolicy != "Deferred (M16 Ray Tracing fallback)",
                    "M47 Scorecard CPU: RenderQualityBudgetReport must report active RT policy");

        ApplyRayTracingPreset(s, RayTracingQualityPreset::Off);
        const RenderQualityBudgetReport reportOff = ComputeRenderQualityBudgetReport(1920u, 1080u, s);
        ok &= Check(reportOff.RayTracingPolicy == "Deferred (M16 Ray Tracing fallback)",
                    "M47 Scorecard CPU: Off preset must preserve legacy fallback string");

        // 2. Debug view naming & AS memory telemetry gauge contract
        ok &= Check(kRTDebugViewModeCount == 6u &&
                    std::string_view(RTDebugViewModeName(RTDebugViewMode::ASBounds)) == "AS Bounds & Triangles",
                    "M47 Scorecard CPU: RTDebugViewMode count/names must match contract");

        MemoryTelemetryRegistry::Get().ResetForTests();
        MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::RHIAccelerationStructures, 1024ull * 1024ull);
        const auto asStats = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RHIAccelerationStructures);
        ok &= Check(asStats.CurrentBytes == 1024ull * 1024ull,
                    "M47 Scorecard CPU: MemoryDomain::RHIAccelerationStructures gauge mismatch");
        MemoryTelemetryRegistry::Get().ResetForTests();

        if (ok) {
            std::cout << "[PASS] M47-D2.1 Scorecard CPU preset & telemetry contracts passed.\n";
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
        struct DeviceGuard {
            ~DeviceGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } devGuard;

        const auto& caps = device.GetCapabilities();
        if (!caps.IsRayTracingSupported || !caps.SupportsRayQuery || !device.HasRayTracingInterface()) {
            std::cout << "[WARN] " << tag << " device lacks RayQuery RT support (Tier=" << caps.RayTracingTier
                      << "); skipping GPU RT scorecard.\n";
            return res;
        }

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

        auto plane = RHI::RHIMesh::CreatePlane(40.0f, 40.0f, 1u, 1u);
        auto cube = RHI::RHIMesh::CreateCube(1.0f);
        auto sphere = RHI::RHIMesh::CreateSphere(0.75f, 16u, 32u);
        auto cyl = RHI::RHIMesh::CreateCylinder(0.45f, 2.8f, 16u);
        auto planeView = plane ? plane->CaptureView() : nullptr;
        auto cubeView = cube ? cube->CaptureView() : nullptr;
        auto sphereView = sphere ? sphere->CaptureView() : nullptr;
        auto cylView = cyl ? cyl->CaptureView() : nullptr;
        if (!Check(planeView && cubeView && sphereView && cylView, std::string(tag) + ": Mesh init failed")) {
            res.Passed = false;
            return res;
        }

        RenderMeshRecord planeRec{};
        planeRec.NativeMesh = plane;
        planeRec.NativeView = planeView;
        RenderMeshRecord cubeRec{};
        cubeRec.NativeMesh = cube;
        cubeRec.NativeView = cubeView;
        RenderMeshRecord sphereRec{};
        sphereRec.NativeMesh = sphere;
        sphereRec.NativeView = sphereView;
        RenderMeshRecord cylRec{};
        cylRec.NativeMesh = cyl;
        cylRec.NativeView = cylView;

        auto mirrorFloor = MakePBRMat("ScoreFloorMirror", { 0.30f, 0.32f, 0.36f, 1.0f }, 0.08f, 0.90f);
        auto diffuseMat = MakePBRMat("ScoreDiffuseStone", { 0.68f, 0.66f, 0.62f, 1.0f }, 0.78f, 0.05f);
        auto chromeMat = MakePBRMat("ScoreChromeSphere", { 0.92f, 0.93f, 0.95f, 1.0f }, 0.06f, 0.98f);
        auto warmGlowMat = MakePBRMat("ScoreWarmEmissive", { 1.0f, 0.42f, 0.14f, 1.0f }, 0.35f, 0.0f,
                                      { 1.0f, 0.40f, 0.12f }, 10.0f);
        auto tealBounceMat = MakePBRMat("ScoreTealPillar", { 0.18f, 0.72f, 0.76f, 1.0f }, 0.65f, 0.10f);

        auto buildBenchWorld = [&](uint32_t frameIdx, bool dynamicChurn, bool lwcStep) -> RenderWorld {
            RenderWorld w{};
            w.Skybox.Authored = true;
            w.Skybox.Enabled = true;
            w.Skybox.Type = static_cast<int>(SkyboxType::PhysicalAtmosphere);
            w.Skybox.EnvironmentLighting = true;
            w.Skybox.SyncWithSun = true;
            w.Skybox.AerialPerspectiveDistanceKm = 18.0f;
            w.Skybox.AerialPerspectiveIntensity = 1.0f;

            RenderDirectionalLight dl{};
            dl.CastsShadows = true;
            dl.AtmosphereSunLight = true;
            dl.AtmosphereSunIndex = 0;
            dl.Intensity = 4.0f;
            dl.Color = { 1.0f, 0.96f, 0.90f };
            dl.SolarAngularRadius = glm::radians(1.0f);
            const float el = glm::radians(38.0f);
            const float az = glm::radians(35.0f + (dynamicChurn ? 0.15f * static_cast<float>(frameIdx % 120u) : 0.0f));
            dl.Direction = glm::normalize(glm::vec3(std::cos(el) * std::sin(az), -std::sin(el), std::cos(el) * std::cos(az)));
            w.DirectionalLight = dl;
            w.Skybox.SunDirection = glm::vec4(-dl.Direction, 0.0f);

            RenderPointLight pl{};
            pl.EntityID = 500u;
            pl.Position = { -2.2f, 2.4f, 1.2f };
            pl.Color = { 1.0f, 0.75f, 0.45f };
            pl.Intensity = 6.5f;
            pl.Radius = 14.0f;
            pl.Shadows.CastShadows = true;
            w.PointLights.push_back(pl);

            RenderDDGIProbeGrid grid{};
            grid.Enabled = true;
            grid.GridDimensions = { 8, 4, 8 };
            grid.GridSpacing = { 2.5f, 2.0f, 2.5f };
            grid.GridOrigin = { 0.0f, 3.0f, 0.0f };
            grid.CascadeCount = 2;
            grid.MaxProbesPerFrame = 32;
            grid.RaysPerProbe = 96;
            grid.BackendMode = DDGIBackendMode::RTDDGI;
            w.DDGIProbeGrid = grid;

            auto addInst = [&](uint32_t id, const RenderMeshRecord& mr, const MatPair& mp,
                               const glm::vec3& pos, const glm::vec3& scale,
                               const glm::vec3& prevPos, bool castRTShadows = true) {
                RenderMeshInstance inst{};
                inst.EntityID = id;
                inst.StableUUID = static_cast<uint64_t>(id);
                inst.CastsShadows = castRTShadows;
                inst.CastRTShadows = castRTShadows;
                inst.VisibleInRTReflections = true;
                inst.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), pos), scale);
                inst.PrevWorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), prevPos), scale);
                w.EmplaceMeshInstance(inst, mr, mp.WorldRec);
            };

            addInst(1u, planeRec, mirrorFloor, { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f }, { 0.0f, 0.0f, 0.0f }, true);
            addInst(2u, sphereRec, chromeMat, { 0.0f, 1.4f, -1.5f }, { 1.3f, 1.3f, 1.3f }, { 0.0f, 1.4f, -1.5f }, true);
            addInst(3u, cylRec, diffuseMat, { -2.6f, 1.4f, -2.5f }, { 1.0f, 1.0f, 1.0f }, { -2.6f, 1.4f, -2.5f }, true);
            addInst(4u, cylRec, tealBounceMat, { 2.6f, 1.4f, -2.5f }, { 1.0f, 1.0f, 1.0f }, { 2.6f, 1.4f, -2.5f }, true);
            addInst(5u, cubeRec, diffuseMat, { -4.2f, 2.2f, -4.5f }, { 1.6f, 4.4f, 1.6f }, { -4.2f, 2.2f, -4.5f }, true);
            addInst(6u, cubeRec, warmGlowMat, { 0.0f, 4.2f, -6.5f }, { 5.5f, 1.8f, 0.6f }, { 0.0f, 4.2f, -6.5f }, false);

            // Dynamic orbiting spheres exercising TLAS rebuild + SVGF velocity reprojection
            for (uint32_t k = 0u; k < 3u; ++k) {
                const float angleNow = (static_cast<float>(frameIdx) * 0.06f) + static_cast<float>(k) * 2.094f;
                const float anglePrev = (static_cast<float>(frameIdx > 0u ? frameIdx - 1u : 0u) * 0.06f) +
                                        static_cast<float>(k) * 2.094f;
                const glm::vec3 pNow(std::cos(angleNow) * 3.4f, 1.0f + 0.35f * static_cast<float>(k),
                                     -1.5f + std::sin(angleNow) * 2.8f);
                const glm::vec3 pPrev(std::cos(anglePrev) * 3.4f, 1.0f + 0.35f * static_cast<float>(k),
                                      -1.5f + std::sin(anglePrev) * 2.8f);
                addInst(100u + k, sphereRec, (k % 2u == 0u) ? chromeMat : diffuseMat, pNow, { 0.65f, 0.65f, 0.65f }, pPrev);
            }

            if (dynamicChurn && ((frameIdx / 25u) % 2u == 0u)) {
                addInst(201u, cubeRec, tealBounceMat, { 1.8f, 0.8f, 1.2f }, { 0.9f, 1.6f, 0.9f }, { 1.8f, 0.8f, 1.2f });
                addInst(202u, cylRec, diffuseMat, { -1.6f, 1.2f, 1.0f }, { 0.8f, 0.8f, 0.8f }, { -1.6f, 1.2f, 1.0f });
            }

            if (lwcStep) {
                const double shift = static_cast<double>((frameIdx / 100u) % 4u) * 12500.0;
                w.ViewOriginD = glm::dvec3(shift, 0.0, -shift * 0.5);
                w.PrevViewOriginD = w.ViewOriginD;
                w.HasViewOrigin = true;
                w.HasPrevViewOrigin = true;
            }
            return w;
        };

        auto makeSettings = [&](bool enableRT) {
            SceneRenderSettings cfg = Kite::TestSupport::MakeMinimalRenderSettings();
            cfg.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            cfg.EnableBindlessMaterials = true;
            cfg.EnableSkybox = true;
            cfg.EnablePhysicalAtmosphere = true;
            cfg.EnableShadows = true;
            cfg.EnableSSR = true;
            cfg.EnableDDGI = true;
            cfg.EnableToneMapping = true;
            cfg.ToneMappingMode = 0;
            cfg.Exposure = 1.0f;
            if (enableRT) {
                ApplyRayTracingPreset(cfg, RayTracingQualityPreset::Ultra);
            } else {
                ApplyRayTracingPreset(cfg, RayTracingQualityPreset::Off);
            }
            return cfg;
        };

        const uint32_t warmupFrames = opts.SoakFrames >= 100u ? 16u : 4u;
        const uint32_t evalFrames = opts.SoakFrames >= 100u ? 32u : 8u;

        auto runBench = [&](const std::string& label, uint32_t w, uint32_t h, bool enableRT, ModeBenchmarkResult& out) {
            out = ModeBenchmarkResult{};
            out.ModeLabel = label;
            out.Width = w;
            out.Height = h;
            out.EvalFrames = evalFrames;

            RHI::RHITexture col, dep;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(w, h, RHI::RHITextureFormat::RGBA8_UNORM, "M47BenchCol");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
            auto depDesc = RHI::RHITextureDesc::DepthStencil2D(w, h, RHI::RHITextureFormat::D32_FLOAT, "M47BenchDep");
            depDesc.Usage = depDesc.Usage | RHI::RHITextureUsage::ShaderResource;
            if (!Check(col.Init(colDesc) && dep.Init(depDesc), std::string(tag) + " [" + label + "]: RTs failed")) {
                res.Passed = false;
                return;
            }

            PerspectiveCamera cam;
            cam.SetPerspective(55.0f, static_cast<float>(w) / static_cast<float>(h), 0.1f, 5000.0f);
            const glm::vec3 eye(0.0f, 3.4f, 6.2f);
            cam.SetViewMatrix(glm::lookAt(eye, glm::vec3(0.0f, 1.4f, -1.8f), glm::vec3(0.0f, 1.0f, 0.0f)), eye);

            const SceneRenderSettings cfg = makeSettings(enableRT);
            std::vector<double> cpuSamples;
            std::vector<double> gpuSamples;
            std::map<std::string, std::pair<double, uint32_t>> passAccum;

            for (uint32_t f = 0u; f < warmupFrames + evalFrames; ++f) {
                const RenderWorld world = buildBenchWorld(f, false, false);
                const auto t0 = std::chrono::steady_clock::now();
                renderer.RenderWorldView(world, cam, &col, &dep, cfg, nullptr, {}, f == 0u);
                device.WaitIdle();
                const auto t1 = std::chrono::steady_clock::now();

                if (!Check(renderer.WasLastRenderSuccessful(), std::string(tag) + " [" + label + "]: render failed")) {
                    res.Passed = false;
                    return;
                }

                if (f >= warmupFrames) {
                    const double wallMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
                    cpuSamples.push_back(wallMs);
                    const auto& gtf = renderer.GetLastGPUTimingFrame();
                    const double gpuMs = (gtf.Validity == DiagnosticValidity::Valid && gtf.Milliseconds > 0.0)
                        ? gtf.Milliseconds : wallMs;
                    gpuSamples.push_back(gpuMs);
                    for (const auto& p : gtf.Passes) {
                        if (p.Validity == DiagnosticValidity::Valid) {
                            auto& acc = passAccum[p.Name];
                            acc.first += p.Milliseconds;
                            acc.second += 1u;
                        }
                    }
                }
            }

            out.CpuP50Ms = Percentile(cpuSamples, 0.50);
            out.CpuP95Ms = Percentile(cpuSamples, 0.95);
            out.GpuP50Ms = Percentile(gpuSamples, 0.50);
            out.GpuP95Ms = Percentile(gpuSamples, 0.95);

            auto sumPassMatching = [&](std::string_view key) -> double {
                double total = 0.0;
                for (const auto& [name, acc] : passAccum) {
                    if (name.find(key) != std::string::npos && acc.second > 0u) {
                        total += acc.first / static_cast<double>(acc.second);
                    }
                }
                return total;
            };
            out.ASBuildMs = sumPassMatching("RayTracingASBuild");
            out.RTShadowsMs = sumPassMatching("RayTracedShadows");
            out.RTReflectionsMs = sumPassMatching("RayTracedReflections");
            out.DDGIMs = sumPassMatching("DDGI");
            out.SVGFMs = sumPassMatching("SVGF") + sumPassMatching("RTShadowTemporal") +
                         sumPassMatching("RTShadowAtrous") + sumPassMatching("RTReflTemporal") +
                         sumPassMatching("RTReflAtrous");

            const auto& diag = renderer.GetDiagnostics().GetFrame();
            out.TLASInstances = diag.RayTracingTelemetry.TLASInstanceCount;
            out.StaticBLASCount = diag.RayTracingTelemetry.CachedStaticBLASCount;
            out.BLASMemoryBytes = diag.RayTracingTelemetry.BLASMemoryBytes;
            out.TLASMemoryBytes = diag.RayTracingTelemetry.TLASMemoryBytes;
            out.ScratchMemoryBytes = diag.RayTracingTelemetry.ScratchMemoryBytes;

            if (enableRT) {
                res.Passed &= Check(diag.RayTracingTelemetry.Active && diag.RayTracingTelemetry.ShadowPassActive &&
                                    diag.RayTracingTelemetry.ReflectionPassActive && diag.RayTracingTelemetry.DDGIActive &&
                                    out.BLASMemoryBytes > 0u && out.TLASInstances > 0u,
                                    std::string(tag) + " [" + label + "]: expected all M47 RT effects & AS active");
            } else {
                res.Passed &= Check(!diag.RayTracingTelemetry.Active,
                                    std::string(tag) + " [" + label + "]: expected RT Off fallback active");
            }

            res.Passed &= Check(ReadbackRGBA8Texture(device, col, out.FinalRGBA8) && HasNonBlackPixels(out.FinalRGBA8),
                                std::string(tag) + " [" + label + "]: non-black RGBA8 readback failed");

            std::cout << std::fixed << std::setprecision(3)
                      << "[SCORECARD] " << tag << " | " << label << " (" << w << "x" << h << ")"
                      << " | CpuP50=" << out.CpuP50Ms << "ms"
                      << " | GpuP50=" << out.GpuP50Ms << "ms GpuP95=" << out.GpuP95Ms << "ms"
                      << " | AS=" << out.ASBuildMs << "ms Shad=" << out.RTShadowsMs
                      << "ms Refl=" << out.RTReflectionsMs << "ms DDGI=" << out.DDGIMs
                      << "ms SVGF=" << out.SVGFMs << "ms"
                      << " | BLAS=" << (out.BLASMemoryBytes / 1024.0) << "KB TLAS=" << (out.TLASMemoryBytes / 1024.0)
                      << "KB Inst=" << out.TLASInstances << "\n";
        };

        auto runRes = [&](uint32_t w, uint32_t h, const char* resTag) {
            ModeBenchmarkResult rOff, rOn;
            runBench(std::string(resTag) + "_RTOff", w, h, false, rOff);
            res.Runs.push_back(std::move(rOff));
            runBench(std::string(resTag) + "_RTUltra", w, h, true, rOn);
            res.Runs.push_back(std::move(rOn));
        };

        if (opts.Run1080p) {
            runRes(1920u, 1080u, "1080p");
        }
        if (opts.Run1440p) {
            runRes(2560u, 1440u, "1440p");
        }

        // Dynamic zero-leak soak @ 1080p (30 frames lean CTest default; 1000 frames with --frames 1000 --soak)
        {
            constexpr uint32_t kSoakW = 1920u;
            constexpr uint32_t kSoakH = 1080u;
            RHI::RHITexture col, dep;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kSoakW, kSoakH, RHI::RHITextureFormat::RGBA8_UNORM, "M47SoakCol");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
            auto depDesc = RHI::RHITextureDesc::DepthStencil2D(kSoakW, kSoakH, RHI::RHITextureFormat::D32_FLOAT, "M47SoakDep");
            depDesc.Usage = depDesc.Usage | RHI::RHITextureUsage::ShaderResource;
            res.Passed &= Check(col.Init(colDesc) && dep.Init(depDesc), std::string(tag) + ": Soak RTs failed");

            PerspectiveCamera cam;
            cam.SetPerspective(55.0f, static_cast<float>(kSoakW) / static_cast<float>(kSoakH), 0.1f, 5000.0f);
            const SceneRenderSettings soakCfg = makeSettings(true);
            const uint32_t totalSoak = std::max(12u, opts.SoakFrames);
            const uint32_t settleFrame = std::min(totalSoak / 2u, 100u);

            for (uint32_t f = 0u; f < totalSoak; ++f) {
                const float camAng = static_cast<float>(f) * 0.01f;
                const glm::vec3 eye(std::sin(camAng) * 1.4f, 3.4f, 6.2f);
                cam.SetViewMatrix(glm::lookAt(eye, glm::vec3(0.0f, 1.4f, -1.8f), glm::vec3(0.0f, 1.0f, 0.0f)), eye);

                const RenderWorld w = buildBenchWorld(f, true, true);
                renderer.RenderWorldView(w, cam, &col, &dep, soakCfg, nullptr, {}, f == 0u);
                if (!Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": Soak frame failed")) {
                    res.Passed = false;
                    break;
                }
                if (f == settleFrame || f + 1u == totalSoak || (f % 10u) == 0u) {
                    device.WaitIdle();
                }
                if (f == settleFrame) {
                    res.SoakSettledASBytes =
                        MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RHIAccelerationStructures).CurrentBytes;
                }
                if (f + 1u == totalSoak) {
                    res.SoakFinalASBytes =
                        MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::RHIAccelerationStructures).CurrentBytes;
                    res.PendingCompactionsEnd = renderer.GetDiagnostics().GetFrame().RayTracingTelemetry.PendingCompactionCount;
                }
            }
            device.WaitIdle();
            res.SoakDeltaBytes =
                static_cast<int64_t>(res.SoakFinalASBytes) - static_cast<int64_t>(res.SoakSettledASBytes);

            std::cout << "[SOAK] " << tag << " frames=" << totalSoak
                      << " settleASBytes=" << res.SoakSettledASBytes
                      << " finalASBytes=" << res.SoakFinalASBytes
                      << " deltaASBytes=" << res.SoakDeltaBytes
                      << " pendingCompactions=" << res.PendingCompactionsEnd << "\n";

            // Static BLAS cache reuses cached entries; TLAS ring slots stay capped; allow <= 64 KB TLAS scratch growth
            res.Passed &= Check(res.SoakDeltaBytes <= 65536,
                                std::string(tag) + ": Dynamic soak AS memory growth exceeded 64 KB (delta=" +
                                std::to_string(res.SoakDeltaBytes) + ")");
        }

        if (opts.EnableValidation) {
            res.ValidationErrors = RHI::GetRHIValidationErrorCount() - valStart;
            res.Passed &= Check(res.ValidationErrors == 0u,
                                std::string(tag) + ": RHI validation errors=" + std::to_string(res.ValidationErrors));
        }
        return res;
    }

} // namespace

int main(int argc, char** argv) {
    ScorecardOptions opts{};
    bool resSet = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--cpu-only") opts.CpuOnly = true;
        else if (arg == "--gpu") opts.RunGPU = true;
        else if (arg == "--no-validation") opts.EnableValidation = false;
        else if (arg == "--soak") opts.SoakMode = true;
        else if (arg == "--frames" && i + 1 < argc) {
            opts.SoakFrames = static_cast<uint32_t>(std::max(1, std::stoi(argv[++i])));
            opts.FramesExplicit = true;
        } else if (arg == "--res" && i + 1 < argc) {
            const std::string r = argv[++i];
            resSet = true;
            if (r == "1080p") { opts.Run1080p = true; opts.Run1440p = false; }
            else if (r == "1440p") { opts.Run1080p = false; opts.Run1440p = true; }
            else if (r == "both") { opts.Run1080p = true; opts.Run1440p = true; }
        }
    }
    if (!opts.CpuOnly && !opts.RunGPU) {
        opts.CpuOnly = true;
        opts.RunGPU = true;
    }
    if (opts.SoakMode && !opts.FramesExplicit) {
        opts.SoakFrames = 1000u;
    }
    if (!resSet && opts.SoakFrames >= 100u) {
        opts.Run1080p = true;
        opts.Run1440p = true;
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
                if (dx.Runs[i].ModeLabel.find("_RTUltra") != std::string::npos) {
                    const double psnr = ComputePSNRRGBA8(dx.Runs[i].FinalRGBA8, vk.Runs[i].FinalRGBA8);
                    ok &= Check(psnr >= 45.0,
                                "Cross-backend RT Ultra parity [" + dx.Runs[i].ModeLabel + "]: PSNR=" +
                                std::to_string(psnr) + " dB (expected >= 45 dB)");
                    std::cout << "[PARITY] " << dx.Runs[i].ModeLabel << " D3D12 vs Vulkan PSNR = "
                              << std::fixed << std::setprecision(3) << psnr << " dB\n";
                }
            }
        }
    }

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM47RayTracingScorecardTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM47RayTracingScorecardTests PASSED\n";
    return 0;
}
