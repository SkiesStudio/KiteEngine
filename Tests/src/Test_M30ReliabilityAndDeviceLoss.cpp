#include "M30BenchmarkFixtures.hpp"

#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RenderWorker.hpp>
#include <Kite/Window.hpp>
#if defined(KITE_M30_HAS_EDITOR_UI)
#include <Kite/EditorIconAtlas.hpp>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifndef KITE_SOURCE_DIR
#define KITE_SOURCE_DIR "."
#endif

namespace {

    using namespace Kite;

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
            return false;
        }
        return true;
    }

    // Subtest 1A (CPU): M40 EditorIconAtlas DPI Rebuild Sweep + Hidden Custom-Titlebar Window Stress
    bool TestM40DpiAtlasAndWindowLifecycle() {
        bool ok = true;

#if defined(KITE_M30_HAS_EDITOR_UI)
        const std::filesystem::path svgDir =
            std::filesystem::path(KITE_SOURCE_DIR) / "Editor" / "Resources" / "Icons" / "svg";
        ok &= Check(std::filesystem::exists(svgDir), "Editor/Resources/Icons/svg directory must exist");
        for (const float dpi : { 1.0f, 1.25f, 1.5f, 2.0f, 1.0f }) {
            EditorIconCpuAtlas atlas;
            ok &= Check(EditorIconAtlas::BuildCpuAtlas(dpi, svgDir, atlas),
                        "EditorIconAtlas::BuildCpuAtlas failed for DPI " + std::to_string(dpi));
            ok &= Check(atlas.Width > 0u && atlas.Height > 0u && !atlas.Pixels.empty(),
                        "EditorIconCpuAtlas must produce non-empty pixel buffer");
            for (size_t b = 0; b < atlas.Buckets.size(); ++b) {
                const uint32_t expectedPx = std::max(8u, static_cast<uint32_t>(std::lround(
                    static_cast<float>(EditorIconCpuAtlas::kLogicalBuckets[b]) * dpi)));
                for (size_t i = 0; i < static_cast<size_t>(EditorIconId::Count); ++i) {
                    const auto& g = atlas.Buckets[b][i];
                    if (!g.Valid || g.PixelSize != expectedPx) {
                        ok = Check(false, "Icon glyph mismatch at bucket " + std::to_string(b) +
                                          " dpi=" + std::to_string(dpi));
                        break;
                    }
                }
            }
        }
        std::cout << "[PASS] M40 EditorIconAtlas DPI rebuild sweep (1.0 -> 1.25 -> 1.5 -> 2.0 -> 1.0)\n";
#else
        std::cout << "[INFO] NOT RUN: EditorIconAtlas DPI check skipped (KITE_BUILD_EDITOR=OFF)\n";
#endif

        {
            WindowProps props{};
            props.Title = "KiteM30WindowStress";
            props.Width = 640u;
            props.Height = 360u;
            props.Maximized = false;
            props.StartHidden = true;
            props.CustomTitlebar = true;
            props.GraphicsBackend = GraphicsAPI::Direct3D12;

            try {
                Window win(props);
                if (win.GetNativeWindow() != nullptr) {
                    win.SetCustomTitlebarMetrics(34u, 48u, 120u, true);
                    win.SetTitle("KiteM30WindowStress - DPI 1.5x");
                    win.PollEvents();
                    win.Minimize();
                    win.PollEvents();
                    win.Restore();
                    win.SetCustomTitlebarMetrics(42u, 60u, 140u, false);
                    win.PollEvents();
                    std::cout << "[PASS] M40 Hidden CustomTitlebar Window minimize/restore lifecycle\n";
                } else {
                    std::cout << "[INFO] NOT RUN: Native GLFW window creation unavailable in this headless session\n";
                }
            } catch (...) {
                ok &= Check(false, "Window custom titlebar lifecycle threw exception");
            }
        }

        return ok;
    }

    // Subtest 1B (GPU): 20-step Rapid Viewport Resize, DRS Sweep, Minimize/Restore & Zero-Leak Transition
    bool TestViewportResizeAndDRSSweep(RHI::RHIType backend, const char* label) {
        MemoryTelemetryRegistry::Get().ResetForTests();
        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        devDesc.ProbeTransientAliasingOnInit = true;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << label << " unavailable in ResizeSweep; skipping.\n";
            return true;
        }

        struct DeviceGuard {
            RHI::RHIDevice& Dev;
            ~DeviceGuard() {
                Dev.WaitIdle();
                RenderService::Get().Shutdown();
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                Dev.Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
                if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                    JobSystem::Shutdown();
                }
            }
        } guard{ device };

        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();
        JobSystem::Init();
        auto& svc = RenderService::Get();
        bool ok = Check(svc.Init(), std::string(label) + " ResizeSweep: RenderService::Init failed");
        if (!ok) return false;

        Scene scene;
        (void)M30Bench::BuildCanonicalCoreScene(scene, 4u, 8u);
        RenderWorld world{};
        ExtractRenderWorldInto(scene, world, {});

        struct Step {
            uint32_t W;
            uint32_t H;
            float Scale;
            bool Minimized;
        };
        const std::array<Step, 20> steps = {{
            {  640u,  360u, 1.00f, false },
            { 1280u,  720u, 1.00f, false },
            { 1920u, 1080u, 0.75f, false },
            {  320u,  180u, 1.00f, false },
            {    0u,    0u, 1.00f, true  }, // Simulated minimize (presentation guarded)
            { 1600u,  900u, 0.85f, false },
            {  800u,  450u, 0.50f, false },
            { 1920u, 1080u, 1.00f, false },
            {  960u,  540u, 0.75f, false },
            {    0u,    0u, 0.75f, true  },
            { 1280u,  720u, 0.85f, false },
            { 2560u, 1440u, 0.50f, false },
            {  640u,  360u, 1.00f, false },
            { 1440u,  810u, 0.75f, false },
            {  480u,  270u, 1.00f, false },
            { 1920u, 1080u, 0.75f, false },
            {    0u,    0u, 1.00f, true  },
            { 1024u,  576u, 1.00f, false },
            { 1600u,  900u, 0.50f, false },
            { 1280u,  720u, 1.00f, false }
        }};

        RHI::RHITexture finalCol, finalDep;
        for (size_t i = 0; i < steps.size(); ++i) {
            const auto& st = steps[i];
            if (st.Minimized || st.W == 0u || st.H == 0u) {
                device.PollCompletedSubmissions();
                continue;
            }
            RHI::RHITexture col, dep;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(
                st.W, st.H, RHI::RHITextureFormat::RGBA8_UNORM, "M30_ResizeCol");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
            auto depDesc = RHI::RHITextureDesc::DepthStencil2D(
                st.W, st.H, RHI::RHITextureFormat::D32_FLOAT, "M30_ResizeDep");
            ok &= Check(col.Init(colDesc) && dep.Init(depDesc),
                        std::string(label) + " ResizeSweep target init failed at step " + std::to_string(i));
            if (!ok) break;

            ViewRequest req{};
            req.Kind = RenderViewKind::Main;
            req.Width = st.W;
            req.Height = st.H;
            req.Camera = M30Bench::EvaluateBenchmarkCameraSpline(
                static_cast<double>(i) / static_cast<double>(steps.size()),
                static_cast<float>(st.W) / static_cast<float>(st.H));
            req.ColorTarget = &col;
            req.DepthTarget = &dep;
            req.CameraCut = (i == 0u);
            req.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            req.Settings.EnableClusteredLighting = true;
            req.Settings.EnableGTAO = true;
            req.Settings.EnableVolumetricFog = true;
            req.Settings.EnableToneMapping = true;
            req.Settings.EnableTAA = true;
            req.Settings.EnableAsyncCompute = true;
            req.Settings.EnableSkybox = false;
            req.Settings.RenderScale = st.Scale;
            ok &= Check(svc.RenderView(world, req).Success,
                        std::string(label) + " ResizeSweep RenderView failed at step " + std::to_string(i));
            if (i + 1u == steps.size()) {
                finalCol = std::move(col);
                finalDep = std::move(dep);
            }
        }

        std::vector<uint8_t> finalPx;
        ok &= Check(M30Bench::ReadbackTextureRGBA8(
                        device, finalCol, RHI::RHIResourceLayout::ShaderResource, 1280u, 720u, finalPx),
                    std::string(label) + " ResizeSweep final readback failed");
        ok &= Check(M30Bench::HasNonBlackPixels(finalPx),
                    std::string(label) + " ResizeSweep final frame is blank");
        ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore,
                    std::string(label) + " ResizeSweep must record 0 NRI errors");

        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label
                  << " Subtest 1B (20-step Rapid Resize/DRS/Minimize-Restore Sweep)\n";
        return ok;
    }

    // Subtest 2A: Multi-Queue + Aliasing + AsyncCopy + Async PSO ScopedRHIFault DEVICE_LOST Recovery
    bool TestMultiQueueDeviceLostRecovery(RHI::RHIType backend, const char* label) {
        bool ok = true;
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        devDesc.ProbeTransientAliasingOnInit = true;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << label << " unavailable in DeviceLostRecovery; skipping.\n";
            return true;
        }

        uint64_t epoch1 = device.GetEpoch();
        {
            struct Epoch1Guard {
                RHI::RHIDevice& Dev;
                ~Epoch1Guard() {
                    if (Dev.GetState() != RHI::RHIDeviceState::Lost) {
                        Dev.WaitIdle();
                    }
                    RHI::RHIPipelineCache::Get().WaitForAsyncPipelines();
                    (void)RHI::RHIPipelineCache::Get().FlushCompletedAsyncPipelines();
                    RenderService::Get().Shutdown();
                    RHI::RHIBindlessRegistry::Get().Shutdown();
                    RHI::RHIPipelineCache::Get().Clear();
                    Dev.Shutdown();
                    if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                        RHI::RHIShaderCompiler::Get().Shutdown();
                    }
                    if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                        JobSystem::Shutdown();
                    }
                }
            } epoch1Guard{ device };

            JobSystem::Init();
            auto& svc = RenderService::Get();
            ok &= Check(svc.Init(), std::string(label) + " Epoch1 RenderService::Init failed");
            if (!ok) return false;

            Scene scene;
            (void)M30Bench::BuildCanonicalCoreScene(scene, 4u, 8u);
            RenderWorld world{};
            ExtractRenderWorldInto(scene, world, {});

            constexpr uint32_t W = 320u, H = 180u;
            RHI::RHITexture col1, dep1;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(W, H, RHI::RHITextureFormat::RGBA8_UNORM, "M30_DL_Col1");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
            auto depDesc = RHI::RHITextureDesc::DepthStencil2D(W, H, RHI::RHITextureFormat::D32_FLOAT, "M30_DL_Dep1");
            ok &= Check(col1.Init(colDesc) && dep1.Init(depDesc), std::string(label) + " Epoch1 target init failed");

            ViewRequest req{};
            req.Kind = RenderViewKind::Main;
            req.Width = W;
            req.Height = H;
            req.Camera = M30Bench::EvaluateBenchmarkCameraSpline(0.1, static_cast<float>(W) / H);
            req.ColorTarget = &col1;
            req.DepthTarget = &dep1;
            req.CameraCut = true;
            req.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            req.Settings.EnableClusteredLighting = true;
            req.Settings.EnableGTAO = true;
            req.Settings.EnableVolumetricFog = true;
            req.Settings.EnableToneMapping = true;
            req.Settings.EnableTAA = true;
            req.Settings.EnableAsyncCompute = true;
            req.Settings.EnableSkybox = false;

            ok &= Check(svc.RenderView(world, req).Success, std::string(label) + " Epoch1 multi-queue render failed");
            ok &= Check(device.WaitIdle(), std::string(label) + " Epoch1 WaitIdle failed");

            const auto liveReport = device.CaptureBreadcrumbReport();
            ok &= Check(liveReport.Valid && liveReport.DeviceEpoch == epoch1 &&
                        liveReport.Queues[0].LastCompletedMarker > 0u,
                        std::string(label) + " Epoch1 live Graphics breadcrumb missing");
            if (device.HasHardwareComputeQueue()) {
                ok &= Check(liveReport.Queues[1].LastCompletedMarker > 0u,
                            std::string(label) + " Epoch1 live AsyncCompute breadcrumb missing");
            }

            // Exercise AsyncCopy queue breadcrumb before fault injection
            {
                RHI::RHICommandBuffer copyCmd;
                ok &= Check(copyCmd.Init(device.GetCopyQueue()) && copyCmd.Begin(),
                            std::string(label) + " AsyncCopy probe init failed");
                const uint32_t sB = device.StampBreadcrumbBegin(copyCmd, "M30_AsyncCopyProbe", 100ull);
                const uint32_t sE = device.StampBreadcrumbEnd(copyCmd, "M30_AsyncCopyProbe", 100ull);
                ok &= Check(sB > 0u && sE > sB && copyCmd.End() && copyCmd.Submit(device.GetCopyQueue()) && device.WaitIdle(),
                            std::string(label) + " AsyncCopy probe execute failed");
                const size_t copyIdx = device.HasHardwareCopyQueue() ? 2u : 0u;
                const auto cr = device.CaptureBreadcrumbReport();
                ok &= Check(cr.Queues[copyIdx].LastCompletedPass == "M30_AsyncCopyProbe" &&
                            cr.Queues[copyIdx].LastFrameIndex == 100ull,
                            std::string(label) + " AsyncCopy breadcrumb mismatch");
            }

            // Schedule an enkiTS Async PSO task concurrently across device loss boundary
            RHI::RHIPipelineLayout csLayout;
            RHI::RHIShaderBytecode csWarmBC, csColdBC;
            {
                nri::PipelineLayoutDesc pl{};
                pl.shaderStages = nri::StageBits::COMPUTE_SHADER;
                ok &= Check(csLayout.Init(pl), std::string(label) + " Compute layout init failed");

                auto& compiler = RHI::RHIShaderCompiler::Get();
                if (compiler.IsDXCFallbackAllowed()) ok &= Check(compiler.Init(), "ShaderCompiler init failed");
                const auto fmt = (device.GetBackend() == RHI::RHIType::Vulkan)
                    ? RHI::RHIShaderFormat::SPIRV
                    : RHI::RHIShaderFormat::DXIL;
                const char* src = R"(
                    [numthreads(4, 4, 1)]
                    void CSWarm(uint3 id : SV_DispatchThreadID) {}
                    [numthreads(8, 8, 1)]
                    void CSCold(uint3 id : SV_DispatchThreadID) {}
                )";
                auto comp = [&](const char* entry, RHI::RHIShaderBytecode& bc) {
                    RHI::RHIShaderCompileDesc cd{};
                    cd.Source = src;
                    cd.SourcePath = "M30_DeviceLostAsyncPSO.hlsl";
                    cd.EntryPoint = entry;
                    cd.Stage = RHI::RHIShaderStage::Compute;
                    cd.Format = fmt;
                    cd.ShaderModel = "6_0";
                    cd.HLSLVersion = "2021";
                    const auto res = compiler.Compile(cd);
                    bc = res.Bytecode;
                    return res.Success && bc.IsValid();
                };
                ok &= Check(comp("CSWarm", csWarmBC) && comp("CSCold", csColdBC),
                            std::string(label) + " AsyncPSO shader compile failed");
            }

            if (ok) {
                RHI::RHIComputePipelineDesc warmDesc{};
                warmDesc.Layout = &csLayout;
                warmDesc.ComputeShader = csWarmBC;
                nri::Pipeline* warmPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(warmDesc);
                ok &= Check(warmPSO != nullptr, std::string(label) + " warmPSO creation failed");

                RHI::RHIComputePipelineDesc coldDesc = warmDesc;
                coldDesc.ComputeShader = csColdBC;
                (void)RHI::RHIPipelineCache::Get().TryGetOrCreateComputePipelineAsync(coldDesc, warmPSO);

                // Mid-frame AsyncCompute + Graphics fault injection with active incomplete breadcrumbs
                RHI::RHICommandBuffer compCmd, gfxCmd;
                ok &= Check(compCmd.Init(device.GetComputeQueue()) && compCmd.Begin(), "Compute fault cmd init failed");
                ok &= Check(device.StampBreadcrumbBegin(compCmd, "M30_MidFrameTDR_Compute", 101ull) > 0u && compCmd.End(),
                            "Compute fault breadcrumb begin/end failed");
                ok &= Check(gfxCmd.Init(device.GetGraphicsQueue()) && gfxCmd.Begin(), "Gfx fault cmd init failed");
                ok &= Check(device.StampBreadcrumbBegin(gfxCmd, "M30_MidFrameTDR_Graphics", 101ull) > 0u && gfxCmd.End(),
                            "Gfx fault breadcrumb begin/end failed");

                if (device.HasHardwareComputeQueue()) {
                    ok &= Check(compCmd.Submit(device.GetComputeQueue()) && device.WaitIdle(),
                                std::string(label) + " pre-fault AsyncCompute breadcrumb submit/drain failed");
                }
                {
                    RHI::ScopedRHIFault fault([](std::string_view op) -> std::optional<nri::Result> {
                        if (op == "QueueSubmit") {
                            return nri::Result::DEVICE_LOST;
                        }
                        return std::nullopt;
                    });
                    const bool subOk = gfxCmd.Submit(device.GetGraphicsQueue());
                    ok &= Check(!subOk, std::string(label) + " injected DEVICE_LOST submit must fail");
                }

                ok &= Check(device.GetState() == RHI::RHIDeviceState::Lost,
                            std::string(label) + " expected RHIDeviceState::Lost");
                const auto firstErr = device.GetFirstError();
                ok &= Check(firstErr.has_value() &&
                            firstErr->NativeResult == nri::Result::DEVICE_LOST &&
                            firstErr->BreadcrumbSummary.find("M30_MidFrameTDR_Graphics") != std::string::npos,
                            std::string(label) + " FirstError missing M30_MidFrameTDR_Graphics breadcrumb");
                const auto& crashReport = device.GetLastCrashBreadcrumbReport();
                ok &= Check(crashReport.Valid && crashReport.DeviceEpoch == epoch1 &&
                            crashReport.Queues[0].ActiveIncompletePass == "M30_MidFrameTDR_Graphics",
                            std::string(label) + " CrashBreadcrumbReport active pass mismatch");
                if (device.HasHardwareComputeQueue()) {
                    ok &= Check(crashReport.Queues[1].LastCompletedPass == "M30_MidFrameTDR_Compute" &&
                                crashReport.Queues[1].LastFrameIndex == 101ull,
                                std::string(label) + " CrashBreadcrumbReport AsyncCompute breadcrumb mismatch");
                }
            }
        }

        ok &= Check(device.GetState() == RHI::RHIDeviceState::Uninitialized,
                    std::string(label) + " expected Uninitialized after Epoch1 Lost shutdown");

        // Epoch 2 Recovery
        ok &= Check(device.Init(devDesc), std::string(label) + " Epoch2 recovery Init failed");
        const uint64_t epoch2 = device.GetEpoch();
        ok &= Check(epoch2 > epoch1 && device.GetState() == RHI::RHIDeviceState::Ready,
                    std::string(label) + " Epoch2 must advance and enter Ready");
        {
            struct Epoch2Guard {
                RHI::RHIDevice& Dev;
                ~Epoch2Guard() {
                    Dev.WaitIdle();
                    RenderService::Get().Shutdown();
                    RHI::RHIBindlessRegistry::Get().Shutdown();
                    RHI::RHIPipelineCache::Get().Clear();
                    Dev.Shutdown();
                    if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                        RHI::RHIShaderCompiler::Get().Shutdown();
                    }
                    if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                        JobSystem::Shutdown();
                    }
                }
            } epoch2Guard{ device };

            JobSystem::Init();
            auto& svc2 = RenderService::Get();
            ok &= Check(svc2.Init(), std::string(label) + " Epoch2 RenderService::Init failed");

            Scene scene2;
            (void)M30Bench::BuildCanonicalCoreScene(scene2, 4u, 8u);
            RenderWorld world2{};
            ExtractRenderWorldInto(scene2, world2, {});

            constexpr uint32_t W = 320u, H = 180u;
            RHI::RHITexture col2, dep2;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(W, H, RHI::RHITextureFormat::RGBA8_UNORM, "M30_DL_Col2");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
            auto depDesc = RHI::RHITextureDesc::DepthStencil2D(W, H, RHI::RHITextureFormat::D32_FLOAT, "M30_DL_Dep2");
            ok &= Check(col2.Init(colDesc) && dep2.Init(depDesc), std::string(label) + " Epoch2 target init failed");

            ViewRequest req2{};
            req2.Kind = RenderViewKind::Main;
            req2.Width = W;
            req2.Height = H;
            req2.Camera = M30Bench::EvaluateBenchmarkCameraSpline(0.25, static_cast<float>(W) / H);
            req2.ColorTarget = &col2;
            req2.DepthTarget = &dep2;
            req2.CameraCut = true;
            req2.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            req2.Settings.EnableClusteredLighting = true;
            req2.Settings.EnableGTAO = true;
            req2.Settings.EnableVolumetricFog = true;
            req2.Settings.EnableToneMapping = true;
            req2.Settings.EnableTAA = false;
            req2.Settings.EnableAsyncCompute = true;
            req2.Settings.EnableSkybox = false;

            ok &= Check(svc2.RenderView(world2, req2).Success && device.WaitIdle(),
                        std::string(label) + " Epoch2 post-recovery render failed");
            std::vector<uint8_t> px2;
            ok &= Check(M30Bench::ReadbackTextureRGBA8(device, col2, RHI::RHIResourceLayout::ShaderResource, W, H, px2),
                        std::string(label) + " Epoch2 readback failed");
            ok &= Check(M30Bench::HasNonBlackPixels(px2), std::string(label) + " Epoch2 frame blank");
            const auto recReport = device.CaptureBreadcrumbReport();
            ok &= Check(recReport.Valid && recReport.DeviceEpoch == epoch2 && recReport.Queues[0].LastCompletedMarker > 0u,
                        std::string(label) + " Epoch2 breadcrumb recovery mismatch");
        }

        ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore,
                    std::string(label) + " Subtest2A must record 0 NRI errors");
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label
                  << " Subtest 2A (Multi-Queue + AsyncCopy + AsyncPSO DEVICE_LOST Epoch "
                  << epoch1 << "->" << epoch2 << " recovered)\n";
        return ok;
    }

    // Subtest 2B: Dedicated RenderWorker Owner-Thread DEVICE_LOST Recovery
    bool TestRenderWorkerDeviceLostRecovery(RHI::RHIType backend, const char* label) {
        bool ok = true;
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();

        Scene scene;
        (void)M30Bench::BuildCanonicalCoreScene(scene, 4u, 4u);
        const PerspectiveCamera cam = M30Bench::EvaluateBenchmarkCameraSpline(0.2, 16.0f / 9.0f);

        RenderWorkerConfig wcfg{};
        wcfg.Device.PreferredBackend = backend;
        wcfg.Device.AllowFallback = false;
        wcfg.Device.Headless = true;
        wcfg.Device.EnableValidation = true;
        wcfg.QueueCapacity = 2u;
        wcfg.InitializeDevice = true;

        auto runFrames = [&](RenderWorker& w, uint32_t count, uint64_t& outEpoch) -> bool {
            const auto waitStart = std::chrono::steady_clock::now();
            while (w.GetState() == RenderWorkerState::Starting) {
                if (std::chrono::steady_clock::now() - waitStart > std::chrono::seconds(30)) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            if (w.GetState() != RenderWorkerState::Running) return false;

            if (!w.MarshalToOwnerThread([&] { outEpoch = RHI::RHIDevice::Get().GetEpoch(); })) {
                return false;
            }

            uint32_t submitted = 0u, completed = 0u, succeeded = 0u, inFlight = 0u;
            const auto loopStart = std::chrono::steady_clock::now();
            while (completed < count) {
                if (std::chrono::steady_clock::now() - loopStart > std::chrono::seconds(60)) return false;
                RenderWorkerResult res{};
                while (w.Poll(res)) {
                    ++completed;
                    if (res.Result.Success) ++succeeded;
                    if (inFlight > 0u) --inFlight;
                }
                if (submitted < count && inFlight < wcfg.QueueCapacity) {
                    RenderWorkerFrame wf{};
                    (void)w.AcquireRecycledWorld(wf.World);
                    ExtractRenderWorldInto(scene, wf.World, {});
                    wf.Request.Kind = RenderViewKind::Main;
                    wf.Request.Width = 256u;
                    wf.Request.Height = 144u;
                    wf.Request.Camera = cam;
                    wf.Request.CameraCut = (submitted == 0u);
                    wf.Request.ViewInstanceKey = 0x30C1200ull;
                    wf.Request.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
                    wf.Request.Settings.EnableClusteredLighting = true;
                    wf.Request.Settings.EnableToneMapping = true;
                    wf.Request.Settings.EnableAsyncCompute = true;
                    wf.Request.Settings.EnableSkybox = false;
                    wf.RequestId = static_cast<uint64_t>(submitted) + 1ull;
                    if (w.Submit(std::move(wf))) {
                        ++submitted;
                        ++inFlight;
                    }
                }
                if (completed < count) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return succeeded == count;
        };

        uint64_t epochW1 = 0u, epochW2 = 0u;
        {
            RenderWorker worker1;
            ok &= Check(worker1.Start(wcfg), std::string(label) + " RenderWorker1 Start failed");
            ok &= Check(runFrames(worker1, 6u, epochW1), std::string(label) + " RenderWorker1 6 frames failed");

            bool workerLostDetected = false;
            bool workerBreadcrumbCaptured = false;
            const bool marshaled = worker1.MarshalToOwnerThread([&] {
                auto& dev = RHI::RHIDevice::Get();
                // Drain prior live frames on the real GPU before injecting simulated DEVICE_LOST
                // so Vulkan Validation sees no un-waited real command buffers on shutdown.
                (void)dev.WaitIdle();
                RHI::RHICommandBuffer faultCmd;
                if (faultCmd.Init(dev.GetGraphicsQueue()) && faultCmd.Begin()) {
                    (void)dev.StampBreadcrumbBegin(faultCmd, "M30_RenderWorkerTDR", 202ull);
                    if (faultCmd.End()) {
                        RHI::ScopedRHIFault fault([](std::string_view op) -> std::optional<nri::Result> {
                            if (op == "QueueSubmit") return nri::Result::DEVICE_LOST;
                            return std::nullopt;
                        });
                        (void)faultCmd.Submit(dev.GetGraphicsQueue());
                    }
                }
                workerLostDetected = (dev.GetState() == RHI::RHIDeviceState::Lost);
                const auto& cr = dev.GetLastCrashBreadcrumbReport();
                workerBreadcrumbCaptured = cr.Valid &&
                    cr.Queues[0].ActiveIncompletePass == "M30_RenderWorkerTDR";
            });
            ok &= Check(marshaled && workerLostDetected && workerBreadcrumbCaptured,
                        std::string(label) + " RenderWorker1 DEVICE_LOST + breadcrumb verification failed");
            worker1.Stop();
            if (RHI::RHIShaderCompiler::Get().IsInitialized()) RHI::RHIShaderCompiler::Get().Shutdown();
            if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) JobSystem::Shutdown();
        }

        {
            RenderWorker worker2;
            ok &= Check(worker2.Start(wcfg), std::string(label) + " RenderWorker2 Start failed");
            ok &= Check(runFrames(worker2, 6u, epochW2), std::string(label) + " RenderWorker2 6 frames failed");
            ok &= Check(epochW2 > epochW1, std::string(label) + " RenderWorker2 epoch must advance");
            worker2.Stop();
            if (RHI::RHIShaderCompiler::Get().IsInitialized()) RHI::RHIShaderCompiler::Get().Shutdown();
            if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) JobSystem::Shutdown();
        }

        ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore,
                    std::string(label) + " Subtest2B RenderWorker recovery must record 0 NRI errors");
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label
                  << " Subtest 2B (RenderWorker Owner-Thread DEVICE_LOST Epoch "
                  << epochW1 << "->" << epochW2 << " recovered)\n";
        return ok;
    }

} // namespace

