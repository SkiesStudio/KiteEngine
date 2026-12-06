#include "M30BenchmarkFixtures.hpp"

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
#include <memory>
#include <string>
#include <vector>

namespace {

    using namespace Kite;

    struct BenchmarkCLIArgs {
        uint32_t Frames = 8u;
        uint32_t Width = 640u;
        uint32_t Height = 360u;
        float RenderScale = 1.0f;
        bool EnableValidation = true;
        bool RunD3D12 = true;
        bool RunVulkan = true;
        uint32_t ActorCount = 32u;
        uint32_t PhysicsBodies = 64u;
        uint32_t LightCount = 32u;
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

    std::filesystem::path AppendBackendSuffix(const std::filesystem::path& basePath, const char* backendTag) {
        if (basePath.empty()) {
            return {};
        }
        const auto parent = basePath.parent_path();
        const std::string stem = basePath.stem().string();
        const std::string ext = basePath.extension().string();
        return parent / (stem + "_" + backendTag + ext);
    }

    bool RunBackendBenchmark(RHI::RHIType backend,
                             const char* label,
                             const char* tag,
                             const BenchmarkCLIArgs& args) {
        MemoryTelemetryRegistry::Get().ResetForTests();

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = args.EnableValidation;
        devDesc.ProbeTransientAliasingOnInit = true;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << label << " unavailable; skipping Core benchmark.\n";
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
                if (PhysicsEngine::IsInitialized()) {
                    PhysicsEngine::Shutdown();
                }
                if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                    JobSystem::Shutdown();
                }
            }
        } guard{ device };

        bool ok = true;
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();
        JobSystem::Init();
        PhysicsEngine::Init();
        auto& svc = RenderService::Get();
        ok &= Check(svc.Init(), std::string(label) + ": RenderService::Init failed");
        if (!ok) {
            return false;
        }

        // 1. Live .kitescene deserialization + extraction + render smoke across all 4 repo scenes
        const std::array<const char*, 4> liveScenes = {
            "Samples/Sandbox/Content/scenes/M15_Showcase.kitescene",
            "Samples/AnimationDemo/assets/scenes/HumanoidLocomotion.kitescene",
            "Samples/VFXDemo/assets/scenes/VFXGallery.kitescene",
            "Plugins/Vehicle/Content/Scenes/SampleVehicle.kitescene"
        };
        {
            constexpr uint32_t LiveW = 320u, LiveH = 180u;
            RHI::RHITexture liveCol, liveDep;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(LiveW, LiveH, RHI::RHITextureFormat::RGBA8_UNORM, "M30_LiveCol");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
            auto depDesc = RHI::RHITextureDesc::DepthStencil2D(LiveW, LiveH, RHI::RHITextureFormat::D32_FLOAT, "M30_LiveDep");
            ok &= Check(liveCol.Init(colDesc) && liveDep.Init(depDesc), std::string(label) + ": Live target init failed");

            for (const char* relScene : liveScenes) {
                Scene liveScene;
                std::string loadErr;
                ok &= Check(M30Bench::LoadLiveSceneWithHeadlessFallback(liveScene, relScene, loadErr),
                            std::string(label) + " live scene error: " + loadErr);
                if (!ok) break;

                RenderWorld liveWorld{};
                ExtractRenderWorldInto(liveScene, liveWorld, {});

                ViewRequest lreq{};
                lreq.Kind = RenderViewKind::Main;
                lreq.Width = LiveW;
                lreq.Height = LiveH;
                lreq.Camera = M30Bench::EvaluateBenchmarkCameraSpline(0.15, static_cast<float>(LiveW) / LiveH, 7.5f, 3.5f);
                lreq.ColorTarget = &liveCol;
                lreq.DepthTarget = &liveDep;
                lreq.CameraCut = true;
                lreq.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
                lreq.Settings.EnableClusteredLighting = true;
                lreq.Settings.EnableToneMapping = true;
                lreq.Settings.EnableTAA = false;
                lreq.Settings.EnableSkybox = false;
                ok &= Check(svc.RenderView(liveWorld, lreq).Success,
                            std::string(label) + " live scene RenderView failed for " + relScene);

                std::vector<uint8_t> px;
                ok &= Check(M30Bench::ReadbackTextureRGBA8(device, liveCol, RHI::RHIResourceLayout::ShaderResource, LiveW, LiveH, px),
                            std::string(label) + " live scene readback failed");
                ok &= Check(M30Bench::HasNonBlackPixels(px),
                            std::string(label) + " live scene blank output for " + relScene);
            }
        }

        // 2. Canonical Core M22-M29E Fixed-Timestep Spline Benchmark + Schema v2 JSON Export
        {
            auto scene = std::make_unique<Scene>();
            const auto handles = M30Bench::BuildCanonicalCoreScene(*scene, 8u, args.LightCount);

            // Physics bodies (M29D)
            PhysicsSettings psSettings{};
            psSettings.DeterministicSimulation = true;
            PhysicsScene physicsScene(psSettings);
            {
                BoxBodyProps floorProps{};
                floorProps.Position = { 0.0f, -0.5f, 0.0f };
                floorProps.HalfExtent = { 30.0f, 0.5f, 30.0f };
                floorProps.IsDynamic = false;
                physicsScene.CreateBox(floorProps);

                for (uint32_t b = 0; b < args.PhysicsBodies; ++b) {
                    SphereBodyProps sp{};
                    sp.Position = {
                        static_cast<float>((b % 10u) - 5.0f) * 1.1f,
                        2.5f + static_cast<float>(b / 10u) * 0.85f,
                        static_cast<float>((b % 5u) - 2.0f) * 1.1f
                    };
                    sp.Radius = 0.35f;
                    sp.IsDynamic = true;
                    physicsScene.CreateSphere(sp);
                }
            }

            // SIMD Animation Crowd (M29C)
            M30Bench::SIMDCrowdRig crowd;
            crowd.Init(args.ActorCount);

            RHI::RHITexture colTarget, depTarget;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(
                args.Width, args.Height, RHI::RHITextureFormat::RGBA8_UNORM, "M30_CoreCol");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
            auto depDesc = RHI::RHITextureDesc::DepthStencil2D(
                args.Width, args.Height, RHI::RHITextureFormat::D32_FLOAT, "M30_CoreDep");
            ok &= Check(colTarget.Init(colDesc) && depTarget.Init(depDesc),
                        std::string(label) + ": Core benchmark target init failed");
            if (!ok) {
                return false;
            }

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
            req.Settings.EnableDecals = true;
            req.Settings.EnableToneMapping = true;
            req.Settings.EnableTAA = true;
            req.Settings.EnableAsyncCompute = true;
            req.Settings.EnableSkybox = false;
            req.Settings.RenderScale = args.RenderScale;

            const uint32_t subsetDirty = std::min<uint32_t>(8u, static_cast<uint32_t>(handles.DynamicMeshEntities.size()));
            const uint64_t drainsBefore = device.GetQueueDrainCount();
            for (uint32_t f = 0; f < args.Frames; ++f) {
                const uint64_t frameIdx = static_cast<uint64_t>(f) + 1ull;
                prof.BeginFrame(frameIdx);

                physicsScene.Step(Timestep(1.0f / 60.0f));
                crowd.StepAll(static_cast<float>(f % 60u) / 60.0f);

                for (uint32_t m = 0; m < subsetDirty; ++m) {
                    const entt::entity ent = handles.DynamicMeshEntities[m];
                    auto& tr = scene->GetRegistry().get<TransformComponent>(ent);
                    tr.Translation.y = 0.65f + 0.15f * std::sin(static_cast<float>(f) * 0.1f + static_cast<float>(m));
                    scene->MarkTransformDirty(ent);
                }
                scene->UpdateWorldTransforms();

                req.Camera = M30Bench::EvaluateBenchmarkCameraSpline(
                    static_cast<double>(f) / static_cast<double>(std::max(1u, args.Frames)),
                    static_cast<float>(args.Width) / static_cast<float>(args.Height));
                req.CameraCut = (f == 0u);

                ExtractRenderWorldInto(*scene, world, {});
                const auto res = svc.RenderView(world, req);
                ok &= Check(res.Success, std::string(label) + ": Core benchmark RenderView failed at frame " + std::to_string(f));
                prof.EndFrame();
                if (!ok) break;
            }

            const uint64_t drainsDelta = device.GetQueueDrainCount() - drainsBefore;
            device.WaitIdle();
            // Render one trailing wait/consume tick via svc so the final in-flight GPU timestamp slots resolve cleanly
            device.PollCompletedSubmissions();
            prof.EndBenchmarkCapture();

            const uint64_t capturedFrames = prof.GetBenchmarkFrameCount();
            const auto cpuSummary = prof.GetBenchmarkCPUSummary();
            const auto gpuSummary = prof.GetBenchmarkGPUSummary();
            const auto cmdRecSummary = prof.GetBenchmarkCommandRecordSummary();
            const auto lastDiag = svc.GetLastFrameDiagnostics();

            ok &= Check(capturedFrames == args.Frames,
                        std::string(label) + ": expected capturedFrames == " + std::to_string(args.Frames));

            std::filesystem::path exportPath = args.ExportJsonPath.empty()
                ? (std::filesystem::temp_directory_path() / "KiteEngine" / "M30Bench" / (std::string("core_") + tag + ".json"))
                : AppendBackendSuffix(args.ExportJsonPath, tag);
            ok &= Check(prof.ExportSummaryJson(exportPath), std::string(label) + ": ExportSummaryJson failed");

            std::vector<uint8_t> finalPx;
            ok &= Check(M30Bench::ReadbackTextureRGBA8(
                            device, colTarget, RHI::RHIResourceLayout::ShaderResource, args.Width, args.Height, finalPx),
                        std::string(label) + ": Core benchmark final readback failed");
            ok &= Check(M30Bench::HasNonBlackPixels(finalPx),
                        std::string(label) + ": Core benchmark final frame is blank");

            if (args.ExportJsonPath.empty()) {
                std::error_code ec;
                std::filesystem::remove(exportPath, ec);
            }
            prof.BeginBenchmarkCapture({});
            prof.EndBenchmarkCapture();
            prof.ClearHistory();
            prof.SetEnabled(false);

            std::cout << "[INFO] " << label << " M30 Core Benchmark (" << args.Width << "x" << args.Height
                      << " @" << args.RenderScale << ", frames=" << capturedFrames
                      << ", actors=" << args.ActorCount << ", bodies=" << args.PhysicsBodies << ", lights=" << args.LightCount << "): "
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
                        std::string(label) + ": recorded unexpected NRI validation errors");
        }
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label << " M30 Core Benchmark Suite\n";
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    BenchmarkCLIArgs args{};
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
        } else if (std::strcmp(argv[i], "--actors") == 0 && i + 1 < argc) {
            args.ActorCount = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--bodies") == 0 && i + 1 < argc) {
            args.PhysicsBodies = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--lights") == 0 && i + 1 < argc) {
            args.LightCount = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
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

    std::cout << "=== KiteM30BenchmarkTests (frames=" << args.Frames << ", " << args.Width << "x" << args.Height
              << " @" << args.RenderScale << ", validation=" << (args.EnableValidation ? "ON" : "OFF") << ") ===\n";
    bool ok = true;
    if (args.RunD3D12) {
        ok &= Check(RunBackendBenchmark(RHI::RHIType::Direct3D12, "Direct3D12", "d3d12", args), "Direct3D12 Benchmark");
    }
    if (args.RunVulkan) {
        ok &= Check(RunBackendBenchmark(RHI::RHIType::Vulkan, "Vulkan", "vulkan", args), "Vulkan Benchmark");
    }
    MemoryTelemetryRegistry::Get().Shutdown();
    Log::Shutdown();

    if (!ok) {
        std::cerr << "[FAIL] KiteM30BenchmarkTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] All KiteM30BenchmarkTests checks passed.\n";
    return 0;
}
