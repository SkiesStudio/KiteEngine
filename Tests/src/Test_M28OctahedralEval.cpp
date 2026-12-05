#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/SceneRenderSettings.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <numeric>
#include <string>
#include <string_view>
#include <vector>

namespace {

    struct EvalOptions {
        uint32_t Frames = 8u;
        bool FullEval = false;
        bool EnableValidation = true;
        uint32_t Width = 256u;
        uint32_t Height = 256u;
    };

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    Kite::RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        using Kite::RHI::RHIResourceLayout;
        switch (layout) {
            case nri::Layout::COLOR_ATTACHMENT:                  return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT:          return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY:            return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE:                   return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE:           return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE:                       return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION:               return RHIResourceLayout::CopyDest;
            case nri::Layout::PRESENT:                           return RHIResourceLayout::Present;
            default:                                             return RHIResourceLayout::ColorAttachment;
        }
    }

    bool ReadbackRGBA8(Kite::RHI::RHIDevice& device,
                       const Kite::RHI::RHITexture& tex,
                       std::vector<uint32_t>& outPixels) {
        if (!tex.IsValid() || !device.WaitIdle()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint64_t rowPitch = static_cast<uint64_t>(w) * 4ull;
        const uint64_t bytes = rowPitch * h;
        Kite::RHI::RHIBuffer rb;
        Kite::RHI::RHIBufferDesc bd{};
        bd.Size = bytes;
        bd.Usage = Kite::RHI::RHIBufferUsage::None;
        bd.MemoryLocation = Kite::RHI::RHIMemoryLocation::HostReadback;
        bd.DebugName = "M28OctEvalRB";
        if (!rb.Init(bd)) return false;

        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        const auto curLayout = state.has_value()
            ? FromNRILayout(state->layout)
            : Kite::RHI::RHIResourceLayout::ColorAttachment;

        Kite::RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), curLayout, Kite::RHI::RHIResourceLayout::CopySource);
        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = static_cast<uint32_t>(rowPitch);
        dl.slicePitch = static_cast<uint32_t>(bytes);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), Kite::RHI::RHIResourceLayout::CopySource, curLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        std::memcpy(outPixels.data(), mapped, static_cast<size_t>(bytes));
        rb.Unmap();
        return true;
    }

    glm::vec4 UnpackRGBA8(uint32_t p) {
        return {
            static_cast<float>(p & 0xFFu) / 255.0f,
            static_cast<float>((p >> 8u) & 0xFFu) / 255.0f,
            static_cast<float>((p >> 16u) & 0xFFu) / 255.0f,
            static_cast<float>((p >> 24u) & 0xFFu) / 255.0f
        };
    }

    double ComputePSNR(const std::vector<uint32_t>& ref, const std::vector<uint32_t>& test) {
        if (ref.empty() || ref.size() != test.size()) return 0.0;
        double sumSq = 0.0;
        for (size_t i = 0u; i < ref.size(); ++i) {
            const glm::vec4 a = UnpackRGBA8(ref[i]);
            const glm::vec4 b = UnpackRGBA8(test[i]);
            const double dr = a.r - b.r;
            const double dg = a.g - b.g;
            const double db = a.b - b.b;
            sumSq += dr * dr + dg * dg + db * db;
        }
        const double mse = sumSq / (3.0 * static_cast<double>(ref.size()));
        if (mse <= 1e-12) return 100.0;
        return 10.0 * std::log10(1.0 / mse);
    }

    // Measures max/mean gradient jump near the sphere silhouette/seam midline as a proxy for octahedral seam discontinuity
    double ComputeVerticalGradientDelta(const std::vector<uint32_t>& ref,
                                        const std::vector<uint32_t>& oct,
                                        uint32_t w,
                                        uint32_t h) {
        if (ref.size() != static_cast<size_t>(w) * h || oct.size() != ref.size() || w < 4u || h < 4u) return 0.0;
        double sumDiff = 0.0;
        uint64_t count = 0u;
        for (uint32_t y = h / 4u; y < (3u * h) / 4u; ++y) {
            for (uint32_t x = 1u; x + 1u < w; ++x) {
                const glm::vec4 r0 = UnpackRGBA8(ref[y * w + x - 1u]);
                const glm::vec4 r1 = UnpackRGBA8(ref[y * w + x + 1u]);
                const glm::vec4 o0 = UnpackRGBA8(oct[y * w + x - 1u]);
                const glm::vec4 o1 = UnpackRGBA8(oct[y * w + x + 1u]);
                const double gRef = std::abs(r1.r - r0.r) + std::abs(r1.g - r0.g) + std::abs(r1.b - r0.b);
                const double gOct = std::abs(o1.r - o0.r) + std::abs(o1.g - o0.g) + std::abs(o1.b - o0.b);
                sumDiff += std::abs(gOct - gRef);
                ++count;
            }
        }
        return count > 0u ? (sumDiff / static_cast<double>(count)) : 0.0;
    }

    double ComputePercentile(std::vector<double> vals, double q) {
        if (vals.empty()) return 0.0;
        std::sort(vals.begin(), vals.end());
        const double pos = q * static_cast<double>(vals.size() - 1u);
        const size_t lo = static_cast<size_t>(pos);
        const size_t hi = std::min(lo + 1u, vals.size() - 1u);
        const double t = pos - static_cast<double>(lo);
        return vals[lo] * (1.0 - t) + vals[hi] * t;
    }

    std::shared_ptr<Kite::RHI::RHIMaterial> MakeSolidMat(const char* name,
                                                         const glm::vec4& color,
                                                         float rough,
                                                         float metal) {
        Kite::RHI::RHIMaterialDesc md{};
        md.Name = name;
        md.ShadingModel = Kite::RHI::RHIShadingModel::SolidColor;
        md.BaseColor = color;
        md.Roughness = rough;
        md.Metallic = metal;
        return std::make_shared<Kite::RHI::RHIMaterial>(md);
    }

    bool RunBackendEval(Kite::RHI::RHIType backend, const EvalOptions& opts) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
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
            return true;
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
        } dGuard;

        RHISceneRenderer renderer;
        if (!renderer.Init(device, false)) {
            return Check(false, std::string(tag) + ": RHISceneRenderer::Init failed.");
        }
        struct RendererGuard {
            RHI::RHIDevice* Dev;
            RHISceneRenderer* R;
            ~RendererGuard() {
                if (Dev) Dev->WaitIdle();
                if (R) R->Shutdown();
            }
        } rGuard{ &device, &renderer };

        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(opts.Width, opts.Height, RHI::RHITextureFormat::RGBA8_UNORM, "M28OctCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!col.Init(colDesc) ||
            !dep.Init(RHI::RHITextureDesc::DepthStencil2D(opts.Width, opts.Height, RHI::RHITextureFormat::D32_FLOAT, "M28OctDep"))) {
            return Check(false, std::string(tag) + ": Scene target allocation failed.");
        }

        auto sphere = RHI::RHIMesh::CreateSphere(0.75f, 36u, 24u);
        auto cube = RHI::RHIMesh::CreateCube(1.0f);
        if (!sphere || !cube) return false;
        auto sphereView = sphere->CaptureView();
        auto cubeView = cube->CaptureView();

        auto mR04 = MakeSolidMat("Chrome04", { 0.96f, 0.96f, 0.96f, 1.0f }, 0.04f, 1.0f);
        auto mR25 = MakeSolidMat("Chrome25", { 0.94f, 0.94f, 0.94f, 1.0f }, 0.25f, 1.0f);
        auto mR55 = MakeSolidMat("Chrome55", { 0.92f, 0.92f, 0.92f, 1.0f }, 0.55f, 1.0f);
        auto mR85 = MakeSolidMat("Chrome85", { 0.90f, 0.90f, 0.90f, 1.0f }, 0.85f, 1.0f);
        auto wallA = MakeSolidMat("WallA", { 1.0f, 0.2f, 0.1f, 1.0f }, 0.8f, 0.0f);
        auto wallB = MakeSolidMat("WallB", { 0.1f, 0.7f, 1.0f, 1.0f }, 0.8f, 0.0f);

        RenderWorld world{};
        {
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.3f, 0.8f, 0.5f));
            sun.Color = { 1.0f, 0.97f, 0.92f };
            sun.Intensity = 0.8f;
            sun.AmbientIntensity = 0.05f;
            sun.CastsShadows = false;
            world.DirectionalLight = sun;

            auto addMesh = [&](uint32_t id, const std::shared_ptr<RHI::RHIMesh>& m,
                               const std::shared_ptr<const RHI::RHIMeshView>& v,
                               const glm::vec3& pos, const glm::vec3& scale,
                               const std::shared_ptr<RHI::RHIMaterial>& mat,
                               float emission = 0.0f) {
                RenderMeshInstance inst{};
                inst.EntityID = id;
                inst.StableUUID = id;
                inst.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), pos), scale);
                inst.PrevWorldTransform = inst.WorldTransform;
                RenderMeshRecord meshRec{};
                meshRec.NativeMesh = m;
                meshRec.NativeView = v;
                RenderMaterialRecord matRec{};
                matRec.RHIMaterialAsset = mat;
                matRec.AlbedoColor = mat->GetDesc().BaseColor;
                matRec.Roughness = mat->GetDesc().Roughness;
                matRec.Metallic = mat->GetDesc().Metallic;
                matRec.Emission = emission;
                world.EmplaceMeshInstance(inst, meshRec, matRec);
            };

            addMesh(201u, sphere, sphereView, { -1.6f, 0.0f, -3.5f }, { 0.8f, 0.8f, 0.8f }, mR04);
            addMesh(202u, sphere, sphereView, { -0.55f, 0.0f, -3.5f }, { 0.8f, 0.8f, 0.8f }, mR25);
            addMesh(203u, sphere, sphereView, {  0.55f, 0.0f, -3.5f }, { 0.8f, 0.8f, 0.8f }, mR55);
            addMesh(204u, sphere, sphereView, {  1.6f, 0.0f, -3.5f }, { 0.8f, 0.8f, 0.8f }, mR85);
            addMesh(205u, cube, cubeView, { -5.0f, 0.0f, -3.5f }, { 0.4f, 6.0f, 8.0f }, wallA, 6.0f);
            addMesh(206u, cube, cubeView, {  5.0f, 0.0f, -3.5f }, { 0.4f, 6.0f, 8.0f }, wallB, 6.0f);
        }

        RenderReflectionProbe probeCubeMode{};
        probeCubeMode.EntityID = 601u;
        probeCubeMode.StableUUID = 601ull;
        probeCubeMode.Shape = static_cast<int>(ProbeShape::Box);
        probeCubeMode.Position = { 0.0f, 0.0f, -3.5f };
        probeCubeMode.BoxExtents = { 12.0f, 12.0f, 12.0f };
        probeCubeMode.BlendDistance = 2.0f;
        probeCubeMode.Intensity = 1.6f;
        probeCubeMode.ParallaxCorrected = true;
        probeCubeMode.DynamicCapture = true;
        probeCubeMode.CaptureResolution = 128u;
        probeCubeMode.CaptureShadows = false;
        probeCubeMode.StorageMode = ReflectionProbeStorageMode::Auto;
        probeCubeMode.WorldTransform = glm::translate(glm::mat4(1.0f), probeCubeMode.Position);

        world.ReflectionProbes = { probeCubeMode };

        PerspectiveCamera cam;
        cam.SetPosition({ 0.0f, 0.2f, 0.6f });
        cam.SetPerspective(55.0f, static_cast<float>(opts.Width) / static_cast<float>(opts.Height), 0.1f, 100.0f);

        SceneRenderSettings settings{};
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        settings.EnableClusteredLighting = true;
        settings.EnableBindlessMaterials = true;
        settings.EnableShadows = false;
        settings.EnableSkybox = false;
        settings.EnableDecals = false;

        // Pre-capture dynamic probe
        const auto capRes = renderer.CaptureDynamicReflectionProbe(world, probeCubeMode, settings);
        if (!capRes.Success) {
            return Check(false, std::string(tag) + ": CaptureDynamicReflectionProbe failed.");
        }

        auto runModeBatch = [&](ReflectionProbeStorageMode mode,
                                uint32_t count,
                                std::vector<double>& outCpuMs,
                                std::vector<double>& outGpuMs,
                                std::vector<double>& outVisLightMs,
                                std::vector<uint32_t>& outImage,
                                OctahedralPrefilterStats& outStats,
                                std::string& outRouteSummary) -> bool {
            settings.ProbeStorageMode = mode;
            // Warmup 2 frames
            for (uint32_t w = 0u; w < 2u; ++w) {
                renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, w == 0u);
                if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) return false;
            }
            for (uint32_t f = 0u; f < count; ++f) {
                const auto t0 = std::chrono::steady_clock::now();
                renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, false);
                if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) return false;
                const auto t1 = std::chrono::steady_clock::now();
                outCpuMs.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
                const auto& gt = renderer.GetLastGPUTimingFrame();
                if (gt.Validity == DiagnosticValidity::Valid) {
                    outGpuMs.push_back(gt.Milliseconds);
                    for (const auto& p : gt.Passes) {
                        if (p.Name == "VisDeferredLighting" && p.Validity == DiagnosticValidity::Valid) {
                            outVisLightMs.push_back(p.Milliseconds);
                        }
                    }
                }
            }
            outStats = renderer.GetOctahedralPrefilterStats();
            outRouteSummary = renderer.GetLastEffectiveViewRoute().ToSummaryString();
            return ReadbackRGBA8(device, col, outImage);
        };

        std::vector<double> cubeCpu, octCpu, cubeGpu, octGpu, cubeVL, octVL;
        std::vector<uint32_t> imgCube, imgOct;
        OctahedralPrefilterStats statsCube{}, statsOct{};
        std::string routeCube, routeOct;

        bool ok = true;
        const uint32_t passFrames = opts.FullEval ? std::max(10u, opts.Frames / 2u) : opts.Frames;

        // ABBA schedule in FullEval, simple A/B in lean CTest
        ok &= Check(runModeBatch(ReflectionProbeStorageMode::Cubemap, passFrames, cubeCpu, cubeGpu, cubeVL, imgCube, statsCube, routeCube),
                    std::string(tag) + ": Cubemap pass A failed");
        const auto cubeRoute = renderer.GetLastEffectiveViewRoute();
        ok &= Check(runModeBatch(ReflectionProbeStorageMode::Octahedral, passFrames, octCpu, octGpu, octVL, imgOct, statsOct, routeOct),
                    std::string(tag) + ": Octahedral pass B1 failed");
        const auto octRoute = renderer.GetLastEffectiveViewRoute();

        if (opts.FullEval) {
            std::vector<uint32_t> dummyImg;
            OctahedralPrefilterStats dummyStats{};
            std::string dummyRoute;
            ok &= runModeBatch(ReflectionProbeStorageMode::Octahedral, passFrames, octCpu, octGpu, octVL, dummyImg, dummyStats, dummyRoute);
            ok &= runModeBatch(ReflectionProbeStorageMode::Cubemap, passFrames, cubeCpu, cubeGpu, cubeVL, dummyImg, dummyStats, dummyRoute);
        }

        // Measure prefilter capture timing under Cubemap vs Octahedral
        double cubePrefilterMs = 0.0;
        double octPrefilterMs = 0.0;
        {
            const uint32_t pfRuns = opts.FullEval ? 5u : 1u;
            std::vector<double> pfCube, pfOct;
            for (uint32_t i = 0u; i < pfRuns; ++i) {
                renderer.InvalidateDynamicReflectionProbe(probeCubeMode, "m28_eval_cube_pf");
                settings.ProbeStorageMode = ReflectionProbeStorageMode::Cubemap;
                const auto pf0 = std::chrono::steady_clock::now();
                const auto res = renderer.CaptureDynamicReflectionProbe(world, probeCubeMode, settings);
                const auto pf1 = std::chrono::steady_clock::now();
                if (!res.Success) return Check(false, std::string(tag) + ": Cubemap prefilter timing capture failed");
                pfCube.push_back(std::chrono::duration<double, std::milli>(pf1 - pf0).count());

                renderer.InvalidateDynamicReflectionProbe(probeCubeMode, "m28_eval_oct_pf");
                settings.ProbeStorageMode = ReflectionProbeStorageMode::Octahedral;
                const auto pf2 = std::chrono::steady_clock::now();
                const auto resOct = renderer.CaptureDynamicReflectionProbe(world, probeCubeMode, settings);
                const auto pf3 = std::chrono::steady_clock::now();
                if (!resOct.Success) return Check(false, std::string(tag) + ": Octahedral prefilter timing capture failed");
                pfOct.push_back(std::chrono::duration<double, std::milli>(pf3 - pf2).count());
            }
            cubePrefilterMs = ComputePercentile(pfCube, 0.50);
            octPrefilterMs = ComputePercentile(pfOct, 0.50);
        }

        const double psnr = ComputePSNR(imgCube, imgOct);
        const double seamDelta = ComputeVerticalGradientDelta(imgCube, imgOct, opts.Width, opts.Height);
        const uint64_t expectedOctBytes = ReflectionCaptureContract::EstimateOctahedralProbeCacheBytes(128u, 6u);
        const double cubeP50 = ComputePercentile(cubeCpu, 0.50);
        const double octP50 = ComputePercentile(octCpu, 0.50);
        const double cubeGpuP50 = ComputePercentile(cubeGpu, 0.50);
        const double octGpuP50 = ComputePercentile(octGpu, 0.50);
        const double cubeVLP50 = ComputePercentile(cubeVL, 0.50);
        const double octVLP50 = ComputePercentile(octVL, 0.50);

        std::cout << "[OCTAHEDRAL_EVAL_METRIC] backend=" << tag
                  << " mode=" << (opts.FullEval ? "ABBA_FullEval" : "CTestSanity")
                  << " resolution=" << opts.Width << "x" << opts.Height
                  << " psnr_dB=" << psnr
                  << " seamGradDelta=" << seamDelta
                  << " octProbes=" << statsOct.OctahedralProbeCount
                  << " cubemapFallback=" << statsOct.CubemapFallbackCount
                  << " octBytes=" << statsOct.TotalOctahedralBytes
                  << " savedBytes=" << statsOct.SavedVsCubemapBytes
                  << " expectedEstOctBytes=" << expectedOctBytes
                  << " cubePrefilterP50Ms=" << cubePrefilterMs
                  << " octPrefilterP50Ms=" << octPrefilterMs
                  << " cubeCpuP50Ms=" << cubeP50
                  << " octCpuP50Ms=" << octP50
                  << " cubeGpuP50Ms=" << cubeGpuP50
                  << " octGpuP50Ms=" << octGpuP50
                  << " cubeVisLightP50Ms=" << cubeVLP50
                  << " octVisLightP50Ms=" << octVLP50 << "\n";

        ok &= Check(cubeRoute.GeometryRoute == EffectiveGeometryRoute::VisibilityTaskMesh ||
                    cubeRoute.GeometryRoute == EffectiveGeometryRoute::VisibilityIndexedIndirect,
                    std::string(tag) + ": Cubemap evaluation must run on VisibilityBuffer");
        ok &= Check(octRoute.GeometryRoute == EffectiveGeometryRoute::VisibilityTaskMesh ||
                    octRoute.GeometryRoute == EffectiveGeometryRoute::VisibilityIndexedIndirect,
                    std::string(tag) + ": Octahedral evaluation must run on VisibilityBuffer");
        ok &= Check(cubeRoute.ProbeStorageMode == EffectiveProbeStorageMode::Cubemap,
                    std::string(tag) + ": Cubemap route must resolve ProbeStorageMode::Cubemap");
        ok &= Check(octRoute.ProbeStorageMode == EffectiveProbeStorageMode::Octahedral,
                    std::string(tag) + ": Octahedral route must resolve ProbeStorageMode::Octahedral");
        ok &= Check(statsOct.OctahedralProbeCount >= 1u && statsOct.SavedVsCubemapBytes > 0ull,
                    std::string(tag) + ": OctahedralPrefilterStats must report active octahedral probes & positive VRAM savings");
        ok &= Check(psnr >= 24.0,
                    std::string(tag) + ": Octahedral vs Cubemap parity on two-stage VisDeferredLighting must stay >= 24 dB");
        ok &= Check(!device.GetFirstError().has_value(),
                    std::string(tag) + ": Zero RHI validation errors allowed");
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    EvalOptions opts{};
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--full-eval") {
            opts.FullEval = true;
            opts.Frames = 60u;
            opts.Width = 1920u;
            opts.Height = 1080u;
        } else if (arg == "--no-validation") {
            opts.EnableValidation = false;
        } else if (arg == "--frames" && i + 1 < argc) {
            opts.Frames = static_cast<uint32_t>(std::max(1, std::atoi(argv[++i])));
        } else if (arg == "--width" && i + 1 < argc) {
            opts.Width = static_cast<uint32_t>(std::max(64, std::atoi(argv[++i])));
        } else if (arg == "--height" && i + 1 < argc) {
            opts.Height = static_cast<uint32_t>(std::max(64, std::atoi(argv[++i])));
        }
    }

    Kite::RegisterCoreEngineSubsystems();
    auto& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << dagErr << "\n";
        return 1;
    }

    bool ok = true;
    ok &= RunBackendEval(Kite::RHI::RHIType::Direct3D12, opts);
    ok &= RunBackendEval(Kite::RHI::RHIType::Vulkan, opts);

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM28OctahedralEvalTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM28OctahedralEvalTests PASSED\n";
    return 0;
}
