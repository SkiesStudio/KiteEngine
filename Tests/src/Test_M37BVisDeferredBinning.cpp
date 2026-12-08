#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/IESProfile.hpp>
#include <Kite/LightTextureCache.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/VisBufferBinningData.hpp>
#include <Kite/VisibilityBufferPass.hpp>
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

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

    using namespace Kite;

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    constexpr const char* kNarrowIESProfile = R"(IESNA:LM-63-2002
[TEST] M37B Narrow IES Profile
TILT=NONE
1 1000 1.0 5 1 1 2 0.1 0.1 0.1
1.0 1.0 10.0
0 10 25 40 180
0
1000 1000 50 0 0
)";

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

    glm::vec4 UnpackRGBA8Unorm(uint32_t packed) {
        return glm::vec4(
            static_cast<float>((packed >> 0u) & 0xFFu) / 255.0f,
            static_cast<float>((packed >> 8u) & 0xFFu) / 255.0f,
            static_cast<float>((packed >> 16u) & 0xFFu) / 255.0f,
            static_cast<float>((packed >> 24u) & 0xFFu) / 255.0f);
    }

    double ComputeImagePSNR(const std::vector<uint32_t>& refRGBA,
                            const std::vector<uint32_t>& testRGBA) {
        if (refRGBA.empty() || refRGBA.size() != testRGBA.size()) {
            return 0.0;
        }
        double sumSq = 0.0;
        for (size_t i = 0u; i < refRGBA.size(); ++i) {
            const glm::vec4 a = UnpackRGBA8Unorm(refRGBA[i]);
            const glm::vec4 b = UnpackRGBA8Unorm(testRGBA[i]);
            const double dr = static_cast<double>(a.r) - static_cast<double>(b.r);
            const double dg = static_cast<double>(a.g) - static_cast<double>(b.g);
            const double db = static_cast<double>(a.b) - static_cast<double>(b.b);
            sumSq += dr * dr + dg * dg + db * db;
        }
        const double mse = sumSq / (3.0 * static_cast<double>(refRGBA.size()));
        if (mse <= 1e-12) {
            return 100.0;
        }
        return 10.0 * std::log10(1.0 / mse);
    }

    bool ReadbackRGBA8Texture(RHI::RHIDevice& device,
                              const RHI::RHITexture& tex,
                              std::vector<uint32_t>& outPixels) {
        if (!tex.IsValid()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t rowAlign = std::max(
            1u,
            device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 4u) + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = bufSize;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M37BReadbackRGBA8";
        if (!rb.Init(rbDesc)) return false;

        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        const RHI::RHIResourceLayout curLayout = state.has_value()
            ? FromNRILayout(state->layout)
            : RHI::RHIResourceLayout::ShaderResource;

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        if (curLayout != RHI::RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), curLayout, RHI::RHIResourceLayout::CopySource);
        }

        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        if (curLayout != RHI::RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, curLayout);
        }
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        const auto* srcBytes = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(&outPixels[static_cast<size_t>(y) * w],
                        srcBytes + static_cast<size_t>(y) * rowPitch,
                        static_cast<size_t>(w) * sizeof(uint32_t));
        }
        rb.Unmap();
        return true;
    }

    std::string ReadTextFile(const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary);
        if (!in) return {};
        std::string contents((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        return contents;
    }

    bool RunCPUContractTests() {
        bool ok = true;

        static_assert(sizeof(VisDeferredBinConstants) == 32u, "VisDeferredBinConstants must be 32 bytes");
        static_assert(sizeof(VisDeferredLightPushConstants) == 16u, "VisDeferredLightPushConstants must be 16 bytes");
        static_assert(sizeof(VisDeferredTileTelemetry) == 32u, "VisDeferredTileTelemetry must be 32 bytes");

        ok &= Check(ClassifyVisDeferredTileCPU(false, false, false, false) == VisDeferredTileBin::Skipped,
                    "CPU: Empty background tile must classify as Skipped");
        ok &= Check(ClassifyVisDeferredTileCPU(false, true, true, true) == VisDeferredTileBin::Skipped,
                    "CPU: Empty tile must remain Skipped regardless of flags");
        ok &= Check(ClassifyVisDeferredTileCPU(true, false, false, false) == VisDeferredTileBin::SimpleStandardPBR,
                    "CPU: Standard PBR foreground tile must classify as SimpleStandardPBR");
        ok &= Check(ClassifyVisDeferredTileCPU(true, true, false, false) == VisDeferredTileBin::FullExtended,
                    "CPU: Extended shading model tile must classify as FullExtended");
        ok &= Check(ClassifyVisDeferredTileCPU(true, false, true, false) == VisDeferredTileBin::FullExtended,
                    "CPU: Custom light channel mask instance tile must classify as FullExtended");
        ok &= Check(ClassifyVisDeferredTileCPU(true, false, false, true) == VisDeferredTileBin::FullExtended,
                    "CPU: Global extended lighting flag must classify as FullExtended");

        if (ok) {
            std::cout << "[PASS] CPU contracts (VisDeferredBinConstants 32B, Push 16B, Telemetry 32B, tile classifier).\n";
        }
        return ok;
    }

    std::shared_ptr<RHI::RHIMaterial> MakePBRMaterial(const char* name,
                                                      const glm::vec4& baseColor,
                                                      float roughness,
                                                      float metallic,
                                                      float coatStrength = 0.0f,
                                                      float coatRough = 0.04f,
                                                      float anisoStrength = 0.0f,
                                                      bool sheenEnabled = false,
                                                      const glm::vec3& sheenColor = { 1.0f, 1.0f, 1.0f },
                                                      float sheenRoughness = 0.5f) {
        RHI::RHIMaterialDesc md{};
        md.Name = name;
        md.ShadingModel = RHI::RHIShadingModel::SolidColor;
        md.BaseColor = baseColor;
        md.Roughness = roughness;
        md.Metallic = metallic;
        md.ClearcoatStrength = coatStrength;
        md.ClearcoatRoughness = coatRough;
        md.AnisotropyStrength = anisoStrength;
        md.SheenEnabled = sheenEnabled;
        md.SheenColor = sheenColor;
        md.SheenRoughness = sheenRoughness;
        return std::make_shared<RHI::RHIMaterial>(md);
    }

    void AddMesh(RenderWorld& world,
                 uint32_t entityId,
                 const std::shared_ptr<RHI::RHIMesh>& mesh,
                 const std::shared_ptr<const RHI::RHIMeshView>& view,
                 const std::shared_ptr<RHI::RHIMaterial>& mat,
                 uint64_t matUUID,
                 const glm::mat4& xform,
                 bool castsShadows = true,
                 uint32_t lightChannelMask = 0xFFFFFFFFu) {
        RenderMeshInstance inst{};
        inst.EntityID = entityId;
        inst.StableUUID = static_cast<uint64_t>(entityId);
        inst.WorldTransform = xform;
        inst.PrevWorldTransform = xform;
        inst.CastsShadows = castsShadows;
        inst.LightChannelMask = lightChannelMask;

        RenderMeshRecord mRec{};
        mRec.NativeMesh = mesh;
        mRec.NativeView = view;

        RenderMaterialRecord mtRec{};
        mtRec.RHIMaterialAsset = mat;
        mtRec.MaterialUUID = matUUID;
        mtRec.PatternMode = 3;
        mtRec.AlbedoColor = mat->GetDesc().BaseColor;
        mtRec.Roughness = mat->GetDesc().Roughness;
        mtRec.Metallic = mat->GetDesc().Metallic;
        mtRec.SheenEnabled = mat->GetDesc().SheenEnabled;
        mtRec.SheenColor = mat->GetDesc().SheenColor;
        mtRec.SheenRoughness = mat->GetDesc().SheenRoughness;
        world.EmplaceMeshInstance(inst, mRec, mtRec);
    }

    SceneRenderSettings MakeParitySettings(bool enableBinning,
                                           bool useShadows = true,
                                           bool useSkybox = true,
                                           bool useDDGI = false,
                                           uint32_t capacityOverride = 0u) {
        SceneRenderSettings s{};
        s.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        s.EnableClusteredLighting = true;
        s.EnableBindlessMaterials = true;
        s.EnableShadows = useShadows;
        s.EnableVirtualShadowMaps = useShadows;
        s.ForceM23Shadows = false;
        s.VSMPhysicalPoolBudgetMB = 64u;
        s.EnableSkybox = useSkybox;
        s.EnablePhysicalAtmosphere = false;
        s.EnableDynamicSkyIBL = false;
        s.EnableVolumetricClouds = false;
        s.EnableVolumetricFog = false;
        s.EnableGTAO = false;
        s.EnableContactShadows = false;
        s.EnableSSR = false;
        s.EnablePlanarReflections = false;
        s.EnableBloom = false;
        s.EnableAutoExposure = false;
        s.EnableTAA = false;
        s.EnableFXAA = false;
        s.EnableDDGI = useDDGI;
        s.EnableStudioLightLobes = false;
        s.EnableToneMapping = true;
        s.ToneMappingMode = 0;
        s.Exposure = 1.0f;
        s.ClearColor = { 0.0f, 0.0f, 0.0f, 1.0f };
        s.EnableDeferredLightingTileBinning = enableBinning;
        s.DeferredLightingTileCapacityOverride = capacityOverride;
        return s;
    }

    void PopulateStandardPBRWorld(RenderWorld& world,
                                  const std::shared_ptr<RHI::RHIMesh>& sphere,
                                  const std::shared_ptr<const RHI::RHIMeshView>& sphereView,
                                  const std::vector<std::shared_ptr<RHI::RHIMaterial>>& stdMats,
                                  uint32_t lightCount = 4u) {
        world.Skybox.Authored = true;
        world.Skybox.Enabled = true;
        world.Skybox.EnvironmentLighting = true;
        world.Skybox.Type = 0; // Explicit ProceduralAtmospheric baseline (EnablePhysicalAtmosphere=false)

        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.45f, 0.80f, 0.35f));
        sun.Color = { 1.0f, 0.96f, 0.90f };
        sun.Intensity = 2.8f;
        sun.AmbientIntensity = 0.25f;
        sun.CastsShadows = true;
        world.DirectionalLight = sun;

        // Place a grid of PBR spheres in the lower half/center band so ~50% is sky (Skipped) and ~50% is PBR geometry (Simple).
        uint32_t ent = 100u;
        for (int row = 0; row < 2; ++row) {
            for (int col = 0; col < 5; ++col) {
                const float x = (static_cast<float>(col) - 2.0f) * 1.45f;
                const float y = -1.25f + static_cast<float>(row) * 1.35f;
                const float z = -3.8f;
                const size_t matIdx = static_cast<size_t>((row * 5 + col)) % stdMats.size();
                AddMesh(world, ent, sphere, sphereView, stdMats[matIdx],
                        9000ull + matIdx,
                        glm::translate(glm::mat4(1.0f), { x, y, z }),
                        true, 0xFFFFFFFFu);
                ++ent;
            }
        }

        for (uint32_t i = 0u; i < lightCount; ++i) {
            RenderPointLight pt{};
            pt.EntityID = 1000u + i;
            pt.Position = {
                -3.0f + 6.0f * (static_cast<float>(i) / std::max(1.0f, static_cast<float>(lightCount - 1u))),
                0.8f + 0.5f * std::sin(static_cast<float>(i)),
                -2.2f
            };
            pt.Color = {
                0.5f + 0.5f * std::cos(static_cast<float>(i) * 1.3f),
                0.6f + 0.4f * std::sin(static_cast<float>(i) * 0.9f),
                0.7f + 0.3f * std::sin(static_cast<float>(i) * 1.7f)
            };
            pt.Intensity = 4.5f;
            pt.Radius = 7.5f;
            pt.LightChannelMask = 0xFFFFFFFFu;
            world.PointLights.push_back(pt);
        }
    }

    void PopulateBenchmarkPBRWorld(RenderWorld& world,
                                   const std::shared_ptr<RHI::RHIMesh>& sphere,
                                   const std::shared_ptr<const RHI::RHIMeshView>& sphereView,
                                   const std::shared_ptr<RHI::RHIMesh>& groundPlane,
                                   const std::shared_ptr<const RHI::RHIMeshView>& groundView,
                                   const std::vector<std::shared_ptr<RHI::RHIMaterial>>& stdMats,
                                   uint32_t lightCount = 12u) {
        world.Skybox.Authored = true;
        world.Skybox.Enabled = true;
        world.Skybox.EnvironmentLighting = true;
        world.Skybox.Type = 0; // Explicit ProceduralAtmospheric baseline (EnablePhysicalAtmosphere=false)

        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.45f, 0.80f, 0.35f));
        sun.Color = { 1.0f, 0.96f, 0.90f };
        sun.Intensity = 2.8f;
        sun.AmbientIntensity = 0.25f;
        sun.CastsShadows = true;
        world.DirectionalLight = sun;

        // Ground plane (~48% lower-screen coverage) + foreground/mid-ground spheres for ~55%-60% Standard PBR coverage.
        AddMesh(world, 99u, groundPlane, groundView, stdMats[3 % stdMats.size()],
                9003ull, glm::translate(glm::mat4(1.0f), { 0.0f, -1.10f, -12.0f }), true, 0xFFFFFFFFu);

        uint32_t ent = 100u;
        for (int col = -3; col <= 3; ++col) {
            const float x = static_cast<float>(col) * 1.45f;
            const size_t matIdx = static_cast<size_t>(col + 3) % stdMats.size();
            AddMesh(world, ent, sphere, sphereView, stdMats[matIdx],
                    9000ull + matIdx,
                    glm::translate(glm::mat4(1.0f), { x, -0.25f, -3.8f }),
                    true, 0xFFFFFFFFu);
            ++ent;
        }
        for (int col = 0; col < 6; ++col) {
            const float x = (static_cast<float>(col) - 2.5f) * 1.85f;
            const size_t matIdx = static_cast<size_t>(col + 1) % stdMats.size();
            AddMesh(world, ent, sphere, sphereView, stdMats[matIdx],
                    9000ull + matIdx,
                    glm::translate(glm::mat4(1.0f), { x, 0.25f, -5.8f }),
                    true, 0xFFFFFFFFu);
            ++ent;
        }

        for (uint32_t i = 0u; i < lightCount; ++i) {
            RenderPointLight pt{};
            pt.EntityID = 1000u + i;
            pt.Position = {
                -3.0f + 6.0f * (static_cast<float>(i) / std::max(1.0f, static_cast<float>(lightCount - 1u))),
                0.8f + 0.5f * std::sin(static_cast<float>(i)),
                -2.2f
            };
            pt.Color = {
                0.5f + 0.5f * std::cos(static_cast<float>(i) * 1.3f),
                0.6f + 0.4f * std::sin(static_cast<float>(i) * 0.9f),
                0.7f + 0.3f * std::sin(static_cast<float>(i) * 1.7f)
            };
            pt.Intensity = 4.5f;
            pt.Radius = 7.5f;
            pt.LightChannelMask = 0xFFFFFFFFu;
            world.PointLights.push_back(pt);
        }
    }

    bool RunBackendParitySuite(RHI::RHIType backend, bool enableValidation) {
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
        devDesc.EnableValidation = enableValidation;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping M37B binning GPU tests.\n";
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

        // 1. Standalone VisibilityBufferPass root-signature & deferred tile classify init validation
        {
            VisibilityBufferPass visPass;
            ok &= Check(visPass.Init({}), std::string(tag) + ": VisibilityBufferPass::Init failed");
            ok &= Check(visPass.EnsureDeferredTileBinningInitialized(),
                        std::string(tag) + ": EnsureDeferredTileBinningInitialized failed: " + visPass.GetDeferredBinningDiagnostic());
            ok &= Check(visPass.IsDeferredTileBinningAvailable(),
                        std::string(tag) + ": IsDeferredTileBinningAvailable must be true");
            const auto& classifyVal = visPass.GetDeferredTileClassifyLayoutValidation();
            const auto& defLightVal = visPass.GetDeferredLightLayoutValidation();
            ok &= Check(classifyVal.Valid && classifyVal.RootDwords <= 32u,
                        std::string(tag) + ": VisDeferredTileClassify root signature exceeded 32 DWORDs or invalid (" +
                        std::to_string(classifyVal.RootDwords) + ")");
            ok &= Check(defLightVal.Valid && defLightVal.RootDwords <= 32u,
                        std::string(tag) + ": VisDeferredLighting root signature exceeded 32 DWORDs or invalid (" +
                        std::to_string(defLightVal.RootDwords) + ")");
            visPass.Shutdown();
        }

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

        constexpr uint32_t kW = 320u;
        constexpr uint32_t kH = 180u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M37BParityCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) &&
                   dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M37BParityDep")),
                   std::string(tag) + ": failed creating 320x180 render targets")) {
            return false;
        }

        auto sphere = RHI::RHIMesh::CreateSphere(0.58f, 20u, 28u);
        auto cube = RHI::RHIMesh::CreateCube(1.0f);
        auto floorMesh = RHI::RHIMesh::CreatePlane(18.0f, 18.0f, 8u, 8u);
        if (!Check(sphere && sphere->IsValid() && cube && cube->IsValid() && floorMesh && floorMesh->IsValid(),
                   std::string(tag) + ": failed creating test meshes")) {
            return false;
        }
        auto sphereView = sphere->CaptureView();
        auto cubeView = cube->CaptureView();
        auto floorView = floorMesh->CaptureView();

        std::vector<std::shared_ptr<RHI::RHIMaterial>> stdMats = {
            MakePBRMaterial("M37BStdRed",   { 0.85f, 0.22f, 0.18f, 1.0f }, 0.35f, 0.10f),
            MakePBRMaterial("M37BStdGold",  { 0.95f, 0.78f, 0.30f, 1.0f }, 0.25f, 0.90f),
            MakePBRMaterial("M37BStdBlue",  { 0.20f, 0.45f, 0.85f, 1.0f }, 0.55f, 0.25f),
            MakePBRMaterial("M37BStdWhite", { 0.88f, 0.88f, 0.88f, 1.0f }, 0.65f, 0.00f)
        };
        auto coatMat = MakePBRMaterial("M37BCoat", { 0.15f, 0.72f, 0.32f, 1.0f }, 0.30f, 0.15f, 0.85f, 0.08f);
        auto anisoMat = MakePBRMaterial("M37BAniso", { 0.75f, 0.75f, 0.82f, 1.0f }, 0.24f, 0.92f, 0.0f, 0.04f, 0.80f);
        auto sheenMat = MakePBRMaterial("M37BSheen", { 0.25f, 0.18f, 0.65f, 1.0f }, 0.78f, 0.00f, 0.0f, 0.04f, 0.0f,
                                        true, { 0.95f, 0.45f, 0.35f }, 0.32f);

        const uint32_t iesIdx = renderer.GetLightTextureCache().RegisterIESFromText("m37b_narrow_ies", kNarrowIESProfile);
        std::vector<uint8_t> splitCookie(16u * 16u * 4u, 255u);
        for (uint32_t y = 0u; y < 16u; ++y) {
            for (uint32_t x = 0u; x < 8u; ++x) {
                const size_t idx = (static_cast<size_t>(y) * 16u + x) * 4u;
                splitCookie[idx + 0u] = 40u;
                splitCookie[idx + 1u] = 40u;
                splitCookie[idx + 2u] = 40u;
            }
        }
        const uint32_t cookieIdx = renderer.GetLightTextureCache().RegisterCookieRGBA8("m37b_split_cookie", 16u, 16u, splitCookie.data());
        ok &= Check(iesIdx > 0u && cookieIdx > 0u, std::string(tag) + ": failed registering IES/Cookie textures");

        PerspectiveCamera cam;
        cam.SetPerspective(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 100.0f);
        cam.SetViewMatrix(
            glm::lookAt(glm::vec3(0.0f, 0.2f, 3.2f), glm::vec3(0.0f, 0.0f, -3.8f), glm::vec3(0.0f, 1.0f, 0.0f)),
            glm::vec3(0.0f, 0.2f, 3.2f));

        auto renderCase = [&](const RenderWorld& world,
                              const PerspectiveCamera& viewCam,
                              const SceneRenderSettings& settings,
                              uint32_t frameCount,
                              const std::string& label,
                              std::vector<uint32_t>& outPixels,
                              VisDeferredTileTelemetry* outReadbackTelem = nullptr,
                              RenderDeferredTileBinningDiagnostic* outWaitFreeDiag = nullptr) -> bool {
            for (uint32_t f = 0u; f < frameCount; ++f) {
                renderer.RenderWorldView(world, viewCam, &col, &dep, settings, nullptr, {}, f == 0u);
                device.WaitIdle();
                if (!Check(renderer.WasLastRenderSuccessful(), label + " frame " + std::to_string(f) + ": RenderWorldView failed")) {
                    return false;
                }
            }
            const auto& route = renderer.GetLastEffectiveViewRoute();
            bool rOk = Check(route.GeometryRoute == EffectiveGeometryRoute::VisibilityIndexedIndirect && route.VisibilityBufferActive,
                             label + ": VisibilityIndexedIndirect route must be active");
            rOk &= Check(ReadbackRGBA8Texture(device, col, outPixels), label + ": RGBA8 readback failed");
            if (outReadbackTelem) {
                rOk &= Check(renderer.ReadbackLastDeferredTileTelemetry(*outReadbackTelem),
                             label + ": ReadbackLastDeferredTileTelemetry failed");
            }
            if (outWaitFreeDiag) {
                *outWaitFreeDiag = renderer.GetDiagnostics().GetFrame().DeferredTileBinningTelemetry;
            }
            return rOk;
        };

        // Case 1: Standard PBR + VSM + Sky IBL + Sky background
        std::vector<uint32_t> case1MonoPx, case1BinPx;
        RenderWorld stdWorld{};
        PopulateStandardPBRWorld(stdWorld, sphere, sphereView, stdMats, 4u);
        {
            VisDeferredTileTelemetry rbTelem{};
            RenderDeferredTileBinningDiagnostic wfDiag{};
            ok &= Check(renderCase(stdWorld, cam, MakeParitySettings(false, true, true, false, 0u), 5u,
                                   std::string(tag) + " Case1 Monolithic", case1MonoPx),
                        std::string(tag) + " Case1 monolithic render failed");
            ok &= Check(renderCase(stdWorld, cam, MakeParitySettings(true, true, true, false, 0u), 5u,
                                   std::string(tag) + " Case1 Binned", case1BinPx, &rbTelem, &wfDiag),
                        std::string(tag) + " Case1 binned render failed");

            const double psnr = ComputeImagePSNR(case1MonoPx, case1BinPx);
            std::cout << "[INFO] " << tag << " Case1 (Standard PBR + VSM + IBL + Sky): PSNR=" << std::fixed << std::setprecision(2)
                      << psnr << " dB | Simple=" << rbTelem.SimpleTiles
                      << " Extended=" << rbTelem.ExtendedTiles
                      << " Skipped=" << rbTelem.SkippedTiles
                      << " Total=" << rbTelem.TotalTiles << "\n";
            ok &= Check(psnr >= 40.0, std::string(tag) + " Case1 PSNR must be >= 40.0 dB (got " + std::to_string(psnr) + ")");
            ok &= Check(rbTelem.SimpleTiles > 0u && rbTelem.SkippedTiles > 0u &&
                        rbTelem.ExtendedTiles == 0u && rbTelem.OverflowTiles == 0u &&
                        (rbTelem.Flags & kVisDeferredTelemFlagGlobalFallback) == 0u,
                        std::string(tag) + " Case1 tile classification counts mismatch");
            ok &= Check(wfDiag.Active && wfDiag.TelemetryValid &&
                        (wfDiag.SimpleTiles + wfDiag.ExtendedTiles + wfDiag.SkippedTiles) == wfDiag.TotalTiles &&
                        !wfDiag.FallbackToFullExtended,
                        std::string(tag) + " Case1 wait-free RenderDiagnostics::DeferredTileBinningTelemetry mismatch");
        }

        // Case 2: Mixed Standard PBR + Clearcoat + Anisotropy + Sheen
        {
            RenderWorld mixedWorld = stdWorld;
            AddMesh(mixedWorld, 201u, cube, cubeView, coatMat, 9101ull,
                    glm::translate(glm::mat4(1.0f), { -1.6f, 1.15f, -3.5f }), true, 0xFFFFFFFFu);
            AddMesh(mixedWorld, 202u, cube, cubeView, anisoMat, 9102ull,
                    glm::translate(glm::mat4(1.0f), { 0.0f, 1.15f, -3.5f }), true, 0xFFFFFFFFu);
            AddMesh(mixedWorld, 203u, cube, cubeView, sheenMat, 9103ull,
                    glm::translate(glm::mat4(1.0f), { 1.6f, 1.15f, -3.5f }), true, 0xFFFFFFFFu);

            std::vector<uint32_t> monoPx, binPx;
            VisDeferredTileTelemetry rbTelem{};
            ok &= Check(renderCase(mixedWorld, cam, MakeParitySettings(false, true, true, false, 0u), 5u,
                                   std::string(tag) + " Case2 Monolithic", monoPx),
                        std::string(tag) + " Case2 monolithic render failed");
            ok &= Check(renderCase(mixedWorld, cam, MakeParitySettings(true, true, true, false, 0u), 5u,
                                   std::string(tag) + " Case2 Binned", binPx, &rbTelem),
                        std::string(tag) + " Case2 binned render failed");

            const double psnr = ComputeImagePSNR(monoPx, binPx);
            std::cout << "[INFO] " << tag << " Case2 (Mixed PBR + Coat/Aniso/Sheen): PSNR=" << std::fixed << std::setprecision(2)
                      << psnr << " dB | Simple=" << rbTelem.SimpleTiles
                      << " Extended=" << rbTelem.ExtendedTiles
                      << " Skipped=" << rbTelem.SkippedTiles << "\n";
            ok &= Check(psnr >= 40.0, std::string(tag) + " Case2 PSNR must be >= 40.0 dB (got " + std::to_string(psnr) + ")");
            ok &= Check(rbTelem.SimpleTiles > 0u && rbTelem.ExtendedTiles > 0u && rbTelem.SkippedTiles > 0u && rbTelem.OverflowTiles == 0u,
                        std::string(tag) + " Case2 must classify both Simple and Extended tiles plus Skipped background");
        }

        // Case 3: Extended M37 Lighting (Rect Area Light + IES + Cookie + Custom LightChannelMask + DDGI)
        {
            RenderWorld extWorld{};
            extWorld.Skybox.Authored = true;
            extWorld.Skybox.Enabled = false;
            extWorld.Skybox.EnvironmentLighting = false;
            extWorld.DirectionalLight = stdWorld.DirectionalLight;
            extWorld.DirectionalLight->Intensity = 0.6f;

            AddMesh(extWorld, 301u, floorMesh, floorView, stdMats[3], 9003ull, glm::mat4(1.0f), true, 0x1u);
            AddMesh(extWorld, 302u, cube, cubeView, stdMats[0], 9000ull,
                    glm::translate(glm::mat4(1.0f), { -1.2f, 0.7f, -1.5f }), true, 0x1u);
            AddMesh(extWorld, 303u, cube, cubeView, stdMats[2], 9002ull,
                    glm::translate(glm::mat4(1.0f), { 1.2f, 0.7f, -1.5f }), true, 0x2u);

            RenderRectLight rl{};
            rl.EntityID = 310u;
            rl.Position = { 0.0f, 3.2f, -1.0f };
            rl.Direction = { 0.0f, -1.0f, 0.0f };
            rl.Up = { 0.0f, 0.0f, -1.0f };
            rl.Color = { 1.0f, 0.92f, 0.85f };
            rl.Intensity = 18.0f;
            rl.Width = 2.0f;
            rl.Height = 2.0f;
            rl.Range = 14.0f;
            rl.ShadowPolicy = AreaLightShadowPolicy::VSMSoftArea;
            rl.LightChannelMask = 0x1u;
            extWorld.RectLights.push_back(rl);

            RenderSpotLight sp{};
            sp.EntityID = 311u;
            sp.Position = { 1.2f, 3.2f, -1.5f };
            sp.Direction = { 0.0f, -1.0f, 0.0f };
            sp.InnerAngle = 35.0f;
            sp.OuterAngle = 55.0f;
            sp.Range = 14.0f;
            sp.Intensity = 22.0f;
            sp.Color = { 0.45f, 0.75f, 1.0f };
            sp.IESBindlessIndex = iesIdx;
            sp.CookieBindlessIndex = cookieIdx;
            sp.LightChannelMask = 0x2u;
            extWorld.SpotLights.push_back(sp);

            PerspectiveCamera extCam;
            extCam.SetPerspective(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 100.0f);
            extCam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 2.5f, 4.2f), glm::vec3(0.0f, 0.4f, -1.5f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 2.5f, 4.2f));

            std::vector<uint32_t> monoPx, binPx;
            VisDeferredTileTelemetry rbTelem{};
            ok &= Check(renderCase(extWorld, extCam, MakeParitySettings(false, true, false, true, 0u), 5u,
                                   std::string(tag) + " Case3 Monolithic", monoPx),
                        std::string(tag) + " Case3 monolithic render failed");
            ok &= Check(renderCase(extWorld, extCam, MakeParitySettings(true, true, false, true, 0u), 5u,
                                   std::string(tag) + " Case3 Binned", binPx, &rbTelem),
                        std::string(tag) + " Case3 binned render failed");

            const double psnr = ComputeImagePSNR(monoPx, binPx);
            std::cout << "[INFO] " << tag << " Case3 (Extended M37 Lighting + DDGI): PSNR=" << std::fixed << std::setprecision(2)
                      << psnr << " dB | Extended=" << rbTelem.ExtendedTiles << " Simple=" << rbTelem.SimpleTiles << "\n";
            ok &= Check(psnr >= 40.0, std::string(tag) + " Case3 PSNR must be >= 40.0 dB (got " + std::to_string(psnr) + ")");
            ok &= Check(rbTelem.ExtendedTiles > 0u, std::string(tag) + " Case3 must route extended tiles to CSMainFullExtended");
        }

        // Case 4: Overflow Fallback Stress (DeferredLightingTileCapacityOverride = 4u)
        {
            std::vector<uint32_t> binOvPx;
            VisDeferredTileTelemetry ovTelem{};
            RenderDeferredTileBinningDiagnostic ovWaitFree{};
            ok &= Check(renderCase(stdWorld, cam, MakeParitySettings(true, true, true, false, 4u), 5u,
                                   std::string(tag) + " Case4 Overflow", binOvPx, &ovTelem, &ovWaitFree),
                        std::string(tag) + " Case4 overflow fallback render failed");

            const double psnr = ComputeImagePSNR(case1MonoPx, binOvPx);
            uint32_t centerNonBlack = 0u;
            if (binOvPx.size() == static_cast<size_t>(kW) * kH) {
                for (uint32_t y = kH / 3u; y < (kH * 2u) / 3u; ++y) {
                    for (uint32_t x = kW / 4u; x < (kW * 3u) / 4u; ++x) {
                        if ((binOvPx[static_cast<size_t>(y) * kW + x] & 0x00FFFFFFu) != 0u) {
                            ++centerNonBlack;
                        }
                    }
                }
            }
            std::cout << "[INFO] " << tag << " Case4 (Overflow Fallback Cap=4): PSNR=" << std::fixed << std::setprecision(2)
                      << psnr << " dB | Overflow=" << ovTelem.OverflowTiles
                      << " GlobalFallback=" << ((ovTelem.Flags & kVisDeferredTelemFlagGlobalFallback) ? 1 : 0)
                      << " centerLitPx=" << centerNonBlack << "\n";
            ok &= Check(psnr >= 40.0, std::string(tag) + " Case4 overflow fallback PSNR must be >= 40.0 dB (got " + std::to_string(psnr) + ")");
            ok &= Check(centerNonBlack > 100u, std::string(tag) + " Case4 overflow fallback left black center pixels");
            ok &= Check(ovTelem.OverflowTiles > 0u &&
                        (ovTelem.Flags & kVisDeferredTelemFlagGlobalFallback) != 0u &&
                        ovWaitFree.FallbackToFullExtended,
                        std::string(tag) + " Case4 overflow telemetry/GlobalFallback flag must be set");
        }

        // Profiler ExportSummaryJson v2 integration check (on first backend)
