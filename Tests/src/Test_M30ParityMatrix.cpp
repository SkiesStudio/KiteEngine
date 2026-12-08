#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "Test_ImageParityHelper.hpp"
#include "M30BenchmarkFixtures.hpp"
#include "M30OpenWorldFixture.hpp"

#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    using namespace Kite;

    constexpr uint32_t kParityWidth = 512u;
    constexpr uint32_t kParityHeight = 288u;

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
            return false;
        }
        return true;
    }

    bool ContainsString(const std::vector<std::string>& list, const std::string& needle) {
        return std::find(list.begin(), list.end(), needle) != list.end();
    }

    RHI::RHIDeviceCapabilities MakeModernBaselineCaps(RHI::RHIType backend) {
        RHI::RHIDeviceCapabilities caps{};
        caps.ActiveBackend = backend;
        caps.SupportsComputeShaders = true;
        caps.SupportsTimestampQueries = true;
        caps.SupportsDescriptorSets = true;
        caps.SupportsStorageTextures = true;
        caps.SupportsHDRFormats = true;
        caps.SupportsMSAATargets = true;
        caps.IsRayTracingSupported = true;
        caps.MaxDrawIndirectCount = 4096u;
        caps.SupportsDrawIndirectCount = true;
        caps.SupportsVisibilityBufferFormats = true;
        caps.IsBindlessSupported = true;
        caps.BindlessTier = 1u;
        caps.IsMeshShaderSupported = true;
        caps.SupportsMeshShaderInterface = true;
        caps.SupportsShaderModel66 = true;
        caps.SupportsInt64ImageAtomics = true;
        caps.SupportsR64UIntStorageTexture = true;
        caps.SupportsInt64BufferAtomics = true;
        caps.SupportsR32UIntStorageAtomics = true;
        caps.MaxTextureDimension2D = 16384u;
        return caps;
    }

    bool TestPolicyCapabilityFallbackMatrix() {
        bool ok = true;
        for (const RHI::RHIType backend : { RHI::RHIType::Direct3D12, RHI::RHIType::Vulkan }) {
            const char* tag = (backend == RHI::RHIType::Direct3D12) ? "D3D12" : "Vulkan";

            // 1. RayTracing hardware present -> still gated to Fallback until M16 RT pass
            {
                const auto caps = MakeModernBaselineCaps(backend);
                const auto policy = RenderBackendPolicy::FromDevice(caps);
                ok &= Check(policy.GetDecision(BackendFeature::RayTracing).State == BackendFeatureState::Fallback,
                            std::string(tag) + ": RayTracing state expected Fallback");

                SceneRenderSettings authored{};
                authored.EnableRayTracing = true;
                const auto resolved = policy.ResolveSettings(authored);
                const auto fallbacks = policy.CollectFallbacks(authored);
                ok &= Check(!resolved.EnableRayTracing, std::string(tag) + ": EnableRayTracing expected false");
                ok &= Check(ContainsString(fallbacks, "ray_tracing_deferred:m16_rt_gated_using_raster_fallback"),
                            std::string(tag) + ": Missing RT fallback diagnostic");
            }

            // 2. CPUForward downgrade when MaxDrawIndirectCount == 0 (plus MeshShaders = false for VisibilityMeshShader)
            {
                auto caps = MakeModernBaselineCaps(backend);
                caps.MaxDrawIndirectCount = 0u;
                caps.SupportsDrawIndirectCount = false;
                const auto policy = RenderBackendPolicy::FromDevice(caps);
                ok &= Check(policy.GetDecision(BackendFeature::IndexedIndirect).State == BackendFeatureState::Fallback,
                            std::string(tag) + ": IndexedIndirect expected Fallback when MaxDrawIndirectCount == 0");

                for (const auto mode : { GeometryVisibilityMode::VisibilityIndexed,
                                         GeometryVisibilityMode::GPUIndirectLOD }) {
                    SceneRenderSettings authored{};
                    authored.GeometryRouteMode = mode;
                    const auto resolved = policy.ResolveSettings(authored);
                    ok &= Check(resolved.GeometryRouteMode == GeometryVisibilityMode::CPUForward,
                                std::string(tag) + ": GeometryRouteMode expected downgrade to CPUForward");
                }

                caps.IsMeshShaderSupported = false;
                caps.SupportsMeshShaderInterface = false;
                const auto policyNoMeshOrIndirect = RenderBackendPolicy::FromDevice(caps);
                SceneRenderSettings authoredMesh{};
                authoredMesh.GeometryRouteMode = GeometryVisibilityMode::VisibilityMeshShader;
                ok &= Check(policyNoMeshOrIndirect.ResolveSettings(authoredMesh).GeometryRouteMode == GeometryVisibilityMode::CPUForward,
                            std::string(tag) + ": VisibilityMeshShader expected downgrade to CPUForward when MeshShaders & IndexedIndirect unavailable");
            }

            // 3. BindlessTier = 0 fallback
            {
                auto caps = MakeModernBaselineCaps(backend);
                caps.IsBindlessSupported = false;
                caps.BindlessTier = 0u;
                const auto policy = RenderBackendPolicy::FromDevice(caps);
                ok &= Check(policy.GetDecision(BackendFeature::BindlessMaterials).State == BackendFeatureState::Fallback,
                            std::string(tag) + ": BindlessMaterials expected Fallback");

                SceneRenderSettings authored{};
                authored.EnableBindlessMaterials = true;
                const auto resolved = policy.ResolveSettings(authored);
                const auto fallbacks = policy.CollectFallbacks(authored);
                ok &= Check(!resolved.EnableBindlessMaterials,
                            std::string(tag) + ": EnableBindlessMaterials expected false when BindlessTier == 0");
                ok &= Check(ContainsString(fallbacks, "bindless_materials_disabled:bindless_unavailable"),
                            std::string(tag) + ": Missing bindless fallback diagnostic");
            }

            // 4. MeshShaders = false downgrade (VisibilityMeshShader -> VisibilityIndexed)
            {
                auto caps = MakeModernBaselineCaps(backend);
                caps.IsMeshShaderSupported = false;
                caps.SupportsMeshShaderInterface = false;
                const auto policy = RenderBackendPolicy::FromDevice(caps);
                ok &= Check(policy.GetDecision(BackendFeature::MeshShaders).State == BackendFeatureState::Unavailable,
                            std::string(tag) + ": MeshShaders expected Unavailable");

                SceneRenderSettings authored{};
                authored.GeometryRouteMode = GeometryVisibilityMode::VisibilityMeshShader;
                const auto resolved = policy.ResolveSettings(authored);
                ok &= Check(resolved.GeometryRouteMode == GeometryVisibilityMode::VisibilityIndexed,
                            std::string(tag) + ": VisibilityMeshShader expected downgrade to VisibilityIndexed");
            }

            // 5. SoftwareRasterizer64 capability tiers (buffer fallback vs unavailable)
            {
                auto caps = MakeModernBaselineCaps(backend);
                caps.SupportsInt64ImageAtomics = false;
                caps.SupportsR64UIntStorageTexture = false;
                caps.SupportsInt64BufferAtomics = true;
                auto policy = RenderBackendPolicy::FromDevice(caps);
                ok &= Check(policy.GetDecision(BackendFeature::SoftwareRasterizer64).State == BackendFeatureState::Fallback,
                            std::string(tag) + ": SoftwareRasterizer64 expected Fallback with buffer atomics only");

                caps.SupportsInt64BufferAtomics = false;
                policy = RenderBackendPolicy::FromDevice(caps);
                ok &= Check(policy.GetDecision(BackendFeature::SoftwareRasterizer64).State == BackendFeatureState::Unavailable,
                            std::string(tag) + ": SoftwareRasterizer64 expected Unavailable without 64-bit atomics");
            }

            // 6. VirtualShadowMaps fallback when R32_UINT atomics absent OR ForceM23Shadows = true
            {
                auto capsNoAtomics = MakeModernBaselineCaps(backend);
                capsNoAtomics.SupportsR32UIntStorageAtomics = false;
                const auto policyNoAtomics = RenderBackendPolicy::FromDevice(capsNoAtomics);
                ok &= Check(policyNoAtomics.GetDecision(BackendFeature::VirtualShadowMaps).State == BackendFeatureState::Fallback,
                            std::string(tag) + ": VSM expected Fallback without R32_UINT atomics");

                SceneRenderSettings authored{};
                authored.EnableShadows = true;
                authored.EnableVirtualShadowMaps = true;
                ok &= Check(!policyNoAtomics.ResolveSettings(authored).EnableVirtualShadowMaps,
                            std::string(tag) + ": VSM expected disabled when R32_UINT atomics absent");

                const auto policyFull = RenderBackendPolicy::FromDevice(MakeModernBaselineCaps(backend));
                authored.ForceM23Shadows = true;
                ok &= Check(!policyFull.ResolveSettings(authored).EnableVirtualShadowMaps,
                            std::string(tag) + ": VSM expected disabled when ForceM23Shadows == true");
            }
        }
        return ok;
    }

    struct CapturedSessionImages {
        bool Available = false;
        std::vector<uint8_t> CoreStatic;
        std::vector<uint8_t> CoreTemporal;
        std::vector<uint8_t> OpenWorld;
    };

    bool RunLiveCaptureSession(RHI::RHIType backend,
                               const char* backendLabel,
                               bool multiQueueAliased,
                               bool enableValidation,
                               bool runLiveFallbackChecks,
                               CapturedSessionImages& outImages) {
        MemoryTelemetryRegistry::Get().ResetForTests();

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = enableValidation;
        devDesc.ProbeTransientAliasingOnInit = multiQueueAliased;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << backendLabel << " unavailable; skipping parity session.\n";
            outImages.Available = false;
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

        const char* modeLabel = multiQueueAliased ? "MultiQueueAliased" : "SingleQueueUnaliased";
        const std::string prefix = std::string(backendLabel) + " [" + modeLabel + "]";

        bool ok = true;
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();
        JobSystem::Init();
        PhysicsEngine::Init();
        auto& svc = RenderService::Get();
        ok &= Check(svc.Init(), prefix + ": RenderService::Init failed");
        if (!ok) {
            return false;
        }

        {
            RHI::RHITexture colTarget, depTarget;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(
                kParityWidth, kParityHeight, RHI::RHITextureFormat::RGBA8_UNORM, "M30_ParityCol");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
            auto depDesc = RHI::RHITextureDesc::DepthStencil2D(
                kParityWidth, kParityHeight, RHI::RHITextureFormat::D32_FLOAT, "M30_ParityDep");
            ok &= Check(colTarget.Init(colDesc) && depTarget.Init(depDesc),
                        prefix + ": Target texture init failed");
            if (!ok) {
                return false;
            }

            // 1. Core Static & Core Temporal
            {
                auto scene = std::make_unique<Scene>();
                M30Bench::BuildCanonicalCoreScene(*scene, 8u, 16u);
                scene->UpdateWorldTransforms();

                RenderWorld world{};
                ExtractRenderWorldInto(*scene, world, {});

                ViewRequest staticReq{};
                staticReq.Kind = RenderViewKind::Main;
                staticReq.Width = kParityWidth;
                staticReq.Height = kParityHeight;
                staticReq.ColorTarget = &colTarget;
                staticReq.DepthTarget = &depTarget;
                staticReq.Camera = M30Bench::EvaluateBenchmarkCameraSpline(
                    0.25, static_cast<float>(kParityWidth) / static_cast<float>(kParityHeight));
                staticReq.CameraCut = true;
                staticReq.TransformsCurrent = true;
                staticReq.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
                staticReq.Settings.EnableClusteredLighting = true;
                staticReq.Settings.EnableDecals = true;
                staticReq.Settings.EnableShadows = true;
                staticReq.Settings.EnableToneMapping = true;
                staticReq.Settings.EnableTAA = false;
                staticReq.Settings.EnableGTAO = false;
                staticReq.Settings.EnableVolumetricFog = false;
                staticReq.Settings.EnableSkybox = false;
                staticReq.Settings.EnableAsyncCompute = multiQueueAliased;
                staticReq.Settings.RenderScale = 1.0f;

                ok &= Check(svc.RenderView(world, staticReq).Success,
                            prefix + ": CoreStatic RenderView failed");
                ok &= Check(M30Bench::ReadbackTextureRGBA8(
                                device, colTarget, RHI::RHIResourceLayout::ShaderResource,
                                kParityWidth, kParityHeight, outImages.CoreStatic),
                            prefix + ": CoreStatic readback failed");
                ok &= Check(M30Bench::HasNonBlackPixels(outImages.CoreStatic),
                            prefix + ": CoreStatic output is completely black");

                // Core Temporal (4 frames)
                ViewRequest tempReq = staticReq;
                tempReq.Settings.EnableGTAO = true;
                tempReq.Settings.EnableVolumetricFog = true;
                tempReq.Settings.EnableTAA = true;
                for (uint32_t f = 0; f < 4u; ++f) {
                    tempReq.Camera = M30Bench::EvaluateBenchmarkCameraSpline(
                        0.25 + static_cast<double>(f) / 64.0,
                        static_cast<float>(kParityWidth) / static_cast<float>(kParityHeight));
                    tempReq.CameraCut = (f == 0u);
                    ok &= Check(svc.RenderView(world, tempReq).Success,
                                prefix + ": CoreTemporal RenderView failed at frame " + std::to_string(f));
                    if (!ok) break;
                }
                ok &= Check(M30Bench::ReadbackTextureRGBA8(
                                device, colTarget, RHI::RHIResourceLayout::ShaderResource,
                                kParityWidth, kParityHeight, outImages.CoreTemporal),
                            prefix + ": CoreTemporal readback failed");
                ok &= Check(M30Bench::HasNonBlackPixels(outImages.CoreTemporal),
                            prefix + ": CoreTemporal output is completely black");

                // Optional M30-B1.2 Live GPU Fallback Verification
                if (runLiveFallbackChecks) {
                    ViewRequest fbReq = staticReq;
                    fbReq.CameraCut = true;
                    fbReq.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
                    fbReq.Settings.EnableBindlessMaterials = false;
                    fbReq.Settings.ForceM23Shadows = true;
                    fbReq.Settings.EnableVirtualShadowMaps = true;
                    fbReq.Settings.ForceNaniteSWBufferFallback = true;
                    fbReq.Settings.EnableRayTracing = true;
                    fbReq.Settings.ForceRayTracingRasterFallback = true;
                    fbReq.Settings.EnableAsyncCompute = false;

                    const auto fbRes = svc.RenderView(world, fbReq);
                    ok &= Check(fbRes.Success, prefix + ": Live fallback RenderView failed");

                    std::vector<uint8_t> fbPx;
                    ok &= Check(M30Bench::ReadbackTextureRGBA8(
                                    device, colTarget, RHI::RHIResourceLayout::ShaderResource,
                                    kParityWidth, kParityHeight, fbPx),
                                prefix + ": Live fallback readback failed");
                    ok &= Check(M30Bench::HasNonBlackPixels(fbPx),
                                prefix + ": Live fallback output is completely black");

                    const auto diag = svc.GetLastFrameDiagnostics();
                    ok &= Check(!diag.VSMTelemetry.Active,
                                prefix + ": Expected VSMTelemetry.Active == false under ForceM23Shadows");
                    ok &= Check(!diag.MultiQueueTelemetry.AsyncComputeUsed,
                                prefix + ": Expected AsyncComputeUsed == false under SingleQueue fallback");
                    ok &= Check(ContainsString(diag.Fallbacks, "ray_tracing_forced_raster_fallback") ||
                                ContainsString(diag.Fallbacks, "ray_tracing_deferred:m16_rt_gated_using_raster_fallback"),
                                prefix + ": Missing live RayTracing fallback reason in diagnostics");
                }
            }

            // 2. OpenWorld (4 fixed ticks)
            {
                M30Bench::OpenWorldFixtureState ow;
                ow.Init(256u, 32u);

                ViewRequest owReq{};
                owReq.Kind = RenderViewKind::Main;
                owReq.Width = kParityWidth;
                owReq.Height = kParityHeight;
                owReq.ColorTarget = &colTarget;
                owReq.DepthTarget = &depTarget;
                owReq.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
                owReq.Settings.EnableClusteredLighting = true;
                owReq.Settings.EnableGTAO = true;
                owReq.Settings.EnableVolumetricFog = true;
                owReq.Settings.EnableDecals = true;
                owReq.Settings.EnableShadows = true;
                owReq.Settings.EnableToneMapping = true;
                owReq.Settings.EnableTAA = true;
                owReq.Settings.EnableSkybox = false;
                owReq.Settings.EnableAsyncCompute = multiQueueAliased;
                owReq.Settings.RenderScale = 1.0f;

                RenderWorld owWorld{};
                for (uint32_t f = 0; f < 4u; ++f) {
                    ow.StepFixedTick(f, 1.0f / 60.0f, owWorld);
                    owReq.Camera = M30Bench::EvaluateBenchmarkCameraSpline(
                        0.15 + static_cast<double>(f) / 64.0,
                        static_cast<float>(kParityWidth) / static_cast<float>(kParityHeight),
                        24.0f, 10.5f, { 0.0f, 1.5f, 0.0f });
                    owReq.CameraCut = (f == 0u);
                    ok &= Check(svc.RenderView(owWorld, owReq).Success,
                                prefix + ": OpenWorld RenderView failed at tick " + std::to_string(f));
                    if (!ok) break;
                }
                ok &= Check(M30Bench::ReadbackTextureRGBA8(
                                device, colTarget, RHI::RHIResourceLayout::ShaderResource,
                                kParityWidth, kParityHeight, outImages.OpenWorld),
                            prefix + ": OpenWorld readback failed");
                ok &= Check(M30Bench::HasNonBlackPixels(outImages.OpenWorld),
                            prefix + ": OpenWorld output is completely black");
                ow.Shutdown();
            }
        }

        device.WaitIdle();
        const uint64_t errAfter = RHI::GetRHIValidationErrorCount();
        ok &= Check(errAfter == errBefore,
                    prefix + ": Expected 0 new NRI validation errors, got " + std::to_string(errAfter - errBefore));
        outImages.Available = true;
        return ok;
    }

    bool CompareAndLogParity(const std::string& caseName,
                             const std::vector<uint8_t>& imgA,
                             const std::vector<uint8_t>& imgB,
                             TestParity::ParityPassKind passKind) {
        const auto metrics = TestParity::ComputeImageParityRGBA8(imgA, imgB, kParityWidth, kParityHeight);
        const auto thresholds = TestParity::DefaultThresholds(passKind);
        const bool pass = TestParity::EvaluateParity(metrics, thresholds);

        std::cout << std::fixed << std::setprecision(3)
                  << "[PARITY] " << caseName
                  << ": PSNR=" << metrics.PSNR << " dB"
                  << " SSIM=" << metrics.SSIM
                  << " Max=" << static_cast<uint32_t>(metrics.MaxChannelDelta)
                  << " P995=" << static_cast<uint32_t>(metrics.P995ChannelDelta)
                  << " P999=" << static_cast<uint32_t>(metrics.P999ChannelDelta)
                  << " MAE=" << metrics.MeanAbsError
                  << " => " << (pass ? "PASS" : "FAIL") << "\n";

        if (!pass) {
            std::error_code ec;
            std::filesystem::create_directories("artifacts/m30_parity", ec);
            const std::filesystem::path diffPath = std::filesystem::path("artifacts/m30_parity") / (caseName + ".png");
            if (TestParity::SaveParityDiffPNG(diffPath, imgA.data(), imgB.data(), kParityWidth, kParityHeight, 8u)) {
                std::cerr << "[PARITY] Saved diff image: " << diffPath.string() << "\n";
            }
        }
        return pass;
    }

} // namespace

