#include "M30BenchmarkFixtures.hpp"
#include "M30OpenWorldFixture.hpp"

#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    using namespace Kite;

    struct SoakCLIArgs {
        uint32_t Frames = 16u;
        uint32_t Width = 640u;
        uint32_t Height = 360u;
        bool EnableValidation = true;
        bool RunD3D12 = true;
        bool RunVulkan = true;
        std::string ExportDir;
        std::string DriverVersion;
        std::string CommitHash;
    };

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
            return false;
        }
        return true;
    }

    uint64_t FindDomainCurrentBytes(const MemoryTelemetrySnapshot& snap, std::string_view name) {
        for (const auto& d : snap.Domains) {
            if (d.Name == name) return d.CurrentBytes;
        }
        return 0ull;
    }

    void PrintDeltaSummary(const char* label,
                           const char* suiteName,
                           uint32_t warmupFrames,
                           uint32_t totalFrames,
                           const MemoryTelemetrySnapshot& baseSnap,
                           const MemoryTelemetrySnapshot& endSnap) {
        const int64_t totalDelta = static_cast<int64_t>(endSnap.TotalPhysicalBytes) -
                                   static_cast<int64_t>(baseSnap.TotalPhysicalBytes);
        std::cout << "[INFO] " << label << " " << suiteName << " Soak (" << warmupFrames << ".." << totalFrames << "f): "
                  << "mem_delta_bytes=" << totalDelta
                  << " basePhysical=" << baseSnap.TotalPhysicalBytes
                  << " endPhysical=" << endSnap.TotalPhysicalBytes
                  << " peakPhysical=" << endSnap.TotalPhysicalPeakBytes
                  << " vram=" << endSnap.VRAMUsageBytes << "/" << endSnap.VRAMBudgetBytes
                  << "\n";
    }

    bool VerifyZeroMemoryDelta(const char* label,
                               const char* suiteName,
                               const MemoryTelemetrySnapshot& baseSnap,
                               const MemoryTelemetrySnapshot& endSnap) {
        bool ok = true;
        const int64_t totalDelta = static_cast<int64_t>(endSnap.TotalPhysicalBytes) -
                                   static_cast<int64_t>(baseSnap.TotalPhysicalBytes);
        ok &= Check(totalDelta == 0,
                    std::string(label) + " " + suiteName + " mem_delta_bytes must equal 0 (got " +
                    std::to_string(totalDelta) + ")");

        for (const char* dom : {
                 "RHI_Buffers",
                 "RHI_Textures",
                 "RHI_MemoryBlocks",
                 "VFXPools",
                 "RenderExtractionScratch",
                 "PhysicsTempAllocator" }) {
            const uint64_t b = FindDomainCurrentBytes(baseSnap, dom);
            const uint64_t e = FindDomainCurrentBytes(endSnap, dom);
            if (b != e) {
                std::cerr << "[FAIL] " << label << " " << suiteName << " domain '" << dom
                          << "' leaked delta: " << static_cast<int64_t>(e) - static_cast<int64_t>(b)
                          << " bytes (base=" << b << ", end=" << e << ")\n";
                ok = false;
            }
        }
        return ok;
    }

    bool RunCoreSoak(RHI::RHIType backend,
                     const char* label,
                     const char* tag,
                     const SoakCLIArgs& args) {
        MemoryTelemetryRegistry::Get().ResetForTests();

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = args.EnableValidation;
        devDesc.ProbeTransientAliasingOnInit = true;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << label << " unavailable; skipping Core soak.\n";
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
        ok &= Check(svc.Init(), std::string(label) + " CoreSoak: RenderService::Init failed");
        if (!ok) return false;

        auto scene = std::make_unique<Scene>();
        const auto handles = M30Bench::BuildCanonicalCoreScene(*scene, 8u, 32u);

        PhysicsSettings psSettings{};
        psSettings.DeterministicSimulation = true;
        PhysicsScene physicsScene(psSettings);
        {
            BoxBodyProps floorProps{};
            floorProps.Position = { 0.0f, -0.5f, 0.0f };
            floorProps.HalfExtent = { 30.0f, 0.5f, 30.0f };
            floorProps.IsDynamic = false;
            physicsScene.CreateBox(floorProps);
            for (uint32_t b = 0; b < 64u; ++b) {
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

        M30Bench::SIMDCrowdRig crowd;
        crowd.Init(32u);

        RHI::RHITexture colTarget, depTarget;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(
            args.Width, args.Height, RHI::RHITextureFormat::RGBA8_UNORM, "M30_SoakCoreCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
        auto depDesc = RHI::RHITextureDesc::DepthStencil2D(
            args.Width, args.Height, RHI::RHITextureFormat::D32_FLOAT, "M30_SoakCoreDep");
        ok &= Check(colTarget.Init(colDesc) && depTarget.Init(depDesc),
                    std::string(label) + " CoreSoak: target init failed");
        if (!ok) return false;

        auto& prof = ProfilerSession::Get();
        prof.ClearHistory();
        prof.SetPaused(false);
        prof.SetEnabled(true);
        const BenchmarkMetadata meta = M30Bench::PopulateHostBenchmarkMetadata(
            device, label, args.Width, args.Height, 1.0f, "High", args.DriverVersion, args.CommitHash);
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

        const uint32_t totalFrames = std::max(8u, args.Frames);
        const uint32_t warmupFrames = std::min(totalFrames / 2u, 20u);
        const uint32_t subsetDirty = std::min<uint32_t>(8u, static_cast<uint32_t>(handles.DynamicMeshEntities.size()));
        MemoryTelemetrySnapshot baseSnap{};
        bool capturedBase = false;

        for (uint32_t f = 0; f < totalFrames; ++f) {
            prof.BeginFrame(static_cast<uint64_t>(f) + 1ull);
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
                static_cast<double>(f) / static_cast<double>(totalFrames),
                static_cast<float>(args.Width) / static_cast<float>(args.Height));
            req.CameraCut = (f == 0u);

            ExtractRenderWorldInto(*scene, world, {});
            ok &= Check(svc.RenderView(world, req).Success,
                        std::string(label) + " CoreSoak RenderView failed at frame " + std::to_string(f));
            prof.EndFrame();
            if (!ok) break;

            if (f + 1u == warmupFrames) {
                device.WaitIdle();
                device.PollCompletedSubmissions();
                baseSnap = MemoryTelemetryRegistry::Get().GetSnapshot();
                capturedBase = true;
            }
        }

        device.WaitIdle();
        device.PollCompletedSubmissions();
        prof.EndBenchmarkCapture();

        const MemoryTelemetrySnapshot endSnap = MemoryTelemetryRegistry::Get().GetSnapshot();
        ok &= Check(capturedBase, std::string(label) + " CoreSoak baseline snapshot missing");
        if (capturedBase) {
            PrintDeltaSummary(label, "Core", warmupFrames, totalFrames, baseSnap, endSnap);
            ok &= VerifyZeroMemoryDelta(label, "Core", baseSnap, endSnap);
        }

        const auto physTemp = physicsScene.GetTempAllocatorStats();
        ok &= Check(physTemp.MallocFallbackCount == 0ull,
                    std::string(label) + " CoreSoak PhysicsTempAllocator malloc fallback must be 0");

        if (!args.ExportDir.empty()) {
            const std::filesystem::path dir(args.ExportDir);
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            const std::filesystem::path outPath = dir / (std::string("soak_core_") + tag + ".json");
            ok &= Check(prof.ExportSummaryJson(outPath),
                        std::string(label) + " CoreSoak ExportSummaryJson failed");
        }

        std::vector<uint8_t> px;
        ok &= Check(M30Bench::ReadbackTextureRGBA8(device, colTarget, RHI::RHIResourceLayout::ShaderResource,
                                                   args.Width, args.Height, px),
                    std::string(label) + " CoreSoak final readback failed");
        ok &= Check(M30Bench::HasNonBlackPixels(px),
                    std::string(label) + " CoreSoak final frame blank");

        prof.BeginBenchmarkCapture({});
        prof.EndBenchmarkCapture();
        prof.ClearHistory();
        prof.SetEnabled(false);

        if (args.EnableValidation) {
            ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore,
                        std::string(label) + " CoreSoak must record 0 NRI errors");
        }
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label << " M30 Core Soak (" << totalFrames << " frames)\n";
        return ok;
    }

    bool RunOpenWorldSoak(RHI::RHIType backend,
                          const char* label,
                          const char* tag,
                          const SoakCLIArgs& args) {
        MemoryTelemetryRegistry::Get().ResetForTests();

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = args.EnableValidation;
        devDesc.ProbeTransientAliasingOnInit = true;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << label << " unavailable; skipping OpenWorld soak.\n";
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
        ok &= Check(svc.Init(), std::string(label) + " OpenWorldSoak: RenderService::Init failed");
        if (!ok) return false;

        M30Bench::OpenWorldFixtureState ow;
        ok &= Check(ow.Init(1024u, 12u), std::string(label) + " OpenWorldSoak: OpenWorldFixture::Init failed");
        if (!ok) return false;

        RHI::RHITexture colTarget, depTarget;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(
            args.Width, args.Height, RHI::RHITextureFormat::RGBA8_UNORM, "M30_SoakOWCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
        auto depDesc = RHI::RHITextureDesc::DepthStencil2D(
            args.Width, args.Height, RHI::RHITextureFormat::D32_FLOAT, "M30_SoakOWDep");
        ok &= Check(colTarget.Init(colDesc) && depTarget.Init(depDesc),
                    std::string(label) + " OpenWorldSoak: target init failed");
        if (!ok) {
            ow.Shutdown();
            return false;
        }

        auto& prof = ProfilerSession::Get();
        prof.ClearHistory();
        prof.SetPaused(false);
        prof.SetEnabled(true);
        const BenchmarkMetadata meta = M30Bench::PopulateHostBenchmarkMetadata(
            device, label, args.Width, args.Height, 1.0f, "High", args.DriverVersion, args.CommitHash);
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

        const uint32_t totalFrames = std::max(8u, args.Frames);
        const uint32_t warmupFrames = std::min(totalFrames / 2u, 20u);
        MemoryTelemetrySnapshot baseSnap{};
        bool capturedBase = false;

        for (uint32_t f = 0; f < totalFrames; ++f) {
            prof.BeginFrame(static_cast<uint64_t>(f) + 1ull);
            req.Camera = M30Bench::EvaluateBenchmarkCameraSpline(
                static_cast<double>(f) / static_cast<double>(totalFrames),
                static_cast<float>(args.Width) / static_cast<float>(args.Height),
                16.0f, 6.5f);
            req.CameraCut = (f == 0u);
            ow.StepFixedTick(f, 1.0f / 60.0f, world);
            ok &= Check(svc.RenderView(world, req).Success,
                        std::string(label) + " OpenWorldSoak RenderView failed at frame " + std::to_string(f));
            prof.EndFrame();
            if (!ok) break;

            if (f + 1u == warmupFrames) {
                device.WaitIdle();
                device.PollCompletedSubmissions();
                baseSnap = MemoryTelemetryRegistry::Get().GetSnapshot();
                capturedBase = true;
            }
        }

        device.WaitIdle();
        device.PollCompletedSubmissions();
        prof.EndBenchmarkCapture();

        const MemoryTelemetrySnapshot endSnap = MemoryTelemetryRegistry::Get().GetSnapshot();
        ok &= Check(capturedBase, std::string(label) + " OpenWorldSoak baseline snapshot missing");
        if (capturedBase) {
            PrintDeltaSummary(label, "OpenWorld", warmupFrames, totalFrames, baseSnap, endSnap);
            ok &= VerifyZeroMemoryDelta(label, "OpenWorld", baseSnap, endSnap);
        }

        if (!args.ExportDir.empty()) {
            const std::filesystem::path dir(args.ExportDir);
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            const std::filesystem::path outPath = dir / (std::string("soak_openworld_") + tag + ".json");
            ok &= Check(prof.ExportSummaryJson(outPath),
                        std::string(label) + " OpenWorldSoak ExportSummaryJson failed");
        }

        std::vector<uint8_t> px;
        ok &= Check(M30Bench::ReadbackTextureRGBA8(device, colTarget, RHI::RHIResourceLayout::ShaderResource,
                                                   args.Width, args.Height, px),
                    std::string(label) + " OpenWorldSoak final readback failed");
        ok &= Check(M30Bench::HasNonBlackPixels(px),
                    std::string(label) + " OpenWorldSoak final frame blank");

        prof.BeginBenchmarkCapture({});
        prof.EndBenchmarkCapture();
        prof.ClearHistory();
        prof.SetEnabled(false);
        ow.Shutdown();

        if (args.EnableValidation) {
            ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore,
                        std::string(label) + " OpenWorldSoak must record 0 NRI errors");
        }
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label << " M30 OpenWorld Soak (" << totalFrames << " frames)\n";
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    SoakCLIArgs args{};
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
        } else if (std::strcmp(argv[i], "--no-validation") == 0) {
            args.EnableValidation = false;
        } else if (std::strcmp(argv[i], "--export-dir") == 0 && i + 1 < argc) {
            args.ExportDir = argv[++i];
        } else if (std::strcmp(argv[i], "--driver-version") == 0 && i + 1 < argc) {
            args.DriverVersion = argv[++i];
        } else if (std::strcmp(argv[i], "--commit-hash") == 0 && i + 1 < argc) {
            args.CommitHash = argv[++i];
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

    std::cout << "=== KiteM30SoakTests (frames=" << args.Frames << ", " << args.Width << "x" << args.Height
              << ", validation=" << (args.EnableValidation ? "ON" : "OFF") << ") ===\n";
    bool ok = true;
    if (args.RunD3D12) {
        ok &= Check(RunCoreSoak(RHI::RHIType::Direct3D12, "Direct3D12", "d3d12", args), "CoreSoak(Direct3D12)");
        ok &= Check(RunOpenWorldSoak(RHI::RHIType::Direct3D12, "Direct3D12", "d3d12", args), "OpenWorldSoak(Direct3D12)");
    }
    if (args.RunVulkan) {
        ok &= Check(RunCoreSoak(RHI::RHIType::Vulkan, "Vulkan", "vulkan", args), "CoreSoak(Vulkan)");
        ok &= Check(RunOpenWorldSoak(RHI::RHIType::Vulkan, "Vulkan", "vulkan", args), "OpenWorldSoak(Vulkan)");
    }
    MemoryTelemetryRegistry::Get().Shutdown();
    Log::Shutdown();

    if (!ok) {
        std::cerr << "[FAIL] KiteM30SoakTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] All KiteM30SoakTests checks passed.\n";
    return 0;
}
