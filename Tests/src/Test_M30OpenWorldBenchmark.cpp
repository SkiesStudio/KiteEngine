#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "M30OpenWorldFixture.hpp"
#include "Test_ImageParityHelper.hpp"

#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace {

    using namespace Kite;

    struct OpenWorldCLIArgs {
        uint32_t Frames = 8u;
        uint32_t Width = 640u;
        uint32_t Height = 360u;
        float RenderScale = 1.0f;
        uint32_t FoliageInstances = 1024u;
        bool EnableValidation = true;
        bool RunD3D12 = true;
        bool RunVulkan = true;
        std::string ExportJsonPath;
        std::string CommitHash;
        std::string DriverVersion;
    };

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
            return false;
        }
        return true;
    }

    std::filesystem::path AppendBackendSuffix(const std::filesystem::path& basePath, const char* tag) {
        if (basePath.empty()) return {};
        return basePath.parent_path() / (basePath.stem().string() + "_" + tag + basePath.extension().string());
    }

    bool RunBackendOpenWorld(RHI::RHIType backend,
                             const char* label,
                             const char* tag,
                             const OpenWorldCLIArgs& args) {
        MemoryTelemetryRegistry::Get().ResetForTests();

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = args.EnableValidation;
        devDesc.ProbeTransientAliasingOnInit = true;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << label << " unavailable; skipping Open-World benchmark.\n";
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

        bool ok = true;
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();
        JobSystem::Init();
        auto& svc = RenderService::Get();
        ok &= Check(svc.Init(), std::string(label) + ": RenderService::Init failed");
        if (!ok) return false;

        // 1. Determinism Repeatability Check (two identical 4-frame runs from fresh reset)
        {
            constexpr uint32_t DetW = 384u, DetH = 216u;
            RHI::RHITexture texA, depA, texB, depB;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(DetW, DetH, RHI::RHITextureFormat::RGBA8_UNORM, "M30_OWDetCol");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
            auto depDesc = RHI::RHITextureDesc::DepthStencil2D(DetW, DetH, RHI::RHITextureFormat::D32_FLOAT, "M30_OWDetDep");
            ok &= Check(texA.Init(colDesc) && depA.Init(depDesc) && texB.Init(colDesc) && depB.Init(depDesc),
                        std::string(label) + ": Open-World determinism targets failed");

            auto runDeterministicPass = [&](RHI::RHITexture& col, RHI::RHITexture& dep, std::vector<uint8_t>& outPx) -> bool {
                M30Bench::OpenWorldFixtureState ow;
                if (!ow.Init(args.FoliageInstances, 12u)) return false;
                RenderWorld rw{};
                ViewRequest vreq{};
                vreq.Kind = RenderViewKind::Main;
                vreq.Width = DetW;
                vreq.Height = DetH;
                vreq.ColorTarget = &col;
                vreq.DepthTarget = &dep;
                vreq.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
                vreq.Settings.EnableClusteredLighting = true;
                vreq.Settings.EnableToneMapping = true;
                vreq.Settings.EnableTAA = false;
                vreq.Settings.EnableAsyncCompute = true;
                vreq.Settings.EnableSkybox = false;
                for (uint32_t f = 0; f < 4u; ++f) {
                    vreq.Camera = M30Bench::EvaluateBenchmarkCameraSpline(
                        static_cast<double>(f) / 4.0, static_cast<float>(DetW) / DetH, 16.0f, 6.5f);
                    vreq.CameraCut = (f == 0u);
                    ow.StepFixedTick(f, 1.0f / 60.0f, rw);
                    if (!svc.RenderView(rw, vreq).Success) {
                        ow.Shutdown();
                        return false;
                    }
                }
                const bool rbOk = M30Bench::ReadbackTextureRGBA8(device, col, RHI::RHIResourceLayout::ShaderResource, DetW, DetH, outPx);
                ow.Shutdown();
                return rbOk;
            };

            std::vector<uint8_t> pxA, pxB;
            ok &= Check(runDeterministicPass(texA, depA, pxA) && runDeterministicPass(texB, depB, pxB),
                        std::string(label) + ": Open-World determinism runs failed");
            ok &= Check(M30Bench::HasNonBlackPixels(pxA), std::string(label) + ": Open-World frame is blank");
            const auto detMetrics = TestParity::ComputeImageParityRGBA8(pxA, pxB, DetW, DetH);
            ok &= Check(TestParity::EvaluateParity(detMetrics, TestParity::DefaultThresholds(TestParity::ParityPassKind::TemporalOrStochastic)),
                        std::string(label) + ": Open-World determinism PSNR/SSIM failed (PSNR=" + std::to_string(detMetrics.PSNR) + ")");
        }

        // 2. Full Open-World Spline Benchmark Loop + Schema v2 JSON Export
        {
            M30Bench::OpenWorldFixtureState ow;
            ok &= Check(ow.Init(args.FoliageInstances, 12u), std::string(label) + ": OpenWorldFixture::Init failed");

            RHI::RHITexture colTarget, depTarget;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(args.Width, args.Height, RHI::RHITextureFormat::RGBA8_UNORM, "M30_OWCol");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
            auto depDesc = RHI::RHITextureDesc::DepthStencil2D(args.Width, args.Height, RHI::RHITextureFormat::D32_FLOAT, "M30_OWDep");
            ok &= Check(colTarget.Init(colDesc) && depTarget.Init(depDesc),
                        std::string(label) + ": Open-World target init failed");

            auto& prof = ProfilerSession::Get();
            prof.ClearHistory();
            prof.SetPaused(false);
            prof.SetEnabled(true);

            const BenchmarkMetadata meta = M30Bench::PopulateHostBenchmarkMetadata(
                device, label, args.Width, args.Height, args.RenderScale, "High", args.DriverVersion, args.CommitHash);
            prof.BeginBenchmarkCapture(meta);

            RenderWorld world{};
            ViewRequest req{};
            req.Kind = RenderViewKind::Main;
            req.Width = args.Width;
            req.Height = args.Height;
            req.ColorTarget = &colTarget;
            req.DepthTarget = &depTarget;
            req.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            req.Settings.EnableClusteredLighting = true;
            req.Settings.EnableGTAO = true;
            req.Settings.EnableVolumetricFog = true;
            req.Settings.EnableToneMapping = true;
            req.Settings.EnableTAA = true;
            req.Settings.EnableAsyncCompute = true;
            req.Settings.EnableSkybox = false;
            req.Settings.RenderScale = args.RenderScale;

            const uint64_t drainsBefore = device.GetQueueDrainCount();
            for (uint32_t f = 0; f < args.Frames; ++f) {
                prof.BeginFrame(static_cast<uint64_t>(f) + 1ull);
                req.Camera = M30Bench::EvaluateBenchmarkCameraSpline(
                    static_cast<double>(f) / static_cast<double>(std::max(1u, args.Frames)),
                    static_cast<float>(args.Width) / static_cast<float>(args.Height),
                    16.0f, 6.5f);
                req.CameraCut = (f == 0u);
                ow.StepFixedTick(f, 1.0f / 60.0f, world);
                ok &= Check(svc.RenderView(world, req).Success,
                            std::string(label) + ": Open-World RenderView failed at frame " + std::to_string(f));
                prof.EndFrame();
                if (!ok) break;
            }

            const uint64_t drainsDelta = device.GetQueueDrainCount() - drainsBefore;
            device.WaitIdle();
            prof.EndBenchmarkCapture();

            const auto cpuSummary = prof.GetBenchmarkCPUSummary();
            const auto gpuSummary = prof.GetBenchmarkGPUSummary();
            const auto cmdRecSummary = prof.GetBenchmarkCommandRecordSummary();
            const auto lastDiag = svc.GetLastFrameDiagnostics();

            std::filesystem::path exportPath = args.ExportJsonPath.empty()
                ? (std::filesystem::temp_directory_path() / "KiteEngine" / "M30Bench" / (std::string("openworld_") + tag + ".json"))
                : AppendBackendSuffix(args.ExportJsonPath, tag);
            ok &= Check(prof.ExportSummaryJson(exportPath), std::string(label) + ": Open-World ExportSummaryJson failed");

            std::vector<uint8_t> px;
            ok &= Check(M30Bench::ReadbackTextureRGBA8(device, colTarget, RHI::RHIResourceLayout::ShaderResource, args.Width, args.Height, px),
                        std::string(label) + ": Open-World final readback failed");
            ok &= Check(M30Bench::HasNonBlackPixels(px), std::string(label) + ": Open-World final frame blank");

            if (args.ExportJsonPath.empty()) {
                std::error_code ec;
                std::filesystem::remove(exportPath, ec);
            }
            prof.BeginBenchmarkCapture({});
            prof.EndBenchmarkCapture();
            prof.ClearHistory();
            prof.SetEnabled(false);
            ow.Shutdown();

            std::cout << "[INFO] " << label << " M30 OpenWorld Benchmark (" << args.Width << "x" << args.Height
                      << " @" << args.RenderScale << ", frames=" << args.Frames
                      << ", foliage=" << args.FoliageInstances << "): "
                      << "cpuMs[p50=" << cpuSummary.P50 << ", p95=" << cpuSummary.P95 << "] "
                      << "gpuMs[valid=" << gpuSummary.SampleCount << ", p50=" << gpuSummary.P50 << ", p95=" << gpuSummary.P95 << "] "
                      << "commandRecordMs[n=" << cmdRecSummary.SampleCount << ", p50=" << cmdRecSummary.P50
                      << ", p95=" << cmdRecSummary.P95 << ", max=" << cmdRecSummary.Max << "] "
                      << "aliasRatio=" << lastDiag.TransientAliasingRatio << "\n";
            {
                auto sortedPasses = lastDiag.Passes;
                std::sort(sortedPasses.begin(), sortedPasses.end(),
                          [](const auto& a, const auto& b) { return a.CPUTimeMilliseconds > b.CPUTimeMilliseconds; });
                std::cout << "[INFO] Top CPU passes (" << label << "): ";
                const size_t limit = std::min<size_t>(5u, sortedPasses.size());
                for (size_t pi = 0; pi < limit; ++pi) {
                    if (pi > 0u) std::cout << ", ";
                    std::cout << sortedPasses[pi].Name << "(" << std::fixed << std::setprecision(2)
                              << sortedPasses[pi].CPUTimeMilliseconds << "ms)";
                }
                std::cout << "\n";
            }
            std::cout << "[INFO] Scheduler phases (" << label << "): cfg=" << lastDiag.SchedulerConfigureMs
                      << " decl=" << lastDiag.SchedulerDeclareMs
                      << " prep=" << lastDiag.SchedulerPrepareMs
                      << " (slowest=" << lastDiag.SlowestPreparePass << ":" << lastDiag.SlowestPrepareMs << "ms)"
                      << " compile=" << lastDiag.SchedulerCompileMs
                      << " record=" << lastDiag.SchedulerRecordMs
                      << " (slowest=" << lastDiag.SlowestRecordPass << ":" << lastDiag.SlowestRecordMs << "ms)"
                      << " fin=" << lastDiag.SchedulerFinalizeMs
                      << " queueDrains=" << drainsDelta << "\n";
        }

        if (args.EnableValidation) {
            ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore,
                        std::string(label) + ": Open-World recorded unexpected NRI validation errors");
        }
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label << " M30 Open-World Benchmark Suite\n";
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    OpenWorldCLIArgs args{};
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            const unsigned long v = std::strtoul(argv[++i], nullptr, 10);
            if (v > 0ul) args.Frames = static_cast<uint32_t>(v);
        } else if (std::strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            const unsigned long v = std::strtoul(argv[++i], nullptr, 10);
            if (v >= 64ul) args.Width = static_cast<uint32_t>(v);
        } else if (std::strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            const unsigned long v = std::strtoul(argv[++i], nullptr, 10);
            if (v >= 64ul) args.Height = static_cast<uint32_t>(v);
        } else if (std::strcmp(argv[i], "--render-scale") == 0 && i + 1 < argc) {
            args.RenderScale = std::strtof(argv[++i], nullptr);
        } else if (std::strcmp(argv[i], "--foliage") == 0 && i + 1 < argc) {
            args.FoliageInstances = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--no-validation") == 0) {
            args.EnableValidation = false;
        } else if (std::strcmp(argv[i], "--export-json") == 0 && i + 1 < argc) {
            args.ExportJsonPath = argv[++i];
        } else if (std::strcmp(argv[i], "--commit-hash") == 0 && i + 1 < argc) {
            args.CommitHash = argv[++i];
        } else if (std::strcmp(argv[i], "--driver-version") == 0 && i + 1 < argc) {
            args.DriverVersion = argv[++i];
        } else if (std::strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            const char* b = argv[++i];
            if (std::strcmp(b, "d3d12") == 0) {
                args.RunD3D12 = true;
                args.RunVulkan = false;
            } else if (std::strcmp(b, "vulkan") == 0) {
                args.RunD3D12 = false;
                args.RunVulkan = true;
            }
        }
    }

    std::cout << "=== KiteM30OpenWorldTests (frames=" << args.Frames << ", " << args.Width << "x" << args.Height
              << " @" << args.RenderScale << ", validation=" << (args.EnableValidation ? "ON" : "OFF") << ") ===\n";
    bool ok = true;
    if (args.RunD3D12) {
        ok &= Check(RunBackendOpenWorld(RHI::RHIType::Direct3D12, "Direct3D12", "d3d12", args), "Direct3D12 OpenWorld");
    }
    if (args.RunVulkan) {
        ok &= Check(RunBackendOpenWorld(RHI::RHIType::Vulkan, "Vulkan", "vulkan", args), "Vulkan OpenWorld");
    }
    MemoryTelemetryRegistry::Get().Shutdown();
    Log::Shutdown();

    if (!ok) {
        std::cerr << "[FAIL] KiteM30OpenWorldTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] All KiteM30OpenWorldTests checks passed.\n";
    return 0;
}