#if KITE_ENABLE_PROFILER
        if (backend == RHI::RHIType::Direct3D12) {
            auto& prof = ProfilerSession::Get();
            const bool wasEnabled = prof.IsEnabled();
            prof.ClearHistory();
            prof.SetEnabled(true);
            BenchmarkMetadata meta{};
            meta.Backend = tag;
            meta.Resolution = "320x180";
            prof.BeginBenchmarkCapture(meta);

            const SceneRenderSettings sBin = MakeParitySettings(true, true, true, false, 0u);
            for (uint64_t frameId = 1ull; frameId <= 5ull; ++frameId) {
                prof.BeginFrame(frameId);
                RenderViewOverrides ov{};
                ov.ProfilerFrameIndex = frameId;
                renderer.RenderWorldView(stdWorld, cam, &col, &dep, sBin, nullptr, {}, frameId == 1ull,
                                         RenderViewKind::Main, 1.0f / 60.0f, &ov);
                ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": profiler capture frame failed");
                prof.EndFrame();
            }
            device.WaitIdle();
            // Flush last pending GPU timestamp slot by issuing one extra view consume
            {
                prof.BeginFrame(6ull);
                RenderViewOverrides ov{};
                ov.ProfilerFrameIndex = 6ull;
                renderer.RenderWorldView(stdWorld, cam, &col, &dep, sBin, nullptr, {}, false,
                                         RenderViewKind::Main, 1.0f / 60.0f, &ov);
                ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": profiler flush frame failed");
                prof.EndFrame();
                device.WaitIdle();
            }
            prof.EndBenchmarkCapture();

            const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "kite_m37b_summary_check";
            std::error_code ec;
            std::filesystem::create_directories(tempDir, ec);
            const std::filesystem::path summaryPath = tempDir / "summary_v2.json";
            ok &= Check(prof.ExportSummaryJson(summaryPath), std::string(tag) + ": ExportSummaryJson failed");
            const std::string json = ReadTextFile(summaryPath);
            ok &= Check(json.find("\"schemaVersion\": 2") != std::string::npos &&
                        json.find("\"deferredTileBinning\"") != std::string::npos &&
                        json.find("\"simpleTiles\"") != std::string::npos &&
                        json.find("\"extendedTiles\"") != std::string::npos &&
                        json.find("\"skippedTiles\"") != std::string::npos &&
                        json.find("VisDeferredTileClassify") != std::string::npos &&
                        json.find("VisDeferredLighting") != std::string::npos,
                        std::string(tag) + ": ExportSummaryJson v2 missing deferredTileBinning or VisDeferred pass timings");
            std::filesystem::remove_all(tempDir, ec);
            prof.ClearHistory();
            prof.SetEnabled(wasEnabled);
        }
