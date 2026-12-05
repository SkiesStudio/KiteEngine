#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderCapabilities.hpp>
#include <Kite/RenderFeature.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <concepts>
#include <filesystem>
#include <glm/gtc/matrix_transform.hpp>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    bool Check(bool cond, const char* msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    template<typename T>
    concept HasLegacyAlbedoPath = requires(const T& m) {
        m.AlbedoPath;
    };

    template<typename T>
    concept HasCanonicalAlbedoMapPath = requires(const T& m) {
        m.AlbedoMapPath;
    };

    static_assert(!HasLegacyAlbedoPath<Kite::RenderMaterialData>,
                  "M29B-A1.2a: RenderMaterialData::AlbedoPath must stay retired");
    static_assert(HasCanonicalAlbedoMapPath<Kite::RenderMaterialData>,
                  "M29B-A1.2a: RenderMaterialData::AlbedoMapPath must exist");

    struct FeatureTraceLog {
        std::vector<std::string> SetupOrder;
        std::vector<std::string> RegisteredPasses;
        std::vector<std::string> PublishedDiagnostics;
    };

    class MockRenderFeature final : public Kite::IRenderFeature {
    public:
        MockRenderFeature(std::string name,
                          Kite::RenderFeatureStage stage,
                          bool enabled,
                          Kite::RenderFrameSchedulePhase targetPhase,
                          std::string passName,
                          FeatureTraceLog& log)
            : m_Name(std::move(name)),
              m_Stage(stage),
              m_Enabled(enabled),
              m_TargetPhase(targetPhase),
              m_PassName(std::move(passName)),
              m_Log(log) {}

        const char* GetName() const override { return m_Name.c_str(); }
        Kite::RenderFeatureStage GetStage() const override { return m_Stage; }
        bool IsEnabled(const Kite::RenderFeatureContext&) const override { return m_Enabled; }

        void Setup(Kite::RenderFeatureContext&) override {
            m_Log.SetupOrder.push_back(m_Name);
        }

        void RegisterPhasePasses(Kite::RenderFrameSchedulePhase phase,
                                 Kite::RenderFeatureContext&,
                                 Kite::RenderPassScheduler&) override {
            if (phase == m_TargetPhase) {
                m_Log.RegisteredPasses.push_back(m_PassName);
            }
        }

        void PublishDiagnostics(Kite::RenderFeatureContext&) override {
            m_Log.PublishedDiagnostics.push_back(m_Name);
        }

    private:
        std::string m_Name;
        Kite::RenderFeatureStage m_Stage;
        bool m_Enabled;
        Kite::RenderFrameSchedulePhase m_TargetPhase;
        std::string m_PassName;
        FeatureTraceLog& m_Log;
    };

    bool TestRenderFeatureRegistryAndModularity() {
        using namespace Kite;
        bool ok = true;

        RenderFeatureRegistry builtIns;
        RegisterBuiltInRenderFeatures(builtIns);
        ok &= Check(builtIns.Size() == 6u, "RegisterBuiltInRenderFeatures must register 6 features");

        const std::vector<std::string> expectedNames = {
            "VirtualShadowFeature",
            "VisibilityGeometryFeature",
            "ForwardOpaqueFeature",
            "LightingReflectionsFeature",
            "AtmospherePostFeature",
            "VFXFeature"
        };
        ok &= Check(builtIns.GetRegisteredFeatureNames() == expectedNames,
                    "Built-in features must register in canonical stage order");
        for (const auto& name : expectedNames) {
            ok &= Check(builtIns.FindByName(name) != nullptr, "FindByName must locate built-in feature");
        }
        ok &= Check(builtIns.FindByName("NonExistentFeature") == nullptr,
                    "FindByName must return nullptr for unknown feature");

        FeatureTraceLog trace;
        RenderFeatureRegistry custom;
        custom.Register(std::make_unique<MockRenderFeature>(
            "LateCustom", RenderFeatureStage::AtmospherePost, true,
            RenderFrameSchedulePhase::ParticlesAndPost, "Pass_Late", trace));
        custom.Register(std::make_unique<MockRenderFeature>(
            "DisabledCustom", RenderFeatureStage::Shadow, false,
            RenderFrameSchedulePhase::EarlyVFXCompute, "Pass_Disabled", trace));
        custom.Register(std::make_unique<MockRenderFeature>(
            "EarlyCustom", RenderFeatureStage::Shadow, true,
            RenderFrameSchedulePhase::VirtualShadow, "Pass_Early", trace));
        custom.Register(std::make_unique<MockRenderFeature>(
            "MidCustom", RenderFeatureStage::LightingReflections, true,
            RenderFrameSchedulePhase::VirtualShadow, "Pass_Mid", trace));

        const std::vector<std::string> expectedCustomOrder = {
            "DisabledCustom",
            "EarlyCustom",
            "MidCustom",
            "LateCustom"
        };
        ok &= Check(custom.GetRegisteredFeatureNames() == expectedCustomOrder,
                    "RenderFeatureRegistry must preserve stage sorting + insertion order tie-break");

        RenderFeatureContext ctx{};
        RenderPassScheduler scheduler;
        custom.SetupAll(ctx);
        custom.RegisterAllPasses(ctx, scheduler);
        custom.PublishAllDiagnostics(ctx);

        const std::vector<std::string> expectedActive = { "EarlyCustom", "MidCustom", "LateCustom" };
        ok &= Check(trace.SetupOrder == expectedActive,
                    "Disabled feature must be skipped during SetupAll");
        ok &= Check(trace.PublishedDiagnostics == expectedActive,
                    "Disabled feature must be skipped during PublishAllDiagnostics");

        const std::vector<std::string> expectedPasses = { "Pass_Early", "Pass_Mid", "Pass_Late" };
        ok &= Check(trace.RegisteredPasses == expectedPasses,
                    "RegisterAllPasses must invoke enabled features in phase + stage order");

        return ok;
    }

    bool TestCapabilitiesAndRetirementContracts() {
        using namespace Kite;
        bool ok = true;

        // Synthetic full-featured D3D12 device capabilities
        RHI::RHIDeviceCapabilities d3dCaps{};
        d3dCaps.ActiveBackend = RHI::RHIType::Direct3D12;
        d3dCaps.DedicatedVideoMemory = 8ull * 1024ull * 1024ull * 1024ull;
        d3dCaps.SupportsComputeShaders = true;
        d3dCaps.SupportsStorageTextures = true;
        d3dCaps.SupportsTimestampQueries = true;
        d3dCaps.SupportsDescriptorSets = true;
        d3dCaps.SupportsHDRFormats = true;
        d3dCaps.SupportsMSAATargets = true;
        d3dCaps.SupportsDrawIndirectCount = true;
        d3dCaps.SupportsVisibilityBufferFormats = true;
        d3dCaps.IsMeshShaderSupported = true;
        d3dCaps.SupportsMeshShaderInterface = true;
        d3dCaps.IsBindlessSupported = true;
        d3dCaps.BindlessTier = 2u;
        d3dCaps.IsRayTracingSupported = true;
        d3dCaps.RayTracingTier = 3u;
        d3dCaps.SupportsWaveOpsCompute = true;

        const auto d3dPolicy = RenderBackendPolicy::FromDevice(d3dCaps);
        const auto d3dFromDev = QueryRendererCapabilities(d3dCaps);
        const auto d3dFromPair = QueryRendererCapabilities(d3dCaps, d3dPolicy);

        ok &= Check(d3dFromDev.Backend == RendererBackendType::ModernRHI_D3D12,
                    "D3D12 RHIType must map to ModernRHI_D3D12");
        ok &= Check(d3dFromDev.SupportsMeshShaders == d3dPolicy.Supports(BackendFeature::MeshShaders) &&
                    d3dFromDev.SupportsMeshShaders,
                    "QueryRendererCapabilities must surface MeshShaders from device policy");
        ok &= Check(d3dFromDev.SupportsBindlessMaterials == d3dPolicy.Supports(BackendFeature::BindlessMaterials) &&
                    d3dFromDev.SupportsBindlessMaterials,
                    "QueryRendererCapabilities must surface BindlessMaterials from device policy");
        ok &= Check(d3dFromDev.SupportsVisibilityBuffer == d3dPolicy.Supports(BackendFeature::VisibilityBuffer) &&
                    d3dFromDev.SupportsVisibilityBuffer,
                    "QueryRendererCapabilities must surface VisibilityBuffer from device policy");
        ok &= Check(d3dFromDev.SupportsClusteredLighting == d3dPolicy.Supports(BackendFeature::ClusteredForwardPlus) &&
                    d3dFromDev.SupportsProjectedDecals == d3dPolicy.Supports(BackendFeature::ProjectedDecals) &&
                    d3dFromDev.SupportsOctahedralProbes == d3dPolicy.Supports(BackendFeature::OctahedralProbes) &&
                    d3dFromDev.SupportsRayTracing == d3dPolicy.Supports(BackendFeature::RayTracing),
                    "QueryRendererCapabilities single-arg must match device policy features");
        ok &= Check(d3dFromDev.SupportsMeshShaders == d3dFromPair.SupportsMeshShaders &&
                    d3dFromDev.SupportsVisibilityBuffer == d3dFromPair.SupportsVisibilityBuffer &&
                    d3dFromDev.SupportsComputeShaders == d3dFromPair.SupportsComputeShaders &&
                    !d3dFromDev.SupportsWireframeMode,
                    "Single-arg and two-arg QueryRendererCapabilities must agree cleanly");

        // Vulkan without mesh shader / ray tracing
        RHI::RHIDeviceCapabilities vkLimited = d3dCaps;
        vkLimited.ActiveBackend = RHI::RHIType::Vulkan;
        vkLimited.IsMeshShaderSupported = false;
        vkLimited.SupportsMeshShaderInterface = false;
        vkLimited.IsRayTracingSupported = false;
        vkLimited.RayTracingTier = 0u;
        const auto vkCaps = QueryRendererCapabilities(vkLimited);
        ok &= Check(vkCaps.Backend == RendererBackendType::ModernRHI_Vulkan &&
                    !vkCaps.SupportsMeshShaders && !vkCaps.SupportsRayTracing &&
                    vkCaps.SupportsVisibilityBuffer && vkCaps.SupportsBindlessMaterials,
                    "Vulkan capabilities without mesh/RT must reflect actual hardware bits");

        // None backend
        const auto noneCaps = QueryRendererCapabilities(RendererBackendType::None);
        ok &= Check(noneCaps.Backend == RendererBackendType::None &&
                    noneCaps.SupportsWireframeMode && !noneCaps.SupportsVisibilityBuffer,
                    "None backend must disable GPU features and report SupportsWireframeMode=true");

        // Legacy VisBufferResolve.hlsl must stay retired
        const std::filesystem::path legacyResolve =
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine" / "Resources" / "Shaders" / "VisBufferResolve.hlsl";
        ok &= Check(!std::filesystem::exists(legacyResolve),
                    "M29B-A1.2a: Engine/Resources/Shaders/VisBufferResolve.hlsl must not exist");

        // Zero >1,000-line .cpp TUs in Engine/SceneRendering/src
        const std::filesystem::path srSrcRoot =
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine" / "SceneRendering" / "src";
        uint32_t oversizeCount = 0u;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(srSrcRoot)) {
            if (!entry.is_regular_file() || entry.path().extension() != ".cpp") continue;
            FILE* f = std::fopen(entry.path().string().c_str(), "rb");
            if (!f) continue;
            uint32_t lines = 0u;
            char buf[4096];
            size_t n = 0u;
            int lastChar = '\n';
            while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0u) {
                for (size_t i = 0u; i < n; ++i) {
                    if (buf[i] == '\n') ++lines;
                }
                lastChar = buf[n - 1u];
            }
            if (lastChar != '\n' && lines > 0u) ++lines;
            std::fclose(f);
            if (lines > 1000u) {
                ++oversizeCount;
                std::cerr << "[FAIL] Oversize TU (>1000 lines): " << entry.path().string()
                          << " (" << lines << " lines)\n";
            }
        }
        ok &= Check(oversizeCount == 0u,
                    "M29B-A1.1: Engine/SceneRendering/src must contain 0 .cpp files > 1000 lines");

        return ok;
    }

    bool RunGPUModularityBackend(Kite::RHI::RHIType backend, const char* label) {
        using namespace Kite;
        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << label << " init unavailable; skipping live GPU checks.\n";
            return true;
        }

        struct DeviceGuard {
            ~DeviceGuard() {
                RenderService::Get().Shutdown();
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
                if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                    JobSystem::Shutdown();
                }
                MemoryTelemetryRegistry::Get().Shutdown();
                Log::Shutdown();
            }
        } devGuard;

        bool ok = true;

        // 1. Regression test for M29B-A0.1: CubemapStorage (STORAGE_TEXTURE_ARRAY) view & transitions
        {
            RHI::RHITexture cubeStorage;
            ok &= Check(cubeStorage.Init(RHI::RHITextureDesc::CubemapStorage(
                            16u, 1u, RHI::RHITextureFormat::RGBA16_FLOAT, "M29B_CubeStorageUAV")),
                        "CubemapStorage texture must initialize cleanly with STORAGE_TEXTURE_ARRAY view");
            ok &= Check(cubeStorage.IsValid() && cubeStorage.GetUAV() != nullptr && cubeStorage.GetSRV() != nullptr,
                        "CubemapStorage must expose valid UAV and SRV descriptors");

            RHI::RHICommandBuffer cmd;
            ok &= Check(cmd.Init() && cmd.Begin(), "CubemapStorage command buffer init/begin must succeed");
            if (ok) {
                cmd.KeepAlive(cubeStorage.AcquireLease());
                cmd.TransitionTexture(cubeStorage.GetNative(),
                                      RHI::RHIResourceLayout::Undefined,
                                      RHI::RHIResourceLayout::ShaderResourceStorage);
                cmd.TransitionTexture(cubeStorage.GetNative(),
                                      RHI::RHIResourceLayout::ShaderResourceStorage,
                                      RHI::RHIResourceLayout::ShaderResource);
                ok &= Check(cmd.End() && cmd.Submit() && device.WaitIdle(),
                            "CubemapStorage UAV/SRV transition submit/wait must succeed with 0 validation errors");
            }
        }

        // 2. RHISceneRenderer through RenderFeatureRegistry + Two-Stage VisMaterialEvaluate
        {
            RHISceneRenderer renderer;
            if (!renderer.Init(device, false)) {
                std::cerr << "[FAIL] RHISceneRenderer::Init failed on " << label << "\n";
                return false;
            }
            struct RendererGuard {
                RHI::RHIDevice* Dev = nullptr;
                RHISceneRenderer* Renderer = nullptr;
                ~RendererGuard() {
                    if (Dev) Dev->WaitIdle();
                    if (Renderer) Renderer->Shutdown();
                }
            } rGuard{ &device, &renderer };

            ok &= Check(renderer.GetFeatureRegistry().Size() == 6u,
                        "RHISceneRenderer must initialize all 6 built-in RenderFeatures");

            constexpr uint32_t kW = 128u;
            constexpr uint32_t kH = 128u;
            RHI::RHITexture col, dep;
            ok &= Check(col.Init(RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M29BCol")) &&
                        dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M29BDep")),
                        "Offscreen color/depth render targets must initialize cleanly");
            auto cube = RHI::RHIMesh::CreateCube(1.0f);
            ok &= Check(cube != nullptr, "RHIMesh::CreateCube must succeed");
            if (ok) {
                RHI::RHIMaterialDesc matDesc{};
                matDesc.Name = "M29BPBRMat";
                matDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
                matDesc.BaseColor = { 0.35f, 0.65f, 0.90f, 1.0f };
                matDesc.Roughness = 0.4f;
                matDesc.Metallic = 0.25f;

                RenderWorld world{};
                RenderDirectionalLight sun{};
                sun.Direction = glm::normalize(glm::vec3(0.4f, 0.7f, 0.5f));
                sun.Color = { 1.0f, 0.96f, 0.9f };
                sun.Intensity = 2.0f;
                sun.AmbientIntensity = 0.2f;
                sun.CastsShadows = false;
                world.DirectionalLight = sun;

                RenderMeshInstance inst{};
                inst.EntityID = 101u;
                inst.StableUUID = 10101ull;
                inst.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -3.0f));
                inst.PrevWorldTransform = inst.WorldTransform;
                RenderMeshRecord meshRec{};
                meshRec.NativeMesh = cube;
                meshRec.NativeView = cube->CaptureView();
                RenderMaterialRecord matRec{};
                matRec.RHIMaterialAsset = std::make_shared<RHI::RHIMaterial>(matDesc);
                matRec.AlbedoColor = matDesc.BaseColor;
                matRec.Roughness = matDesc.Roughness;
                matRec.Metallic = matDesc.Metallic;
                matRec.PatternMode = 3;
                world.EmplaceMeshInstance(inst, meshRec, matRec);

                PerspectiveCamera cam;
                cam.SetPosition({ 0.0f, 0.0f, 2.0f });
                cam.SetPerspective(60.0f, 1.0f, 0.1f, 100.0f);

                SceneRenderSettings settings{};
                settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
                settings.EnableClusteredLighting = true;
                settings.EnableBindlessMaterials = true;
                settings.EnableShadows = false;
                settings.EnableSkybox = false;
                settings.EnableGTAO = false;
                settings.EnableSSR = false;
                settings.EnableBloom = false;
                settings.EnableTAA = false;
                settings.EnableFXAA = false;
                settings.EnableToneMapping = false;

                renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, true);
                ok &= Check(device.WaitIdle(), "WaitIdle after RenderWorldView must succeed");
                const auto& route = renderer.GetLastEffectiveViewRoute();
                const auto& stats = renderer.GetLastReceiverSurfaceStats();
                std::cout << "[INFO] " << label << " M29B FeatureModularity VisIndexed: visActive="
                          << (route.VisibilityBufferActive ? 1 : 0)
                          << " eligible=" << stats.EligibleVisDrawCount
                          << " fwdFallback=" << stats.FallbackForwardDrawCount << "\n";
                ok &= Check(renderer.WasLastRenderSuccessful() && stats.Valid,
                            "RenderWorldView via RenderFeatureRegistry must succeed cleanly");
                ok &= Check(route.VisibilityBufferActive && stats.EligibleVisDrawCount >= 1u && stats.FallbackForwardDrawCount == 0u,
                            "Built-in PBR cube must route through VisibilityBuffer + Two-Stage resolve");
            }
        }

        // 3. RenderService::GetActiveCapabilities() must align with RHIDeviceCapabilities + RenderBackendPolicy
        {
            auto& svc = RenderService::Get();
            ok &= Check(svc.Init(), "RenderService::Init must succeed on live device");
            if (svc.IsInitialized()) {
                const auto activeCaps = svc.GetActiveCapabilities();
                const auto expectedCaps = QueryRendererCapabilities(device.GetCapabilities());
                ok &= Check(activeCaps.Backend == expectedCaps.Backend &&
                            activeCaps.SupportsVisibilityBuffer == expectedCaps.SupportsVisibilityBuffer &&
                            activeCaps.SupportsBindlessMaterials == expectedCaps.SupportsBindlessMaterials &&
                            activeCaps.SupportsMeshShaders == expectedCaps.SupportsMeshShaders &&
                            activeCaps.SupportsClusteredLighting == expectedCaps.SupportsClusteredLighting &&
                            activeCaps.SupportsProjectedDecals == expectedCaps.SupportsProjectedDecals &&
                            activeCaps.SupportsOctahedralProbes == expectedCaps.SupportsOctahedralProbes &&
                            activeCaps.SupportsRayTracing == expectedCaps.SupportsRayTracing &&
                            activeCaps.SupportsComputeShaders == expectedCaps.SupportsComputeShaders,
                            "RenderService::GetActiveCapabilities must match QueryRendererCapabilities(deviceCaps)");
            }
            svc.Shutdown();
        }

        return ok;
    }

} // namespace

int main() {
    bool ok = true;
    ok &= Check(TestRenderFeatureRegistryAndModularity(), "TestRenderFeatureRegistryAndModularity");
    ok &= Check(TestCapabilitiesAndRetirementContracts(), "TestCapabilitiesAndRetirementContracts");
    ok &= Check(RunGPUModularityBackend(Kite::RHI::RHIType::Direct3D12, "Direct3D12"), "RunGPUModularityBackend(D3D12)");
    ok &= Check(RunGPUModularityBackend(Kite::RHI::RHIType::Vulkan, "Vulkan"), "RunGPUModularityBackend(Vulkan)");

    if (!ok) {
        std::cerr << "[FAIL] KiteM29BFeatureModularityTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] All KiteM29BFeatureModularityTests checks passed.\n";
    return 0;
}
