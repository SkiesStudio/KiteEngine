#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIResource.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include "Test_MinimalRenderSettings.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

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
        bd.DebugName = "M28ProbeColorRB";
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

    double ComputeMeanLumaDelta(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.empty() || a.size() != b.size()) return 0.0;
        double sum = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            const glm::vec4 ca = UnpackRGBA8(a[i]);
            const glm::vec4 cb = UnpackRGBA8(b[i]);
            sum += std::abs(ca.r - cb.r) + std::abs(ca.g - cb.g) + std::abs(ca.b - cb.b);
        }
        return sum / (3.0 * static_cast<double>(a.size()));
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

    bool RunBackendTests(Kite::RHI::RHIType backend) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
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

        constexpr uint32_t kW = 256u;
        constexpr uint32_t kH = 256u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M28ProbeCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!col.Init(colDesc) ||
            !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M28ProbeDep"))) {
            return Check(false, std::string(tag) + ": Scene render targets failed.");
        }

        auto sphere = RHI::RHIMesh::CreateSphere(0.75f, 32u, 20u);
        auto wallCube = RHI::RHIMesh::CreateCube(1.0f);
        if (!sphere || !wallCube) {
            return Check(false, std::string(tag) + ": Builtin mesh creation failed.");
        }
        auto sphereView = sphere->CaptureView();
        auto cubeView = wallCube->CaptureView();

        auto matMirror = MakeSolidMat("MirrorChrome", { 0.96f, 0.96f, 0.96f, 1.0f }, 0.04f, 1.0f);
        auto matMed = MakeSolidMat("MediumMetal", { 0.92f, 0.92f, 0.92f, 1.0f }, 0.45f, 1.0f);
        auto matRough = MakeSolidMat("RoughMetal", { 0.90f, 0.90f, 0.90f, 1.0f }, 0.90f, 1.0f);
        auto matLeftEmissive = MakeSolidMat("CrimsonWall", { 1.0f, 0.15f, 0.10f, 1.0f }, 0.8f, 0.0f);
        auto matRightEmissive = MakeSolidMat("EmeraldWall", { 0.12f, 0.95f, 0.25f, 1.0f }, 0.8f, 0.0f);
        auto matBlendEmissive = MakeSolidMat("GoldWall", { 1.0f, 0.80f, 0.15f, 1.0f }, 0.8f, 0.0f);

        RenderWorld world{};
        world.Skybox.Authored = false;
        world.Skybox.Enabled = false;
        {
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.25f, 0.85f, 0.45f));
            sun.Color = { 1.0f, 0.97f, 0.92f };
            sun.Intensity = 0.6f;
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

            // Roughness sweep spheres inside overlapping box + sphere probe volumes
            addMesh(101u, sphere, sphereView, { -1.25f, 0.0f, -3.2f }, { 1.0f, 1.0f, 1.0f }, matMirror);
            addMesh(102u, sphere, sphereView, {  0.00f, 0.0f, -3.2f }, { 1.0f, 1.0f, 1.0f }, matMed);
            addMesh(103u, sphere, sphereView, {  1.25f, 0.0f, -3.2f }, { 1.0f, 1.0f, 1.0f }, matRough);

            // Colored walls around the probes so probe cubemap captures carry distinct colors
            addMesh(104u, wallCube, cubeView, { -4.5f, 0.0f, -3.2f }, { 0.4f, 6.0f, 8.0f }, matLeftEmissive, 6.0f);
            addMesh(105u, wallCube, cubeView, {  4.5f, 0.0f, -3.2f }, { 0.4f, 6.0f, 8.0f }, matRightEmissive, 6.0f);
            addMesh(106u, wallCube, cubeView, {  1.5f, 3.8f, -3.2f }, { 8.0f, 0.4f, 8.0f }, matBlendEmissive, 6.0f);
        }

        RenderReflectionProbe boxProbe{};
        boxProbe.EntityID = 501u;
        boxProbe.StableUUID = 501ull;
        boxProbe.Shape = static_cast<int>(ProbeShape::Box);
        boxProbe.Position = { -0.8f, 0.0f, -3.2f };
        boxProbe.BoxExtents = { 8.0f, 8.0f, 8.0f };
        boxProbe.BlendDistance = 2.0f;
        boxProbe.Intensity = 1.5f;
        boxProbe.ParallaxCorrected = true;
        boxProbe.DynamicCapture = true;
        boxProbe.CaptureResolution = 64u;
        boxProbe.CaptureShadows = false;
        boxProbe.StorageMode = ReflectionProbeStorageMode::Cubemap;
        boxProbe.WorldTransform = glm::translate(glm::mat4(1.0f), boxProbe.Position);

        RenderReflectionProbe sphereProbe{};
        sphereProbe.EntityID = 502u;
        sphereProbe.StableUUID = 502ull;
        sphereProbe.Shape = static_cast<int>(ProbeShape::Sphere);
        sphereProbe.Position = { 1.2f, 0.0f, -3.2f };
        sphereProbe.Radius = 6.5f;
        sphereProbe.BlendDistance = 2.0f;
        sphereProbe.Intensity = 1.5f;
        sphereProbe.ParallaxCorrected = false;
        sphereProbe.DynamicCapture = true;
        sphereProbe.CaptureResolution = 64u;
        sphereProbe.CaptureShadows = false;
        sphereProbe.StorageMode = ReflectionProbeStorageMode::Cubemap;
        sphereProbe.WorldTransform = glm::translate(glm::mat4(1.0f), sphereProbe.Position);

        PerspectiveCamera cam;
        cam.SetPosition({ 0.0f, 0.15f, 0.4f });
        cam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);

        SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        settings.EnableClusteredLighting = true;
        settings.EnableBindlessMaterials = true;
        settings.EnableShadows = false;
        settings.EnableSkybox = false;
        settings.EnableDecals = false;
        settings.ProbeStorageMode = ReflectionProbeStorageMode::Cubemap;

        bool ok = true;

        // 1. Dynamic probe capture + status + dirty invalidation lifecycle
        world.ReflectionProbes = { boxProbe, sphereProbe };
        const auto capA1 = renderer.CaptureDynamicReflectionProbe(world, boxProbe, settings);
        const auto capB1 = renderer.CaptureDynamicReflectionProbe(world, sphereProbe, settings);
        ok &= Check(capA1.Success && capB1.Success, std::string(tag) + ": Dynamic probe captures must succeed");

        const auto stA1 = renderer.GetDynamicReflectionProbeStatus(boxProbe);
        const auto stB1 = renderer.GetDynamicReflectionProbeStatus(sphereProbe);
        ok &= Check(stA1.has_value() && stA1->HasGeneration && !stA1->Stale && stA1->CompletedFaces == 6u,
                    std::string(tag) + ": Box probe status must report complete 6-face generation");
        ok &= Check(stB1.has_value() && stB1->HasGeneration && !stB1->Stale && stB1->CompletedFaces == 6u,
                    std::string(tag) + ": Sphere probe status must report complete 6-face generation");

        renderer.InvalidateDynamicReflectionProbe(boxProbe, "m28_dirty_test");
        const auto stADirty = renderer.GetDynamicReflectionProbeStatus(boxProbe);
        ok &= Check(stADirty.has_value() && stADirty->Stale,
                    std::string(tag) + ": Invalidated probe must report Stale=true");

        const auto capA2 = renderer.CaptureDynamicReflectionProbe(world, boxProbe, settings);
        const auto stA2 = renderer.GetDynamicReflectionProbeStatus(boxProbe);
        ok &= Check(capA2.Success && stA2.has_value() && !stA2->Stale &&
                    stA2->ActiveGenerationID > stA1->ActiveGenerationID,
                    std::string(tag) + ": Re-captured probe must advance generation ID");

        // 2. Render Baseline WITHOUT probes vs WITH probes on VisibilityBuffer (two-stage VisDeferredLighting)
        std::vector<uint32_t> visNoProbe, visWithProbe, fwdWithProbe;
        world.ReflectionProbes.clear();
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, true);
        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() &&
                    ReadbackRGBA8(device, col, visNoProbe),
                    std::string(tag) + ": VisBuffer no-probe baseline must succeed");

        world.ReflectionProbes = { boxProbe, sphereProbe };
        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, false);
        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() &&
                    ReadbackRGBA8(device, col, visWithProbe),
                    std::string(tag) + ": VisBuffer with-probe render must succeed");
        const auto& visRoute = renderer.GetLastEffectiveViewRoute();
        ok &= Check(visRoute.GeometryRoute == EffectiveGeometryRoute::VisibilityTaskMesh ||
                    visRoute.GeometryRoute == EffectiveGeometryRoute::VisibilityIndexedIndirect,
                    std::string(tag) + ": Auto route must use VisibilityBuffer");

        // 3. Forward vs Visibility parity check under active overlapping Box+Sphere probes
        settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, true);
        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() &&
                    ReadbackRGBA8(device, col, fwdWithProbe),
                    std::string(tag) + ": CPUForward with-probe render must succeed");

        const double probeDelta = ComputeMeanLumaDelta(visNoProbe, visWithProbe);
        const double parityPSNR = ComputePSNR(fwdWithProbe, visWithProbe);
        std::cout << "[INFO] " << tag << " M28ReflectionProbes: probeRadianceDelta=" << probeDelta
                  << " fwdVsVisParityPSNR=" << parityPSNR << " dB\n";

        ok &= Check(probeDelta > 0.015,
                    std::string(tag) + ": Active dynamic probes must visibly alter VisDeferredLighting reflection output");
        ok &= Check(parityPSNR >= 26.0,
                    std::string(tag) + ": Forward vs VisDeferredLighting probe shading parity PSNR must be >= 26 dB");
        ok &= Check(!device.GetFirstError().has_value(),
                    std::string(tag) + ": Zero RHI validation errors allowed");
        return ok;
    }

} // namespace

int main() {
    Kite::RegisterCoreEngineSubsystems();
    auto& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << dagErr << "\n";
        return 1;
    }

    bool ok = true;
    ok &= RunBackendTests(Kite::RHI::RHIType::Direct3D12);
    ok &= RunBackendTests(Kite::RHI::RHIType::Vulkan);

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM28ReflectionProbesTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM28ReflectionProbesTests PASSED\n";
    return 0;
}