#endif

        device.WaitIdle();
        renderer.Shutdown();

        const uint64_t valEnd = RHI::GetRHIValidationErrorCount();
        ok &= Check(valEnd == valStart,
                    std::string(tag) + ": RHI validation errors detected (" + std::to_string(valEnd - valStart) + ")");
        if (ok) {
            std::cout << "[PASS] " << tag << ": M37B VisDeferred tile binning parity, overflow fallback, telemetry & validation passed.\n";
        }
        return ok;
    }

    double ComputeMedian(std::vector<double> samples) {
        if (samples.empty()) return 0.0;
        std::sort(samples.begin(), samples.end());
        const size_t n = samples.size();
        return (n % 2u == 1u)
            ? samples[n / 2u]
            : 0.5 * (samples[n / 2u - 1u] + samples[n / 2u]);
    }

    double ComputeMean(const std::vector<double>& samples) {
        if (samples.empty()) return 0.0;
        double s = 0.0;
        for (double v : samples) s += v;
        return s / static_cast<double>(samples.size());
    }

    bool RunBenchmarkSuite(RHI::RHIType backend,
                           uint32_t measureFrames,
                           bool enableValidation) {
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
        devDesc.EnableValidation = enableValidation;
        if (!device.Init(devDesc)) {
            std::cerr << "[FAIL] Benchmark backend " << tag << " init failed.\n";
            return false;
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

        RHISceneRenderer renderer;
        if (!renderer.Init(device, false)) {
            std::cerr << "[FAIL] Benchmark RHISceneRenderer::Init failed.\n";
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

        auto sphere = RHI::RHIMesh::CreateSphere(0.65f, 20u, 28u);
        auto groundPlane = RHI::RHIMesh::CreatePlane(40.0f, 40.0f, 8u, 8u);
        if (!sphere || !sphere->IsValid() || !groundPlane || !groundPlane->IsValid()) return false;
        auto sphereView = sphere->CaptureView();
        auto groundView = groundPlane->CaptureView();

        std::vector<std::shared_ptr<RHI::RHIMaterial>> stdMats = {
            MakePBRMaterial("BenchStd0", { 0.85f, 0.25f, 0.20f, 1.0f }, 0.35f, 0.10f),
            MakePBRMaterial("BenchStd1", { 0.90f, 0.72f, 0.28f, 1.0f }, 0.22f, 0.88f),
            MakePBRMaterial("BenchStd2", { 0.22f, 0.55f, 0.85f, 1.0f }, 0.50f, 0.20f),
            MakePBRMaterial("BenchStd3", { 0.78f, 0.78f, 0.80f, 1.0f }, 0.62f, 0.05f)
        };

        RenderWorld benchWorld{};
        PopulateBenchmarkPBRWorld(benchWorld, sphere, sphereView, groundPlane, groundView, stdMats, 12u);

        struct BenchRes { uint32_t W; uint32_t H; const char* Name; };
        const BenchRes resolutions[] = {
            { 1920u, 1080u, "1080p" },
            { 2560u, 1440u, "1440p" }
        };

        std::cout << "\n=== M37B VisDeferredLighting 8x8 Tile Binning Benchmark (" << tag
                  << ", frames=" << measureFrames << ", validation=" << (enableValidation ? "ON" : "OFF") << ") ===\n";

        for (const auto& res : resolutions) {
            RHI::RHITexture col, dep;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(res.W, res.H, RHI::RHITextureFormat::RGBA8_UNORM, "M37BBenchCol");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource;
            if (!col.Init(colDesc) ||
                !dep.Init(RHI::RHITextureDesc::DepthStencil2D(res.W, res.H, RHI::RHITextureFormat::D32_FLOAT, "M37BBenchDep"))) {
                std::cerr << "[FAIL] Failed creating benchmark targets for " << res.Name << "\n";
                return false;
            }

            PerspectiveCamera cam;
            cam.SetPerspective(55.0f, static_cast<float>(res.W) / static_cast<float>(res.H), 0.1f, 100.0f);
            cam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 0.2f, 3.2f), glm::vec3(0.0f, 0.0f, -3.8f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 0.2f, 3.2f));

            auto runTimingPass = [&](bool enableBinning,
                                     std::vector<double>& outClassifyMs,
                                     std::vector<double>& outLightMs,
                                     std::vector<double>& outCombinedMs,
                                     VisDeferredTileTelemetry& outTelem) -> bool {
                const SceneRenderSettings s = MakeParitySettings(enableBinning, true, true, false, 0u);
                const uint32_t kWarmup = 10u;
                for (uint32_t f = 0u; f < kWarmup + measureFrames + 3u; ++f) {
                    renderer.RenderWorldView(benchWorld, cam, &col, &dep, s, nullptr, {}, f == 0u);
                    if (!renderer.WasLastRenderSuccessful()) {
                        if (const auto& firstErr = device.GetFirstError()) {
                            std::cerr << "[ERROR] RHIDevice::GetFirstError(): result=" << static_cast<int>(firstErr->NativeResult)
                                      << " op='" << firstErr->Operation
                                      << "' res='" << firstErr->Resource
                                      << "' timedOut=" << (firstErr->TimedOut ? 1 : 0)
                                      << " breadcrumbs='" << firstErr->BreadcrumbSummary << "' at frame " << f << "\n";
                        }
                        return false;
                    }
                    if (f >= kWarmup + 3u) {
                        const auto& tf = renderer.GetLastGPUTimingFrame();
                        if (tf.Validity == DiagnosticValidity::Valid) {
                            double clsMs = 0.0;
                            double lgtMs = 0.0;
                            bool foundLgt = false;
                            for (const auto& p : tf.Passes) {
                                if (p.Name == "VisDeferredTileClassify" && p.Validity == DiagnosticValidity::Valid) {
                                    clsMs = p.Milliseconds;
                                } else if (p.Name == "VisDeferredLighting" && p.Validity == DiagnosticValidity::Valid) {
                                    lgtMs = p.Milliseconds;
                                    foundLgt = true;
                                }
                            }
                            if (foundLgt) {
                                outClassifyMs.push_back(clsMs);
                                outLightMs.push_back(lgtMs);
                                outCombinedMs.push_back(clsMs + lgtMs);
                            }
                        }
                    }
                }
                device.WaitIdle();
                if (enableBinning) {
                    renderer.ReadbackLastDeferredTileTelemetry(outTelem);
                }
                return !outCombinedMs.empty();
            };

            std::vector<double> monoCls, monoLgt, monoComb;
            VisDeferredTileTelemetry unusedTelem{};
            if (!runTimingPass(false, monoCls, monoLgt, monoComb, unusedTelem)) {
                std::cerr << "[FAIL] Monolithic benchmark run failed at " << res.Name << "\n";
                return false;
            }

            std::vector<double> binCls, binLgt, binComb;
            VisDeferredTileTelemetry binTelem{};
            if (!runTimingPass(true, binCls, binLgt, binComb, binTelem)) {
                std::cerr << "[FAIL] Binned benchmark run failed at " << res.Name << "\n";
                return false;
            }

            const double monoAvg = ComputeMean(monoLgt);
            const double monoP50 = ComputeMedian(monoLgt);
            const double clsAvg = ComputeMean(binCls);
            const double clsP50 = ComputeMedian(binCls);
            const double lgtAvg = ComputeMean(binLgt);
            const double lgtP50 = ComputeMedian(binLgt);
            const double combAvg = ComputeMean(binComb);
            const double combP50 = ComputeMedian(binComb);
            const double speedupAvgPct = monoAvg > 1e-6 ? (1.0 - combAvg / monoAvg) * 100.0 : 0.0;
            const double speedupP50Pct = monoP50 > 1e-6 ? (1.0 - combP50 / monoP50) * 100.0 : 0.0;
            const double simplePct = binTelem.TotalTiles > 0u
                ? 100.0 * static_cast<double>(binTelem.SimpleTiles) / static_cast<double>(binTelem.TotalTiles)
                : 0.0;
            const double skippedPct = binTelem.TotalTiles > 0u
                ? 100.0 * static_cast<double>(binTelem.SkippedTiles) / static_cast<double>(binTelem.TotalTiles)
                : 0.0;

            std::cout << std::fixed << std::setprecision(1)
                      << "[" << res.Name << " " << res.W << "x" << res.H << "]\n"
                      << "  Tiles: Total=" << binTelem.TotalTiles
                      << " Simple=" << binTelem.SimpleTiles << " (" << simplePct << "%)"
                      << " Extended=" << binTelem.ExtendedTiles
                      << " Skipped=" << binTelem.SkippedTiles << " (" << skippedPct << "%)"
                      << " Overflow=" << binTelem.OverflowTiles << "\n"
                      << std::setprecision(4)
                      << "  Monolithic VisDeferredLighting:      avg=" << monoAvg << " ms, p50=" << monoP50 << " ms (" << monoLgt.size() << " samples)\n"
                      << "  Binned     VisDeferredTileClassify:  avg=" << clsAvg << " ms, p50=" << clsP50 << " ms\n"
                      << "  Binned     VisDeferredLighting:      avg=" << lgtAvg << " ms, p50=" << lgtP50 << " ms\n"
                      << "  Binned     Combined (Cls + Light):   avg=" << combAvg << " ms, p50=" << combP50 << " ms\n"
                      << std::setprecision(2)
                      << "  Speedup vs Monolithic:               avg=" << speedupAvgPct << "%, p50=" << speedupP50Pct << "%\n";
        }

        device.WaitIdle();
        renderer.Shutdown();
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    bool benchmark = false;
    bool enableValidation = true;
    uint32_t benchmarkFrames = 40u;
    std::optional<RHI::RHIType> requestedBackend;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--benchmark") {
            benchmark = true;
        } else if (arg == "--no-validation") {
            enableValidation = false;
        } else if (arg == "--frames" && i + 1 < argc) {
            benchmarkFrames = static_cast<uint32_t>(std::max(1, std::atoi(argv[++i])));
        } else if (arg == "--backend" && i + 1 < argc) {
            const std::string_view b = argv[++i];
            if (b == "vulkan" || b == "vk") {
                requestedBackend = RHI::RHIType::Vulkan;
            } else if (b == "d3d12" || b == "dx12") {
                requestedBackend = RHI::RHIType::Direct3D12;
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
    if (benchmark) {
        ok &= RunBenchmarkSuite(requestedBackend.value_or(RHI::RHIType::Direct3D12), benchmarkFrames, enableValidation);
    } else {
        ok &= RunCPUContractTests();
        if (!requestedBackend || *requestedBackend == RHI::RHIType::Direct3D12) {
            ok &= RunBackendParitySuite(RHI::RHIType::Direct3D12, enableValidation);
        }
        if (!requestedBackend || *requestedBackend == RHI::RHIType::Vulkan) {
            ok &= RunBackendParitySuite(RHI::RHIType::Vulkan, enableValidation);
        }
    }

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM37BVisDeferredBinningTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM37BVisDeferredBinningTests PASSED\n";
    return 0;
}
