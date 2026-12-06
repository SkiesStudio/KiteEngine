#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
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
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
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

    RHI::RHIResourceLayout GetTextureLayout(RHI::RHIDevice& device, RHI::RHITexture& tex) {
        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        return state.has_value() ? FromNRILayout(state->layout) : RHI::RHIResourceLayout::ShaderResource;
    }

    bool ReadbackRGBA8Texture(RHI::RHIDevice& device,
                              RHI::RHITexture& tex,
                              std::vector<uint32_t>& outPixels) {
        if (!tex.IsValid()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t rowAlign = std::max(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 4u) + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = bufSize;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M37W0ReadbackRGBA8";
        if (!rb.Init(rbDesc)) return false;

        const auto currentLayout = GetTextureLayout(device, tex);
        RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), currentLayout, RHI::RHIResourceLayout::CopySource);

        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        const auto* srcBytes = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        srcBytes + static_cast<size_t>(y) * rowPitch,
                        static_cast<size_t>(w) * 4u);
        }
        rb.Unmap();
        return true;
    }

    float HalfToFloat(uint16_t h) {
        const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16u;
        const uint32_t exp = (h >> 10u) & 0x1Fu;
        const uint32_t mant = h & 0x03FFu;
        uint32_t bits = 0u;
        if (exp == 0u) {
            if (mant == 0u) {
                bits = sign;
            } else {
                uint32_t m = mant;
                uint32_t e = 127u - 14u;
                while ((m & 0x0400u) == 0u) {
                    m <<= 1u;
                    --e;
                }
                bits = sign | (e << 23u) | ((m & 0x03FFu) << 13u);
            }
        } else if (exp == 31u) {
            bits = sign | 0x7F800000u | (mant << 13u);
        } else {
            bits = sign | ((exp + (127u - 15u)) << 23u) | (mant << 13u);
        }
        float out = 0.0f;
        std::memcpy(&out, &bits, sizeof(float));
        return out;
    }

    bool ReadbackRGBA16FTexture(RHI::RHIDevice& device,
                                RHI::RHITexture& tex,
                                std::vector<glm::vec4>& outPixels) {
        if (!tex.IsValid()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t rowAlign = std::max(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 8u) + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = bufSize;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M37W0ReadbackRGBA16F";
        if (!rb.Init(rbDesc)) return false;

        const auto currentLayout = GetTextureLayout(device, tex);
        RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), currentLayout, RHI::RHIResourceLayout::CopySource);

        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        const auto* srcBytes = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0u; y < h; ++y) {
            const auto* row = reinterpret_cast<const uint16_t*>(srcBytes + static_cast<size_t>(y) * rowPitch);
            for (uint32_t x = 0u; x < w; ++x) {
                const uint16_t* p = row + static_cast<size_t>(x) * 4u;
                outPixels[static_cast<size_t>(y) * w + x] = glm::vec4(
                    HalfToFloat(p[0]), HalfToFloat(p[1]), HalfToFloat(p[2]), HalfToFloat(p[3]));
            }
        }
        rb.Unmap();
        return true;
    }

    struct RGBStats {
        double MeanR = 0.0;
        double MeanG = 0.0;
        double MeanB = 0.0;
        double MeanLuma = 0.0;
    };

    RGBStats ComputeRegionStats(const std::vector<uint32_t>& pixels,
                                uint32_t w,
                                uint32_t x0, uint32_t y0,
                                uint32_t x1, uint32_t y1) {
        RGBStats stats{};
        uint64_t count = 0u;
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x < x1; ++x) {
                const uint32_t rgba = pixels[static_cast<size_t>(y) * w + x];
                const double r = static_cast<double>(rgba & 0xFFu);
                const double g = static_cast<double>((rgba >> 8u) & 0xFFu);
                const double b = static_cast<double>((rgba >> 16u) & 0xFFu);
                stats.MeanR += r;
                stats.MeanG += g;
                stats.MeanB += b;
                stats.MeanLuma += 0.2126 * r + 0.7152 * g + 0.0722 * b;
                ++count;
            }
        }
        if (count > 0u) {
            const double inv = 1.0 / static_cast<double>(count);
            stats.MeanR *= inv;
            stats.MeanG *= inv;
            stats.MeanB *= inv;
            stats.MeanLuma *= inv;
        }
        return stats;
    }

    double ComputeMeanAbsRGBDiff(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double sum = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            const int dr = std::abs(static_cast<int>(a[i] & 0xFFu) - static_cast<int>(b[i] & 0xFFu));
            const int dg = std::abs(static_cast<int>((a[i] >> 8u) & 0xFFu) - static_cast<int>((b[i] >> 8u) & 0xFFu));
            const int db = std::abs(static_cast<int>((a[i] >> 16u) & 0xFFu) - static_cast<int>((b[i] >> 16u) & 0xFFu));
            sum += static_cast<double>(dr + dg + db) / 3.0;
        }
        return sum / static_cast<double>(a.size());
    }

    bool VerifyHDRFiniteNonNegative(const std::vector<glm::vec4>& pixels, const std::string& label) {
        if (pixels.empty()) return Check(false, label + ": empty HDR readback");
        for (size_t i = 0u; i < pixels.size(); ++i) {
            const auto& p = pixels[i];
            if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b) || !std::isfinite(p.a) ||
                p.r < 0.0f || p.g < 0.0f || p.b < 0.0f) {
                return Check(false, label + ": non-finite or negative HDR pixel at index " + std::to_string(i) +
                                    " (" + std::to_string(p.r) + ", " + std::to_string(p.g) + ", " +
                                    std::to_string(p.b) + ", " + std::to_string(p.a) + ")");
            }
        }
        return true;
    }

    SceneRenderSettings MakeBaseSettings() {
        SceneRenderSettings s{};
        s.ClearColor = { 0.0f, 0.0f, 0.0f, 1.0f };
        s.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        s.EnableBindlessMaterials = true;
        s.EnableSkybox = true;
        s.EnablePhysicalAtmosphere = true;
        s.EnableDynamicSkyIBL = false;
        s.EnableVolumetricClouds = false;
        s.EnableVolumetricFog = false;
        s.EnableShadows = false;
        s.EnableGTAO = false;
        s.EnableContactShadows = false;
        s.EnableSSR = false;
        s.EnablePlanarReflections = false;
        s.EnableBloom = false;
        s.EnableTAA = false;
        s.EnableFXAA = false;
        s.EnableAutoExposure = false;
        s.EnableToneMapping = true;
        s.ToneMappingMode = 0;
        s.Exposure = 1.0f;
        return s;
    }

    void ConfigurePhysicalAtmosphereWorld(RenderWorld& world, const glm::vec3& sunDir, float sunIntensity) {
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(sunDir);
        sun.Color = { 1.0f, 0.98f, 0.94f };
        sun.Intensity = sunIntensity;
        sun.AmbientIntensity = 0.35f;
        sun.CastsShadows = false;
        world.DirectionalLight = sun;

        world.Skybox.Authored = true;
        world.Skybox.Enabled = true;
        world.Skybox.EnvironmentLighting = true;
        world.Skybox.SyncWithSun = true;
        world.Skybox.Type = 2; // PhysicalAtmosphere (Hillaire 2020)
        world.Skybox.Intensity = 1.0f;
        world.Skybox.Exposure = 1.0f;
        world.Skybox.Turbidity = 1.0f;
        world.Skybox.AerialPerspectiveDistanceKm = 16.0f;
        world.Skybox.AerialPerspectiveIntensity = 1.0f;
        world.Skybox.AtmosphericWeatherTurbidity = 1.0f;
    }

    bool RunBackendSuite(RHI::RHIType backend) {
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
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping M37 Wave 0 check.\n";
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

        // 1. Root signature audit (strict <= 64 DWORD D3D12 / Vulkan parity budget)
        {
            const uint32_t atmoDwords = renderer.GetPhysicalAtmosphereRootSignatureDwords();
            const uint32_t cloudDwords = renderer.GetVolumetricCloudsRootSignatureDwords();
            ok &= Check(atmoDwords > 0u && atmoDwords <= 64u,
                        std::string(tag) + ": PhysicalAtmosphere root sig DWORDs out of range: " + std::to_string(atmoDwords));
            ok &= Check(cloudDwords > 0u && cloudDwords <= 64u,
                        std::string(tag) + ": VolumetricClouds root sig DWORDs out of range: " + std::to_string(cloudDwords));
        }

        constexpr uint32_t kW = 128u;
        constexpr uint32_t kH = 128u;
        RHI::RHITexture col8, colHDR, dep;
        auto col8Desc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M37W0Col8");
        col8Desc.Usage = col8Desc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        auto colHDRDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA16_FLOAT, "M37W0ColHDR");
        colHDRDesc.Usage = colHDRDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!Check(col8.Init(col8Desc) &&
                   colHDR.Init(colHDRDesc) &&
                   dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M37W0Dep")),
                   std::string(tag) + ": failed creating 128x128 render targets")) {
            return false;
        }

        auto cubeMesh = RHI::RHIMesh::CreateCube(2.0f);
        auto planeMesh = RHI::RHIMesh::CreatePlane(1500.0f, 1500.0f, 1u, 1u);
        if (!Check(cubeMesh && cubeMesh->IsValid() && planeMesh && planeMesh->IsValid(),
                   std::string(tag) + ": failed creating primitive test meshes")) {
            return false;
        }
        auto cubeView = cubeMesh->CaptureView();
        auto planeView = planeMesh->CaptureView();

        RHI::RHIMaterialDesc greyMatDesc{};
        greyMatDesc.Name = "M37W0NeutralGrey";
        greyMatDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        greyMatDesc.BaseColor = { 0.72f, 0.72f, 0.72f, 1.0f };
        greyMatDesc.Roughness = 0.65f;
        greyMatDesc.Metallic = 0.0f;
        auto greyMat = std::make_shared<RHI::RHIMaterial>(greyMatDesc);

        RHI::RHIMaterialDesc darkMatDesc{};
        darkMatDesc.Name = "M37W0DarkWall";
        darkMatDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        darkMatDesc.BaseColor = { 0.14f, 0.14f, 0.14f, 1.0f };
        darkMatDesc.Roughness = 0.90f;
        darkMatDesc.Metallic = 0.0f;
        auto darkMat = std::make_shared<RHI::RHIMaterial>(darkMatDesc);

        RHI::RHIMaterialDesc floorMatDesc{};
        floorMatDesc.Name = "M37W0ShadowFloor";
        floorMatDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        floorMatDesc.BaseColor = { 0.80f, 0.80f, 0.80f, 1.0f };
        floorMatDesc.Roughness = 0.90f;
        floorMatDesc.Metallic = 0.0f;
        auto floorMat = std::make_shared<RHI::RHIMaterial>(floorMatDesc);

        auto addMesh = [](RenderWorld& world,
                          uint32_t id,
                          const std::shared_ptr<RHI::RHIMesh>& mesh,
                          const std::shared_ptr<const RHI::RHIMeshView>& view,
                          const std::shared_ptr<RHI::RHIMaterial>& mat,
                          uint64_t matUUID,
                          const glm::mat4& xform) {
            RenderMeshInstance inst{};
            inst.EntityID = id;
            inst.StableUUID = static_cast<uint64_t>(id);
            inst.WorldTransform = xform;
            inst.PrevWorldTransform = xform;
            inst.CastsShadows = false;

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
            world.EmplaceMeshInstance(inst, mRec, mtRec);
        };

        auto renderAndRead8 = [&](const RenderWorld& world,
                                  const PerspectiveCamera& cam,
                                  const SceneRenderSettings& settings,
                                  bool cameraCut,
                                  std::vector<uint32_t>& outPixels,
                                  const std::string& label) -> bool {
            renderer.RenderWorldView(world, cam, &col8, &dep, settings, nullptr, {}, cameraCut);
            device.WaitIdle();
            bool rOk = Check(renderer.WasLastRenderSuccessful(), std::string(tag) + " [" + label + "]: RenderWorldView(8-bit) failed");
            rOk &= Check(ReadbackRGBA8Texture(device, col8, outPixels), std::string(tag) + " [" + label + "]: ReadbackRGBA8 failed");
            return rOk;
        };

        auto renderAndReadHDR = [&](const RenderWorld& world,
                                    const PerspectiveCamera& cam,
                                    SceneRenderSettings settings,
                                    bool cameraCut,
                                    std::vector<glm::vec4>& outPixels,
                                    const std::string& label) -> bool {
            settings.EnableToneMapping = false;
            renderer.RenderWorldView(world, cam, &colHDR, &dep, settings, nullptr, {}, cameraCut);
            device.WaitIdle();
            bool rOk = Check(renderer.WasLastRenderSuccessful(), std::string(tag) + " [" + label + "]: RenderWorldView(HDR) failed");
            rOk &= Check(ReadbackRGBA16FTexture(device, colHDR, outPixels), std::string(tag) + " [" + label + "]: ReadbackRGBA16F failed");
            return rOk;
        };

        // 2. Physical Atmosphere: Noon (cool blue zenith) vs Sunset (warm orange/red horizon) + HDR finiteness
        {
            const SceneRenderSettings settings = MakeBaseSettings();

            // Noon zenith
            RenderWorld noonWorld{};
            ConfigurePhysicalAtmosphereWorld(noonWorld, glm::vec3(0.15f, 0.95f, 0.25f), 1.0f);
            PerspectiveCamera noonCam;
            noonCam.SetPerspective(60.0f, 1.0f, 0.1f, 20000.0f);
            noonCam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(0.0f, 5.85f, -0.52f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 5.0f, 0.0f));

            std::vector<uint32_t> noon8;
            std::vector<glm::vec4> noonHDR;
            ok &= renderAndRead8(noonWorld, noonCam, settings, true, noon8, "AtmoNoon");
            ok &= renderAndReadHDR(noonWorld, noonCam, settings, true, noonHDR, "AtmoNoonHDR");
            ok &= VerifyHDRFiniteNonNegative(noonHDR, std::string(tag) + " [AtmoNoonHDR]");
            if (noon8.size() == static_cast<size_t>(kW) * kH) {
                const auto stats = ComputeRegionStats(noon8, kW, 16u, 16u, kW - 16u, kH - 16u);
                ok &= Check(stats.MeanB > stats.MeanR + 5.0 && stats.MeanLuma > 5.0,
                            std::string(tag) + " [AtmoNoon]: expected cool blue zenith (B > R), got RGB=(" +
                            std::to_string(stats.MeanR) + ", " + std::to_string(stats.MeanG) + ", " +
                            std::to_string(stats.MeanB) + ")");
            }

            // Sunset horizon
            RenderWorld sunsetWorld{};
            ConfigurePhysicalAtmosphereWorld(sunsetWorld, glm::vec3(0.0f, 0.04f, -1.0f), 1.0f);
            PerspectiveCamera sunsetCam;
            sunsetCam.SetPerspective(60.0f, 1.0f, 0.1f, 20000.0f);
            sunsetCam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(0.0f, 5.15f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 5.0f, 0.0f));

            std::vector<uint32_t> sunset8;
            std::vector<glm::vec4> sunsetHDR;
            ok &= renderAndRead8(sunsetWorld, sunsetCam, settings, true, sunset8, "AtmoSunset");
            ok &= renderAndReadHDR(sunsetWorld, sunsetCam, settings, true, sunsetHDR, "AtmoSunsetHDR");
            ok &= VerifyHDRFiniteNonNegative(sunsetHDR, std::string(tag) + " [AtmoSunsetHDR]");
            if (sunset8.size() == static_cast<size_t>(kW) * kH) {
                const auto stats = ComputeRegionStats(sunset8, kW, 16u, 16u, kW - 16u, kH - 16u);
                ok &= Check(stats.MeanR > stats.MeanB + 5.0 && stats.MeanLuma > 5.0,
                            std::string(tag) + " [AtmoSunset]: expected warm sunset horizon (R > B), got RGB=(" +
                            std::to_string(stats.MeanR) + ", " + std::to_string(stats.MeanG) + ", " +
                            std::to_string(stats.MeanB) + ")");
            }
        }

        // 3. Aerial Perspective LUT Distance Attenuation (20m near slab vs 8km far slab)
        {
            SceneRenderSettings apSettings = MakeBaseSettings();
            apSettings.EnableVolumetricFog = true;
            apSettings.FogDensity = 0.0001f;
            apSettings.FogMaxDistance = 200.0f;
            apSettings.FogTemporalWeight = 0.0f;

            PerspectiveCamera apCam;
            apCam.SetPerspective(60.0f, 1.0f, 0.5f, 20000.0f);
            apCam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(0.0f, 5.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 5.0f, 0.0f));

            auto runAPCase = [&](float distM, float halfExtentXY, std::vector<uint32_t>& outPx, const char* lbl) {
                RenderWorld w{};
                ConfigurePhysicalAtmosphereWorld(w, glm::vec3(0.25f, 0.85f, 0.45f), 1.0f);
                const glm::mat4 xf = glm::scale(
                    glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 5.0f, -distM)),
                    glm::vec3(halfExtentXY, halfExtentXY, std::max(0.2f, halfExtentXY * 0.02f)));
                addMesh(w, 1u, cubeMesh, cubeView, darkMat, 3001ull, xf);
                ok &= renderAndRead8(w, apCam, apSettings, true, outPx, lbl);
            };

            std::vector<uint32_t> nearPx, farPx;
            runAPCase(20.0f, 12.0f, nearPx, "AerialNear20m");
            runAPCase(8000.0f, 4800.0f, farPx, "AerialFar8km");
            if (nearPx.size() == static_cast<size_t>(kW) * kH && farPx.size() == static_cast<size_t>(kW) * kH) {
                const auto nearStats = ComputeRegionStats(nearPx, kW, 40u, 40u, kW - 40u, kH - 40u);
                const auto farStats = ComputeRegionStats(farPx, kW, 40u, 40u, kW - 40u, kH - 40u);
                const double nearBlueShift = nearStats.MeanB - nearStats.MeanR;
                const double farBlueShift = farStats.MeanB - farStats.MeanR;
                ok &= Check(farStats.MeanB > nearStats.MeanB + 4.0 || farStats.MeanLuma > nearStats.MeanLuma + 4.0,
                            std::string(tag) + " [AerialPerspective]: expected 8km surface to receive atmospheric in-scattering vs 20m. nearRGB=(" +
                            std::to_string(nearStats.MeanR) + "," + std::to_string(nearStats.MeanG) + "," + std::to_string(nearStats.MeanB) +
                            ") farRGB=(" + std::to_string(farStats.MeanR) + "," + std::to_string(farStats.MeanG) + "," + std::to_string(farStats.MeanB) + ")");
                ok &= Check(farBlueShift > nearBlueShift + 2.0,
                            std::string(tag) + " [AerialPerspective]: expected bluer aerial tint at 8km (far B-R=" +
                            std::to_string(farBlueShift) + ", near B-R=" + std::to_string(nearBlueShift) + ")");
            }
        }

        // 4. Amortized Dynamic Sky IBL (N = 6 frames)
        {
            SceneRenderSettings iblSettings = MakeBaseSettings();
            iblSettings.EnableDynamicSkyIBL = true;
            iblSettings.DynamicSkyIBLAmortizationFrames = 6u;

            RenderWorld iblWorld{};
            ConfigurePhysicalAtmosphereWorld(iblWorld, glm::vec3(0.0f, 0.06f, -1.0f), 1.0f);
            iblWorld.DirectionalLight->AmbientIntensity = 1.0f;
            // Cube centered at (0, 0, -6); visible +Z face normal is opposite the -Z sun so direct N·L <= 0
            addMesh(iblWorld, 10u, cubeMesh, cubeView, greyMat, 3002ull,
                    glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -6.0f)), glm::vec3(2.0f)));

            PerspectiveCamera iblCam;
            iblCam.SetPerspective(55.0f, 1.0f, 0.1f, 500.0f);
            iblCam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -6.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 0.0f, 0.0f));

            const uint32_t genStart = renderer.GetDynamicSkyIBLGeneration();
            for (uint32_t f = 0u; f < 6u; ++f) {
                renderer.RenderWorldView(iblWorld, iblCam, &col8, &dep, iblSettings, nullptr, {}, f == 0u);
                device.WaitIdle();
                ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + " [DynamicSkyIBL twilight step]: render failed");
                if (f == 0u) {
                    const uint32_t updated = renderer.GetDynamicSkyIBLFacesUpdatedLastFrame();
                    ok &= Check(updated > 0u && updated < 6u,
                                std::string(tag) + " [DynamicSkyIBL]: expected amortized updates (< 6 stages) on frame 0, got " +
                                std::to_string(updated));
                }
            }
            const uint32_t gen1 = renderer.GetDynamicSkyIBLGeneration();
            ok &= Check(renderer.HasPublishedDynamicSkyIBL() && gen1 > genStart && renderer.GetDynamicSkyIBLRefreshCount() >= 1u,
                        std::string(tag) + " [DynamicSkyIBL]: expected published dynamic sky IBL after 6 amortized frames (gen1=" +
                        std::to_string(gen1) + ", refreshCount=" + std::to_string(renderer.GetDynamicSkyIBLRefreshCount()) + ")");

            // Frame 7 samples the published Cycle-1 IBL
            std::vector<uint32_t> twilightIBLPx;
            ok &= renderAndRead8(iblWorld, iblCam, iblSettings, false, twilightIBLPx, "DynamicSkyIBLTwiSample");

            // Change sun to bright noon and complete Cycle 2 across 6 amortized frames
            ConfigurePhysicalAtmosphereWorld(iblWorld, glm::vec3(0.0f, 0.96f, -0.28f), 1.0f);
            iblWorld.DirectionalLight->AmbientIntensity = 1.0f;
            for (uint32_t f = 0u; f < 6u; ++f) {
                renderer.RenderWorldView(iblWorld, iblCam, &col8, &dep, iblSettings, nullptr, {}, false);
                device.WaitIdle();
                ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + " [DynamicSkyIBL noon step]: render failed");
            }
            const uint32_t gen2 = renderer.GetDynamicSkyIBLGeneration();
            ok &= Check(gen2 > gen1,
                        std::string(tag) + " [DynamicSkyIBL]: expected generation increment after sun change cycle (gen1=" +
                        std::to_string(gen1) + ", gen2=" + std::to_string(gen2) + ")");

            // Sample Cycle-2 IBL on surface
            std::vector<uint32_t> noonIBLPx;
            ok &= renderAndRead8(iblWorld, iblCam, iblSettings, false, noonIBLPx, "DynamicSkyIBLNoonSample");

            if (twilightIBLPx.size() == static_cast<size_t>(kW) * kH && noonIBLPx.size() == static_cast<size_t>(kW) * kH) {
                const auto twiStats = ComputeRegionStats(twilightIBLPx, kW, 48u, 48u, kW - 48u, kH - 48u);
                const auto noonStats = ComputeRegionStats(noonIBLPx, kW, 48u, 48u, kW - 48u, kH - 48u);
                const double deltaLuma = std::abs(noonStats.MeanLuma - twiStats.MeanLuma);
                ok &= Check(deltaLuma > 3.0 || (noonStats.MeanB > twiStats.MeanB + 4.0),
                            std::string(tag) + " [DynamicSkyIBL]: expected visible surface shading shift from twilight to noon IBL. twiRGB=(" +
                            std::to_string(twiStats.MeanR) + "," + std::to_string(twiStats.MeanG) + "," + std::to_string(twiStats.MeanB) +
                            ") noonRGB=(" + std::to_string(noonStats.MeanR) + "," + std::to_string(noonStats.MeanG) + "," + std::to_string(noonStats.MeanB) + ")");
            }
        }

        // 5. Volumetric Clouds, M32 Wind Advection & 512x512 CloudShadowMap
        {
            SceneRenderSettings cloudSettings = MakeBaseSettings();
            cloudSettings.EnableVolumetricClouds = false;

            RenderWorld cloudWorld{};
            ConfigurePhysicalAtmosphereWorld(cloudWorld, glm::vec3(0.20f, 0.90f, 0.35f), 1.0f);
            cloudWorld.VolumetricClouds.Authored = true;
            cloudWorld.VolumetricClouds.Enabled = true;
            cloudWorld.VolumetricClouds.Coverage = 0.78f;
            cloudWorld.VolumetricClouds.Density = 0.08f;
            cloudWorld.VolumetricClouds.DetailErosion = 0.35f;
            cloudWorld.VolumetricClouds.ShadowExtentMeters = 4000.0f;
            cloudWorld.VolumetricClouds.ShadowIntensity = 0.92f;
            cloudWorld.VolumetricClouds.TemporalBlendFactor = 0.0f;
            cloudWorld.VolumetricClouds.MaxRaymarchSteps = 32u;

            PerspectiveCamera skyCam;
            skyCam.SetPerspective(60.0f, 1.0f, 0.1f, 20000.0f);
            skyCam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(0.0f, 5.65f, -0.76f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 5.0f, 0.0f));

            std::vector<uint32_t> skyClearPx, skyCloudPx;
            std::vector<glm::vec4> skyCloudHDR;
            ok &= renderAndRead8(cloudWorld, skyCam, cloudSettings, true, skyClearPx, "CloudsClearSky");

            cloudSettings.EnableVolumetricClouds = true;
            ok &= renderAndRead8(cloudWorld, skyCam, cloudSettings, true, skyCloudPx, "CloudsActive");
            ok &= renderAndReadHDR(cloudWorld, skyCam, cloudSettings, true, skyCloudHDR, "CloudsActiveHDR");
            ok &= VerifyHDRFiniteNonNegative(skyCloudHDR, std::string(tag) + " [CloudsActiveHDR]");

            const double skyDelta = ComputeMeanAbsRGBDiff(skyClearPx, skyCloudPx);
            ok &= Check(skyDelta > 4.0,
                        std::string(tag) + " [VolumetricClouds]: expected cloud coverage to visibly alter sky appearance (meanAbsDiff=" +
                        std::to_string(skyDelta) + ")");

            // Wind advection over time via M32 RenderWindEnvironment
            cloudWorld.Wind.Enabled = 1u;
            cloudWorld.Wind.GlobalDirAndSpeed = glm::vec4(1.0f, 0.0f, 0.0f, 250.0f);
            cloudWorld.Wind.WindSimTime = 0.0f;
            cloudWorld.SceneTime = 0.0f;
            std::vector<uint32_t> windT0Px, windT1Px;
            ok &= renderAndRead8(cloudWorld, skyCam, cloudSettings, true, windT0Px, "CloudsWindT0");

            cloudWorld.Wind.WindSimTime = 25.0f;
            cloudWorld.SceneTime = 25.0f;
            ok &= renderAndRead8(cloudWorld, skyCam, cloudSettings, true, windT1Px, "CloudsWindT1");
            const double windDelta = ComputeMeanAbsRGBDiff(windT0Px, windT1Px);
            ok &= Check(windDelta > 2.0,
                        std::string(tag) + " [VolumetricClouds Wind]: expected M32 wind advection to shift cloud pattern (meanAbsDiff=" +
                        std::to_string(windDelta) + ")");

            // CloudShadowMap darkening on sunlit ground plane
            RenderWorld shadowGroundWorld{};
            ConfigurePhysicalAtmosphereWorld(shadowGroundWorld, glm::vec3(0.15f, 0.98f, 0.10f), 3.0f);
            shadowGroundWorld.DirectionalLight->AmbientIntensity = 0.05f;
            shadowGroundWorld.DirectionalLight->CastsShadows = false;
            shadowGroundWorld.VolumetricClouds.Authored = true;
            shadowGroundWorld.VolumetricClouds.Enabled = true;
            shadowGroundWorld.VolumetricClouds.Coverage = 0.90f;
            shadowGroundWorld.VolumetricClouds.Density = 0.12f;
            shadowGroundWorld.VolumetricClouds.ShadowExtentMeters = 4000.0f;
            shadowGroundWorld.VolumetricClouds.ShadowIntensity = 0.95f;
            shadowGroundWorld.VolumetricClouds.TemporalBlendFactor = 0.0f;
            addMesh(shadowGroundWorld, 20u, planeMesh, planeView, floorMat, 3003ull, glm::mat4(1.0f));

            PerspectiveCamera groundCam;
            groundCam.SetPerspective(55.0f, 1.0f, 0.5f, 5000.0f);
            groundCam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 80.0f, 120.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 80.0f, 120.0f));

            std::vector<uint32_t> groundLitPx, groundCloudShadowPx;
            cloudSettings.EnableVolumetricClouds = false;
            ok &= renderAndRead8(shadowGroundWorld, groundCam, cloudSettings, true, groundLitPx, "CloudShadowGroundLit");

            cloudSettings.EnableVolumetricClouds = true;
            ok &= renderAndRead8(shadowGroundWorld, groundCam, cloudSettings, true, groundCloudShadowPx, "CloudShadowGroundShadowed");

            if (groundLitPx.size() == static_cast<size_t>(kW) * kH &&
                groundCloudShadowPx.size() == static_cast<size_t>(kW) * kH) {
                const auto litStats = ComputeRegionStats(groundLitPx, kW, 16u, 16u, kW - 16u, kH - 16u);
                const auto shStats = ComputeRegionStats(groundCloudShadowPx, kW, 16u, 16u, kW - 16u, kH - 16u);
                ok &= Check(shStats.MeanLuma + 3.0 < litStats.MeanLuma,
                            std::string(tag) + " [CloudShadowMap]: expected cloud shadows to darken sunlit ground (litLuma=" +
                            std::to_string(litStats.MeanLuma) + ", shadowedLuma=" + std::to_string(shStats.MeanLuma) + ")");
            }
        }

        // 6. ProceduralAtmospheric SkyboxType == 0 regression check
        {
            SceneRenderSettings procSettings = MakeBaseSettings();
            procSettings.EnableVolumetricClouds = false;
            RenderWorld procWorld{};
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.2f, 0.8f, 0.4f));
            sun.Intensity = 1.0f;
            sun.CastsShadows = false;
            procWorld.DirectionalLight = sun;
            procWorld.Skybox.Authored = true;
            procWorld.Skybox.Enabled = true;
            procWorld.Skybox.EnvironmentLighting = true;
            procWorld.Skybox.Type = 0; // ProceduralAtmospheric
            procWorld.Skybox.ZenithColor = { 0.2f, 0.4f, 0.8f, 1.0f };
            procWorld.Skybox.HorizonColor = { 0.6f, 0.75f, 0.9f, 1.0f };

            PerspectiveCamera procCam;
            procCam.SetPerspective(60.0f, 1.0f, 0.1f, 5000.0f);
            procCam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(0.0f, 5.4f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 5.0f, 0.0f));

            std::vector<uint32_t> procPx;
            ok &= renderAndRead8(procWorld, procCam, procSettings, true, procPx, "ProceduralSkyRegression");
            if (procPx.size() == static_cast<size_t>(kW) * kH) {
                const auto stats = ComputeRegionStats(procPx, kW, 16u, 16u, kW - 16u, kH - 16u);
                ok &= Check(stats.MeanLuma > 5.0,
                            std::string(tag) + " [ProceduralSkyRegression]: expected non-black procedural skybox, got luma=" +
                            std::to_string(stats.MeanLuma));
            }
        }

        const uint64_t valEnd = RHI::GetRHIValidationErrorCount();
        ok &= Check(valEnd == valStart,
                    std::string(tag) + ": validation errors detected (" + std::to_string(valEnd - valStart) + ")");
        if (ok) {
            std::cout << "[PASS] " << tag << ": PhysicalAtmosphere (noon/sunset/aerial), DynamicSkyIBL (amortized), VolumetricClouds (wind + CloudShadowMap), and ProceduralSky regression passed with 0 validation errors.\n";
        }
        return ok;
    }

} // namespace

int main() {
    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string subErr;
    if (!subsystems.InitAll(&subErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << subErr << "\n";
        return 1;
    }

    bool ok = true;
    ok &= RunBackendSuite(RHI::RHIType::Direct3D12);
    ok &= RunBackendSuite(RHI::RHIType::Vulkan);

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KitePhysicalAtmosphereAndCloudsTests FAILED\n";
        return 1;
    }
    std::cout << "KitePhysicalAtmosphereAndCloudsTests PASSED\n";
    return 0;
}