int main(int argc, char* argv[]) {
    bool enableValidation =
#if defined(NDEBUG)
        false;
#else
        true;
#endif
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--no-validation") {
            enableValidation = false;
        } else if (std::string(argv[i]) == "--validation") {
            enableValidation = true;
        }
    }

    bool ok = true;
    ok &= TestPolicyCapabilityFallbackMatrix();

    CapturedSessionImages d3dSingle{}, d3dMulti{}, vkSingle{}, vkMulti{};
    ok &= RunLiveCaptureSession(RHI::RHIType::Direct3D12, "D3D12", false, enableValidation, true, d3dSingle);
    ok &= RunLiveCaptureSession(RHI::RHIType::Direct3D12, "D3D12", true, enableValidation, false, d3dMulti);
    ok &= RunLiveCaptureSession(RHI::RHIType::Vulkan, "Vulkan", false, enableValidation, true, vkSingle);
    ok &= RunLiveCaptureSession(RHI::RHIType::Vulkan, "Vulkan", true, enableValidation, false, vkMulti);

    if (d3dSingle.Available && d3dMulti.Available) {
        ok &= CompareAndLogParity("D3D12_SingleQueue_vs_MultiQueue_CoreStatic",
                                  d3dSingle.CoreStatic, d3dMulti.CoreStatic,
                                  TestParity::ParityPassKind::StaticDeterministic);
        ok &= CompareAndLogParity("D3D12_SingleQueue_vs_MultiQueue_CoreTemporal",
                                  d3dSingle.CoreTemporal, d3dMulti.CoreTemporal,
                                  TestParity::ParityPassKind::TemporalOrStochastic);
        ok &= CompareAndLogParity("D3D12_SingleQueue_vs_MultiQueue_OpenWorld",
                                  d3dSingle.OpenWorld, d3dMulti.OpenWorld,
                                  TestParity::ParityPassKind::TemporalOrStochastic);
    }
    if (vkSingle.Available && vkMulti.Available) {
        ok &= CompareAndLogParity("Vulkan_SingleQueue_vs_MultiQueue_CoreStatic",
                                  vkSingle.CoreStatic, vkMulti.CoreStatic,
                                  TestParity::ParityPassKind::StaticDeterministic);
        ok &= CompareAndLogParity("Vulkan_SingleQueue_vs_MultiQueue_CoreTemporal",
                                  vkSingle.CoreTemporal, vkMulti.CoreTemporal,
                                  TestParity::ParityPassKind::TemporalOrStochastic);
        ok &= CompareAndLogParity("Vulkan_SingleQueue_vs_MultiQueue_OpenWorld",
                                  vkSingle.OpenWorld, vkMulti.OpenWorld,
                                  TestParity::ParityPassKind::TemporalOrStochastic);
    }
    if (d3dMulti.Available && vkMulti.Available) {
        ok &= CompareAndLogParity("D3D12_vs_Vulkan_CoreStatic",
                                  d3dMulti.CoreStatic, vkMulti.CoreStatic,
                                  TestParity::ParityPassKind::StaticDeterministic);
        ok &= CompareAndLogParity("D3D12_vs_Vulkan_CoreTemporal",
                                  d3dMulti.CoreTemporal, vkMulti.CoreTemporal,
                                  TestParity::ParityPassKind::TemporalOrStochastic);
        ok &= CompareAndLogParity("D3D12_vs_Vulkan_OpenWorld",
                                  d3dMulti.OpenWorld, vkMulti.OpenWorld,
                                  TestParity::ParityPassKind::TemporalOrStochastic);
    }

    return ok ? 0 : 1;
}
