#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    using namespace Kite;

    struct SteadyStateArgs {
        uint32_t WarmupFrames = 16u;
        uint32_t Frames = 64u;
        bool EnableValidation = true;
        bool RunD3D12 = true;
        bool RunVulkan = true;
    };

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
            return false;
        }
        return true;
    }

    std::shared_ptr<RHI::RHIMesh> CreateUnitQuadMesh() {
        RHI::RHIRawMeshLODInput raw{};
        raw.Positions = {
            glm::vec3(-1.0f, -1.0f, 0.0f),
            glm::vec3( 1.0f, -1.0f, 0.0f),
            glm::vec3( 1.0f,  1.0f, 0.0f),
            glm::vec3(-1.0f,  1.0f, 0.0f),
        };
        raw.Normals = {
            glm::vec3(0.0f, 0.0f, 1.0f),
            glm::vec3(0.0f, 0.0f, 1.0f),
            glm::vec3(0.0f, 0.0f, 1.0f),
            glm::vec3(0.0f, 0.0f, 1.0f),
        };
        raw.UVs = {
            glm::vec2(0.0f, 0.0f),
            glm::vec2(1.0f, 0.0f),
            glm::vec2(1.0f, 1.0f),
            glm::vec2(0.0f, 1.0f),
        };
        raw.Indices = { 0u, 1u, 2u, 0u, 2u, 3u };
        return RHI::RHIMesh::CreateFromRawWithLODs({ raw }, glm::vec4(1.0f), "SteadyStateQuad", 4.0f);
    }

    bool RunBackendSteadyState(RHI::RHIType backend, const SteadyStateArgs& args) {
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";

#ifdef KITE_SOURCE_DIR
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            (std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders").string());
#else
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory("Engine/Resources/Shaders");
#endif

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = args.EnableValidation;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping GeometrySurface steady-state check.\n";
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
        } devGuard;

        bool ok = true;
        const uint64_t valStart = RHI::GetRHIValidationErrorCount();

        RHISceneRenderer renderer;
        if (!Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) {
            return false;
        }
        struct RendererGuard {
            RHI::RHIDevice* Dev = nullptr;
            RHISceneRenderer* Ren = nullptr;
            ~RendererGuard() {
                if (Dev) Dev->WaitIdle();
                if (Ren) Ren->Shutdown();
            }
        } renGuard{ &device, &renderer };

        auto quadMesh = CreateUnitQuadMesh();
        if (!Check(quadMesh && quadMesh->IsValid(), std::string(tag) + ": CreateUnitQuadMesh failed")) {
            return false;
        }
        auto quadView = quadMesh->CaptureView();

        RHI::RHIMaterialDesc matDesc{};
        matDesc.Name = "SteadyStateMat";
        matDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        matDesc.BaseColor = { 0.4f, 0.6f, 0.8f, 1.0f };
        matDesc.Roughness = 0.6f;
        auto mat = std::make_shared<RHI::RHIMaterial>(matDesc);

        constexpr uint32_t kW = 64u;
        constexpr uint32_t kH = 64u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "SteadyCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource;
        if (!Check(col.Init(colDesc) &&
                   dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "SteadyDep")),
                   std::string(tag) + ": target init failed")) {
            return false;
        }

        RenderWorld world{};
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.3f, 0.7f, 0.5f));
        sun.Intensity = 1.0f;
        sun.CastsShadows = false;
        world.DirectionalLight = sun;

        RenderMeshInstance inst{};
        inst.EntityID = 1u;
        inst.StableUUID = 1ull;
        inst.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -4.0f));
        inst.PrevWorldTransform = inst.WorldTransform;
        inst.CastsShadows = false;

        RenderMeshRecord mRec{};
        mRec.NativeMesh = quadMesh;
        mRec.NativeView = quadView;

        RenderMaterialRecord mtRec{};
        mtRec.RHIMaterialAsset = mat;
        mtRec.MaterialUUID = 1001ull;
        mtRec.AlbedoColor = mat->GetDesc().BaseColor;
        mtRec.Roughness = mat->GetDesc().Roughness;
        world.EmplaceMeshInstance(inst, mRec, mtRec);

        PerspectiveCamera cam;
        cam.SetPerspective(60.0f, 1.0f, 0.1f, 1000.0f);
        cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f));

        SceneRenderSettings settings{};
        settings.ClearColor = { 0.05f, 0.05f, 0.08f, 1.0f };
        settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        settings.EnableBindlessMaterials = true;
        settings.EnableShadows = false;
        settings.EnableSkybox = false;
        settings.EnableGTAO = false;
        settings.EnableSSR = false;
        settings.EnableVolumetricFog = false;
        settings.EnableVolumetricClouds = false;
        settings.EnableDDGI = false;
        settings.EnableBloom = false;
        settings.EnableFXAA = false;
        settings.EnableDecals = true;
        settings.EnableToneMapping = true;
        settings.EnableTAA = true;

        const uint32_t warmupFrames = std::max(8u, args.WarmupFrames);
        const uint32_t measuredFrames = std::max(1u, args.Frames);
        const uint32_t totalFrames = warmupFrames + measuredFrames;

        uint32_t baselineSets = 0u;
        for (uint32_t f = 0; f < totalFrames; ++f) {
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, f == 0u);
            if (!Check(renderer.WasLastRenderSuccessful(),
                       std::string(tag) + ": RenderWorldView failed at frame " + std::to_string(f))) {
                ok = false;
                break;
            }
            if (f + 1u == warmupFrames) {
                device.WaitIdle();
                baselineSets = renderer.GetForwardPoolAllocatedSetsTotalForTest();
                ok &= Check(baselineSets > 0u,
                            std::string(tag) + ": expected non-zero baseline ForwardPool descriptor sets");
            }
        }

        device.WaitIdle();
        const uint32_t endSets = renderer.GetForwardPoolAllocatedSetsTotalForTest();
        ok &= Check(endSets == baselineSets,
                    std::string(tag) + ": ForwardDescriptorPool leaked sets across " +
                    std::to_string(measuredFrames) + " TAA frames (baseline=" +
                    std::to_string(baselineSets) + ", end=" + std::to_string(endSets) + ")");

        if (args.EnableValidation) {
            const uint64_t valEnd = RHI::GetRHIValidationErrorCount();
            ok &= Check(valEnd == valStart,
                        std::string(tag) + ": validation errors detected (" + std::to_string(valEnd - valStart) + ")");
        }

        if (ok) {
            std::cout << "[PASS] " << tag << ": GeometrySurfacePass steady-state ForwardDescriptorPool sets="
                      << endSets << " after " << totalFrames << " TAA frames (delta=0).\n";
        }
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    SteadyStateArgs args{};
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            const unsigned long v = std::strtoul(argv[++i], nullptr, 10);
            if (v > 0ul) args.Frames = static_cast<uint32_t>(v);
        } else if (std::strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) {
            const unsigned long v = std::strtoul(argv[++i], nullptr, 10);
            if (v > 0ul) args.WarmupFrames = static_cast<uint32_t>(v);
        } else if (std::strcmp(argv[i], "--no-validation") == 0) {
            args.EnableValidation = false;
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

    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string subErr;
    if (!subsystems.InitAll(&subErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << subErr << "\n";
        return 1;
    }

    bool ok = true;
    if (args.RunD3D12) {
        ok &= RunBackendSteadyState(RHI::RHIType::Direct3D12, args);
    }
    if (args.RunVulkan) {
        ok &= RunBackendSteadyState(RHI::RHIType::Vulkan, args);
    }

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteGeometrySurfaceSteadyStateTests FAILED\n";
        return 1;
    }
    std::cout << "KiteGeometrySurfaceSteadyStateTests PASSED\n";
    return 0;
}