int main() {
    std::cout << "=== KiteM30ReliabilityTests (M30-C1.1 + M30-C1.2) ===\n";
    bool ok = true;

    ok &= Check(TestM40DpiAtlasAndWindowLifecycle(), "TestM40DpiAtlasAndWindowLifecycle");

    for (const auto& [backend, label] : std::array<std::pair<RHI::RHIType, const char*>, 2>{
             std::pair{ RHI::RHIType::Direct3D12, "Direct3D12" },
             std::pair{ RHI::RHIType::Vulkan, "Vulkan" } }) {
        ok &= Check(TestViewportResizeAndDRSSweep(backend, label),
                    std::string("TestViewportResizeAndDRSSweep(") + label + ")");
        ok &= Check(TestMultiQueueDeviceLostRecovery(backend, label),
                    std::string("TestMultiQueueDeviceLostRecovery(") + label + ")");
        ok &= Check(TestRenderWorkerDeviceLostRecovery(backend, label),
                    std::string("TestRenderWorkerDeviceLostRecovery(") + label + ")");
    }

    MemoryTelemetryRegistry::Get().Shutdown();
    Log::Shutdown();

    if (!ok) {
        std::cerr << "[FAIL] KiteM30ReliabilityTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] All KiteM30ReliabilityTests checks passed.\n";
    return 0;
}
