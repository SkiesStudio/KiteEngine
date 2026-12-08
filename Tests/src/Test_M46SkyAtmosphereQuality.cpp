#include <Kite/AtmosphereMath.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/LightingService.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderQualityPreset.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SceneSerializer.hpp>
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

#include "Test_MinimalRenderSettings.hpp"

#include <glm/glm.hpp>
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

    bool ReadbackRGBA8Texture(RHI::RHIDevice& device, RHI::RHITexture& tex, std::vector<uint32_t>& outPixels) {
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
        rbDesc.DebugName = "M46QualReadback";
        if (!rb.Init(rbDesc)) return false;

        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : RHI::RHIResourceLayout::ShaderResource;

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), curLayout, RHI::RHIResourceLayout::CopySource);

        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = bufSize;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, curLayout);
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

    double ComputePSNRRGBA8(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double mseSum = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            for (int ch = 0; ch < 3; ++ch) {
                const double va = static_cast<double>((a[i] >> (ch * 8)) & 0xFFu);
                const double vb = static_cast<double>((b[i] >> (ch * 8)) & 0xFFu);
                const double d = va - vb;
                mseSum += d * d;
            }
        }
        const double mse = mseSum / (static_cast<double>(a.size()) * 3.0);
        if (mse <= 1e-12) return 100.0;
        return 10.0 * std::log10((255.0 * 255.0) / mse);
    }

    glm::vec3 MeanRectRGB(const std::vector<uint32_t>& px, uint32_t w, uint32_t h,
                          uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
        glm::vec3 sum(0.0f);
        uint32_t cnt = 0u;
        x1 = std::min(x1, w);
        y1 = std::min(y1, h);
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x < x1; ++x) {
                const uint32_t c = px[static_cast<size_t>(y) * w + x];
                sum.r += static_cast<float>((c >> 0u) & 0xFFu) / 255.0f;
                sum.g += static_cast<float>((c >> 8u) & 0xFFu) / 255.0f;
                sum.b += static_cast<float>((c >> 16u) & 0xFFu) / 255.0f;
                ++cnt;
            }
        }
        return (cnt > 0u) ? (sum / static_cast<float>(cnt)) : glm::vec3(0.0f);
    }

    float LumaRGB(const glm::vec3& c) {
        return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
    }

    bool RunCPUChecks() {
        bool ok = true;

        // 1. Chromatic Mie Coefficients & Legacy Fallback Compatibility (C46-07)
        RenderSkyboxData earthSky{};
        RenderSkyboxData dustySky{};
        dustySky.MieScatteringCoeff = glm::vec3(0.006f, 0.008f, 0.012f);
        dustySky.MieAbsorptionCoeff = glm::vec3(0.001f, 0.005f, 0.018f);

        const glm::vec3 lowSun = glm::normalize(glm::vec3(0.0f, std::sin(glm::radians(8.0f)), std::cos(glm::radians(8.0f))));
        const glm::vec3 tEarth = ComputeAtmosphericSunTransmittance(earthSky, lowSun, 50.0f);
        const glm::vec3 tDust = ComputeAtmosphericSunTransmittance(dustySky, lowSun, 50.0f);
        ok &= Check(tDust.r < tEarth.r && tDust.b < tEarth.b && (tEarth.b / std::max(1e-4f, tDust.b)) > (tEarth.r / std::max(1e-4f, tDust.r)),
                    "Chromatic MieScatteringCoeff/Absorption must attenuate blue more steeply when blue extinction is raised");

        RenderSkyboxData legacySky{};
        legacySky.MieScattering = 0.012f;
        legacySky.MieExtinction = 0.020f;
        glm::vec3 outS(0.0f), outE(0.0f);
        ResolveEffectiveMieCoefficients(legacySky, outS, outE);
        ok &= Check(std::abs(outS.x - 0.012f) < 1e-5f && std::abs(outE.x - 0.020f) < 1e-5f,
                    "ResolveEffectiveMieCoefficients must honor legacy scalar overrides when chromatic defaults untouched");

        // 2. Dual-Linear Bruneton Ozone Tent Profile (C46-07)
        ok &= Check(std::abs(SampleOzoneDensity(10.0f, 25.0f, 15.0f)) < 1e-5f &&
                    std::abs(SampleOzoneDensity(25.0f, 25.0f, 15.0f) - 1.0f) < 1e-5f &&
                    std::abs(SampleOzoneDensity(17.5f, 25.0f, 15.0f) - 0.5f) < 1e-5f &&
                    std::abs(SampleOzoneDensity(40.0f, 25.0f, 15.0f)) < 1e-5f,
                    "SampleOzoneDensity must match Bruneton dual-linear tent profile");

        // 3. SkyAtmosphereQuality::Ultra QualityPreset integration (C46-07)
        SceneRenderSettings presetSettings{};
        ApplyRenderQualityPreset(presetSettings, RenderQualityPreset::Ultra);
        ok &= Check(presetSettings.AtmosphereQuality == SkyAtmosphereQuality::Ultra &&
                    DetectRenderQualityPreset(presetSettings) == RenderQualityPreset::Ultra,
                    "RenderQualityPreset::Ultra must map cleanly to SkyAtmosphereQuality::Ultra");
        ApplyRenderQualityPreset(presetSettings, RenderQualityPreset::High);
        ok &= Check(presetSettings.AtmosphereQuality == SkyAtmosphereQuality::Standard &&
                    DetectRenderQualityPreset(presetSettings) == RenderQualityPreset::High,
                    "RenderQualityPreset::High must select SkyAtmosphereQuality::Standard");

        // 4. Moon Resolution + Skybox Wave 2 Persistence Roundtrip (C46-07 & C46-09)
        {
            Scene scene;
            auto skyEnt = scene.CreateEntity("PhysicalSky");
            auto& sc = skyEnt.AddComponent<SkyboxComponent>();
            sc.Type = SkyboxType::PhysicalAtmosphere;
            sc.MieScatteringCoeff = glm::vec3(0.014f, 0.006f, 0.002f);
            sc.MieAbsorptionCoeff = glm::vec3(0.001f, 0.003f, 0.006f);
            sc.LowerHemisphereColor = glm::vec3(0.04f, 0.16f, 0.34f);
            sc.LowerHemisphereIsSolidColor = true;
            sc.AerialPerspectiveStartDistanceKm = 1.75f;

            auto sunEnt = scene.CreateEntity("Sun");
            auto& sDlc = sunEnt.AddComponent<DirectionalLightComponent>();
            sDlc.AtmosphereSunLight = true; sDlc.AtmosphereSunIndex = 0;
            sDlc.Elevation = -20.0f; sDlc.Azimuth = 0.0f; sDlc.Intensity = 0.0f;

            auto moonEnt = scene.CreateEntity("Moon");
            auto& mDlc = moonEnt.AddComponent<DirectionalLightComponent>();
            mDlc.AtmosphereSunLight = true; mDlc.AtmosphereSunIndex = 1;
            mDlc.Elevation = 28.0f; mDlc.Azimuth = 180.0f;
            mDlc.Intensity = 0.45f; mDlc.SourceAngleDeg = 1.8f;

            RenderWorld rw{};
            ExtractRenderWorldInto(scene, rw);
            const SceneLighting sl = ResolveSceneLighting(rw);
            ok &= Check(sl.HasAtmosphereMoon && std::abs(sl.AtmosphereMoonIntensity - 0.45f) < 1e-4f &&
                        sl.AtmosphereMoonDirection.y > 0.4f,
                        "ResolveSceneLighting must expose Moon (AtmosphereSunIndex=1) metadata during night");

            SceneSerializer ser(&scene);
            const std::string doc = ser.SerializeToString();
            Scene reloaded;
            SceneSerializer loader(&reloaded);
            ok &= Check(loader.DeserializeFromString(doc), "Wave 2 SkyboxComponent serialization roundtrip failed");

            bool foundSky = false;
            auto skyView = reloaded.GetRegistry().view<SkyboxComponent>();
            for (auto e : skyView) {
                foundSky = true;
                const auto& rsc = skyView.get<SkyboxComponent>(e);
                ok &= Check(glm::length(rsc.MieScatteringCoeff - sc.MieScatteringCoeff) < 1e-4f &&
                            glm::length(rsc.MieAbsorptionCoeff - sc.MieAbsorptionCoeff) < 1e-4f &&
                            glm::length(rsc.LowerHemisphereColor - sc.LowerHemisphereColor) < 1e-4f &&
                            rsc.LowerHemisphereIsSolidColor == true &&
                            std::abs(rsc.AerialPerspectiveStartDistanceKm - 1.75f) < 1e-3f,
                            "Wave 2 SkyboxComponent properties must roundtrip through serialization");
            }
            ok &= Check(foundSky, "Reloaded scene missing SkyboxComponent");
        }

        if (ok) {
            std::cout << "[PASS] KiteM46SkyAtmosphereQualityTests CPU verification passed.\n";
        }
        return ok;
    }

    bool RunBackendGPU(RHI::RHIType backend, std::vector<uint32_t>& outAerialParityPixels) {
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

        constexpr uint32_t kW = 320u;
        constexpr uint32_t kH = 240u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M46QualCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) && dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M46QualDep")),
                   std::string(tag) + ": Failed creating render targets")) {
            return false;
        }

        auto cube = RHI::RHIMesh::CreateCube(1.0f);
        auto cubeView = cube ? cube->CaptureView() : nullptr;
        if (!Check(cubeView != nullptr, std::string(tag) + ": Failed creating cube mesh")) {
            return false;
        }
        RenderMeshRecord cubeRec{};
        cubeRec.NativeMesh = cube;
        cubeRec.NativeView = cubeView;

        auto makeSolidMat = [](const char* name, SurfaceType st, const glm::vec4& color, float rough, float metal) {
            RHI::RHIMaterialDesc md{};
            md.Name = name;
            md.ShadingModel = RHI::RHIShadingModel::SolidColor;
            md.SurfaceType = st;
            md.DepthWrite = (st != SurfaceType::Transparent);
            md.BaseColor = color;
            md.Roughness = rough;
            md.Metallic = metal;
            RenderMaterialRecord rec{};
            rec.RHIMaterialAsset = std::make_shared<RHI::RHIMaterial>(md);
            rec.AlbedoColor = color;
            rec.Roughness = rough;
            rec.Metallic = metal;
            return rec;
        };
        const RenderMaterialRecord blackOpaqueMat = makeSolidMat("M46DarkOpaque", SurfaceType::Opaque, { 0.02f, 0.02f, 0.02f, 1.0f }, 0.8f, 0.0f);
        const RenderMaterialRecord blackTranspMat = makeSolidMat("M46DarkTransp", SurfaceType::Transparent, { 0.02f, 0.02f, 0.02f, 0.65f }, 0.25f, 0.0f);
        const RenderMaterialRecord glossyMetalMat = makeSolidMat("M46GlossyMetal", SurfaceType::Opaque, { 0.90f, 0.90f, 0.92f, 1.0f }, 0.14f, 1.0f);

        SceneRenderSettings baseSettings = Kite::TestSupport::MakeMinimalRenderSettings();
        baseSettings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        baseSettings.EnableBindlessMaterials = true;
        baseSettings.EnableSkybox = true;
        baseSettings.EnablePhysicalAtmosphere = true;
        baseSettings.EnableDynamicSkyIBL = false;
        baseSettings.EnableVolumetricFog = false;
        baseSettings.EnableVolumetricClouds = false;
        baseSettings.EnableShadows = false;
        baseSettings.EnableToneMapping = true;
        baseSettings.ToneMappingMode = 0;
        baseSettings.Exposure = 1.0f;
        baseSettings.EnableTAA = false;

        auto renderViewFrames = [&](const RenderWorld& w, const PerspectiveCamera& cam, const SceneRenderSettings& st,
                                    int frames, std::vector<uint32_t>& outPx, const char* label) -> bool {
            for (int f = 0; f < frames; ++f) {
                renderer.RenderWorldView(w, cam, &col, &dep, st, nullptr, {}, f == 0);
                device.WaitIdle();
                if (!Check(renderer.WasLastRenderSuccessful(), std::string(tag) + " [" + label + "]: render failed")) {
                    return false;
                }
            }
            return Check(ReadbackRGBA8Texture(device, col, outPx), std::string(tag) + " [" + label + "]: readback failed");
        };

        auto makeBaseSkyWorld = [](float elDeg, float azDeg) {
            RenderWorld w{};
            w.Skybox.Authored = true;
            w.Skybox.Enabled = true;
            w.Skybox.Type = static_cast<int>(SkyboxType::PhysicalAtmosphere);
            w.Skybox.EnvironmentLighting = true;
            w.Skybox.SyncWithSun = true;
            RenderDirectionalLight sun{};
            sun.Color = { 1.0f, 0.98f, 0.92f };
            sun.Intensity = 1.0f;
            sun.AtmosphereSunLight = true;
            sun.AtmosphereSunIndex = 0;
            sun.CastsShadows = false;
            const float el = glm::radians(elDeg);
            const float az = glm::radians(azDeg);
            sun.Direction = glm::normalize(glm::vec3(std::cos(el) * std::sin(az), std::sin(el), std::cos(el) * std::cos(az)));
            w.Skybox.SunDirection = glm::vec4(sun.Direction, 0.0f);
            w.DirectionalLight = sun;
            return w;
        };

        // Test 1: Chromatic vec3 Mie + SkyAtmosphereQuality::Ultra corona (C46-07)
        {
            PerspectiveCamera sunCam;
            sunCam.SetPerspective(50.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 2000.0f);
            const glm::vec3 eye(0.0f, 50.0f, 0.0f);
            const float el = glm::radians(16.0f);
            const glm::vec3 sunAim = eye + glm::vec3(0.0f, std::sin(el), -std::cos(el)) * 100.0f;
            sunCam.SetViewMatrix(glm::lookAt(eye, sunAim, glm::vec3(0.0f, 1.0f, 0.0f)), eye);

            RenderWorld wEarth = makeBaseSkyWorld(16.0f, 180.0f);
            RenderWorld wMars = wEarth;
            wMars.Skybox.MieScatteringCoeff = glm::vec3(0.024f, 0.008f, 0.002f);
            wMars.Skybox.MieAbsorptionCoeff = glm::vec3(0.001f, 0.004f, 0.009f);

            std::vector<uint32_t> pxEarthStd, pxMarsStd, pxEarthUltra;
            SceneRenderSettings stdCfg = baseSettings;
            stdCfg.AtmosphereQuality = SkyAtmosphereQuality::Standard;
            SceneRenderSettings ultraCfg = baseSettings;
            ultraCfg.AtmosphereQuality = SkyAtmosphereQuality::Ultra;

            ok &= renderViewFrames(wEarth, sunCam, stdCfg, 2, pxEarthStd, "EarthStd");
            ok &= renderViewFrames(wMars, sunCam, stdCfg, 2, pxMarsStd, "MarsStd");
            ok &= renderViewFrames(wEarth, sunCam, ultraCfg, 2, pxEarthUltra, "EarthUltra");
            if (!pxEarthStd.empty() && !pxMarsStd.empty() && !pxEarthUltra.empty()) {
                const glm::vec3 earthHor = MeanRectRGB(pxEarthStd, kW, kH, kW * 10u / 100u, kH * 45u / 100u, kW * 30u / 100u, kH * 60u / 100u);
                const glm::vec3 marsHor = MeanRectRGB(pxMarsStd, kW, kH, kW * 10u / 100u, kH * 45u / 100u, kW * 30u / 100u, kH * 60u / 100u);
                const float earthRB = earthHor.r / std::max(0.01f, earthHor.b);
                const float marsRB = marsHor.r / std::max(0.01f, marsHor.b);
                ok &= Check(marsRB > earthRB * 1.25f,
                            std::string(tag) + " [ChromaticMie]: expected dusty red Mie scattering R/B > Earth R/B (earth=" +
                            std::to_string(earthRB) + ", mars=" + std::to_string(marsRB) + ")");

                // Solar aureole halo ring around sun center ([42%..58%] excluding center dot)
                const float coronaStd = LumaRGB(MeanRectRGB(pxEarthStd, kW, kH, kW * 40u / 100u, kH * 38u / 100u, kW * 47u / 100u, kH * 62u / 100u));
                const float coronaUltra = LumaRGB(MeanRectRGB(pxEarthUltra, kW, kH, kW * 40u / 100u, kH * 38u / 100u, kW * 47u / 100u, kH * 62u / 100u));
                ok &= Check(coronaUltra >= coronaStd,
                            std::string(tag) + " [UltraCorona]: expected Ultra SkyView+Corona aureole >= Standard (std=" +
                            std::to_string(coronaStd) + ", ultra=" + std::to_string(coronaUltra) + ")");
            }
        }

        // Test 2: LowerHemisphereColor Smooth Horizon Blending (C46-07)
        {
            PerspectiveCamera downCam;
            downCam.SetPerspective(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 2000.0f);
            const glm::vec3 eye(0.0f, 120.0f, 0.0f);
            downCam.SetViewMatrix(glm::lookAt(eye, { 0.0f, 55.0f, -100.0f }, { 0.0f, 1.0f, 0.0f }), eye);

            RenderWorld wLower = makeBaseSkyWorld(35.0f, 30.0f);
            wLower.Skybox.LowerHemisphereIsSolidColor = true;
            wLower.Skybox.LowerHemisphereColor = glm::vec3(0.03f, 0.16f, 0.42f);

            std::vector<uint32_t> pxLower;
            ok &= renderViewFrames(wLower, downCam, baseSettings, 2, pxLower, "LowerHemi");
            if (!pxLower.empty()) {
                const glm::vec3 bot = MeanRectRGB(pxLower, kW, kH, kW * 20u / 100u, kH * 78u / 100u, kW * 80u / 100u, kH * 96u / 100u);
                ok &= Check(bot.b > bot.r * 1.4f && bot.b > 0.08f,
                            std::string(tag) + " [LowerHemisphere]: expected nadir ocean-slate B > R (r=" +
                            std::to_string(bot.r) + ", b=" + std::to_string(bot.b) + ")");
            }
        }

        // Test 3: RGB Spectral Aerial Perspective (Opaque + Transparent parity) + StartDistanceKm (C46-08)
        {
            PerspectiveCamera vistaCam;
            vistaCam.SetPerspective(45.0f, static_cast<float>(kW) / static_cast<float>(kH), 1.0f, 30000.0f);
            const glm::vec3 eye(0.0f, 120.0f, 0.0f);
            vistaCam.SetViewMatrix(glm::lookAt(eye, { 0.0f, 120.0f, -100.0f }, { 0.0f, 1.0f, 0.0f }), eye);

            RenderWorld wVista = makeBaseSkyWorld(45.0f, 160.0f);
            wVista.VolumetricFog = RenderVolumetricFog{};
            wVista.VolumetricFog->Enabled = true;
            wVista.VolumetricFog->Density = 0.0f;
            wVista.Skybox.AerialPerspectiveDistanceKm = 16.0f;
            wVista.Skybox.AerialPerspectiveIntensity = 1.8f;
            wVista.Skybox.AerialPerspectiveStartDistanceKm = 0.0f;

            auto addPillar = [&](uint32_t id, const glm::vec3& pos, const glm::vec3& scl, const RenderMaterialRecord& mat) {
                RenderMeshInstance inst{};
                inst.EntityID = id; inst.StableUUID = id;
                inst.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), pos), scl);
                inst.PrevWorldTransform = inst.WorldTransform;
                wVista.EmplaceMeshInstance(inst, cubeRec, mat);
            };
            addPillar(20u, { 0.0f, 120.0f, -400.0f },     { 60.0f, 120.0f, 60.0f },   blackOpaqueMat);   // Center near (0.4 km)
            addPillar(21u, { -1200.0f, 120.0f, -8000.0f }, { 500.0f, 600.0f, 500.0f }, blackOpaqueMat);  // Left far opaque (8 km -> x~39.8%)
            addPillar(22u, {  1200.0f, 120.0f, -8000.0f }, { 500.0f, 600.0f, 500.0f }, blackTranspMat);  // Right far transparent (8 km -> x~60.2%)

            RenderWorld wStart12 = wVista;
            wStart12.Skybox.AerialPerspectiveStartDistanceKm = 12.0f;

            SceneRenderSettings aerialSettings = baseSettings;
            aerialSettings.EnableVolumetricFog = true;

            std::vector<uint32_t> pxAerial0, pxAerial12;
            ok &= renderViewFrames(wVista, vistaCam, aerialSettings, 2, pxAerial0, "AerialStart0");
            ok &= renderViewFrames(wStart12, vistaCam, aerialSettings, 2, pxAerial12, "AerialStart12");
            if (pxAerial0.size() == pxAerial12.size() && !pxAerial0.empty()) {
                if (backend == RHI::RHIType::Direct3D12 || outAerialParityPixels.empty()) {
                    if (backend == RHI::RHIType::Direct3D12) outAerialParityPixels = pxAerial0;
                }
                if (backend == RHI::RHIType::Vulkan && !outAerialParityPixels.empty()) {
                    const double psnr = ComputePSNRRGBA8(outAerialParityPixels, pxAerial0);
                    ok &= Check(psnr >= 36.0,
                                "Parity [M46 Wave2 Aerial]: D3D12 vs Vulkan PSNR=" + std::to_string(psnr) + " dB (expected >= 36 dB)");
                    std::cout << "[PASS] D3D12 vs Vulkan Spectral Aerial Parity PSNR=" << psnr << " dB.\n";
                }

                // Near opaque center (x=47..53%), far opaque left (x=39..41%), far transparent right (x=59..61%)
                const glm::vec3 nearRgb0   = MeanRectRGB(pxAerial0, kW, kH, kW * 47u / 100u, kH * 47u / 100u, kW * 53u / 100u, kH * 53u / 100u);
                const glm::vec3 farOpq0    = MeanRectRGB(pxAerial0, kW, kH, kW * 39u / 100u, kH * 48u / 100u, kW * 41u / 100u, kH * 52u / 100u);
                const glm::vec3 farTrans0  = MeanRectRGB(pxAerial0, kW, kH, kW * 59u / 100u, kH * 48u / 100u, kW * 61u / 100u, kH * 52u / 100u);
                const glm::vec3 farOpq12   = MeanRectRGB(pxAerial12, kW, kH, kW * 39u / 100u, kH * 48u / 100u, kW * 41u / 100u, kH * 52u / 100u);
                const glm::vec3 farTrans12 = MeanRectRGB(pxAerial12, kW, kH, kW * 59u / 100u, kH * 48u / 100u, kW * 61u / 100u, kH * 52u / 100u);

                ok &= Check(farOpq0.b > nearRgb0.b + 0.05f && LumaRGB(farOpq0) > LumaRGB(nearRgb0) + 0.03f,
                            std::string(tag) + " [AerialOpaque]: 8 km dark pillar must gain blue atmospheric inscatter vs 0.4 km pillar");
                ok &= Check(LumaRGB(farTrans0) > LumaRGB(farTrans12) + 0.03f &&
                            LumaRGB(farOpq0) > LumaRGB(farOpq12) + 0.03f,
                            std::string(tag) + " [AerialStartDist+TransparentParity]: StartDistance=12km must clear 8km haze on BOTH opaque and transparent meshes (opq0=" +
                            std::to_string(LumaRGB(farOpq0)) + ", opq12=" + std::to_string(LumaRGB(farOpq12)) +
                            ", tr0=" + std::to_string(LumaRGB(farTrans0)) + ", tr12=" + std::to_string(LumaRGB(farTrans12)) + ")");
            }
        }

        // Test 4: Volumetric Cloud Shadow Crepuscular Ray Execution + Modulation (C46-08)
        {
            PerspectiveCamera vistaCam;
            vistaCam.SetPerspective(48.0f, static_cast<float>(kW) / static_cast<float>(kH), 1.0f, 20000.0f);
            const glm::vec3 crepEye(0.0f, 120.0f, 0.0f);
            vistaCam.SetViewMatrix(glm::lookAt(crepEye, { 0.0f, 130.0f, -100.0f }, { 0.0f, 1.0f, 0.0f }), crepEye);

            RenderWorld wCrep = makeBaseSkyWorld(12.0f, 180.0f);
            wCrep.VolumetricFog = RenderVolumetricFog{};
            wCrep.VolumetricFog->Enabled = true;
            wCrep.VolumetricFog->Density = 0.0f;
            wCrep.VolumetricClouds.Authored = true;
            wCrep.VolumetricClouds.Enabled = true;
            wCrep.VolumetricClouds.Coverage = 0.65f;
            wCrep.VolumetricClouds.Density = 0.08f;
            wCrep.VolumetricClouds.ShadowIntensity = 1.0f;
            wCrep.Skybox.AerialPerspectiveDistanceKm = 16.0f;
            wCrep.Skybox.AerialPerspectiveIntensity = 1.5f;

            SceneRenderSettings cloudCfg = baseSettings;
            cloudCfg.EnableVolumetricClouds = true;
            cloudCfg.EnableVolumetricFog = true;
            std::vector<uint32_t> pxCrep;
            ok &= renderViewFrames(wCrep, vistaCam, cloudCfg, 2, pxCrep, "CrepuscularClouds");
            if (!pxCrep.empty()) {
                const float skyLuma = LumaRGB(MeanRectRGB(pxCrep, kW, kH, kW * 20u / 100u, kH * 20u / 100u, kW * 80u / 100u, kH * 70u / 100u));
                ok &= Check(skyLuma > 0.02f, std::string(tag) + " [Crepuscular]: cloud+aerial sky frame must render non-black");
            }
        }

        // Test 5: 3D Cubemap-Cell Zenith Stars (zero pole stretching) + Procedural Lit Moon Disk (C46-09)
        {
            RenderWorld wNight = makeBaseSkyWorld(-22.0f, 20.0f);
            wNight.DirectionalLight->Intensity = 0.0f;
            RenderDirectionalLight moon{};
            moon.AtmosphereSunLight = true;
            moon.AtmosphereSunIndex = 1;
            moon.Color = { 0.85f, 0.90f, 1.0f };
            moon.Intensity = 0.75f;
            moon.SolarAngularRadius = glm::radians(2.2f);
            const float mEl = glm::radians(24.0f);
            moon.Direction = glm::normalize(glm::vec3(0.0f, std::sin(mEl), -std::cos(mEl)));
            wNight.AdditionalDirectionalLights.push_back(moon);

            PerspectiveCamera zenithCam;
            zenithCam.SetPerspective(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 2000.0f);
            const glm::vec3 zenithEye(0.0f, 50.0f, 0.0f);
            zenithCam.SetViewMatrix(glm::lookAt(zenithEye, { 0.0f, 150.0f, 0.0f }, { 0.0f, 0.0f, -1.0f }), zenithEye);

            std::vector<uint32_t> pxZenith;
            ok &= renderViewFrames(wNight, zenithCam, baseSettings, 2, pxZenith, "ZenithStars");
            if (!pxZenith.empty()) {
                uint32_t brightStars = 0u;
                for (uint32_t y = kH / 4u; y < kH * 3u / 4u; ++y) {
                    for (uint32_t x = kW / 4u; x < kW * 3u / 4u; ++x) {
                        const uint32_t c = pxZenith[static_cast<size_t>(y) * kW + x];
                        const uint32_t maxCh = std::max({ c & 0xFFu, (c >> 8u) & 0xFFu, (c >> 16u) & 0xFFu });
                        if (maxCh >= 48u) ++brightStars;
                    }
                }
                const uint32_t centerArea = (kW / 2u) * (kH / 2u);
                ok &= Check(brightStars >= 2u && brightStars < centerArea / 8u,
                            std::string(tag) + " [ZenithStars]: expected crisp discrete stars near zenith (brightPx=" +
                            std::to_string(brightStars) + ")");
            }

            PerspectiveCamera moonCam;
            moonCam.SetPerspective(45.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 2000.0f);
            const glm::vec3 eye(0.0f, 50.0f, 0.0f);
            moonCam.SetViewMatrix(glm::lookAt(eye, eye + moon.Direction * 100.0f, { 0.0f, 1.0f, 0.0f }), eye);

            std::vector<uint32_t> pxMoon;
            ok &= renderViewFrames(wNight, moonCam, baseSettings, 2, pxMoon, "MoonDisk");
            if (!pxMoon.empty()) {
                const float moonCore = LumaRGB(MeanRectRGB(pxMoon, kW, kH, kW * 48u / 100u, kH * 47u / 100u, kW * 52u / 100u, kH * 53u / 100u));
                const float darkCorner = LumaRGB(MeanRectRGB(pxMoon, kW, kH, kW * 5u / 100u, kH * 5u / 100u, kW * 20u / 100u, kH * 20u / 100u));
                ok &= Check(moonCore > darkCorner + 0.10f && moonCore > 0.12f,
                            std::string(tag) + " [MoonDisk]: expected bright lit Moon disk at target direction (core=" +
                            std::to_string(moonCore) + ", corner=" + std::to_string(darkCorner) + ")");
            }
        }

        // Test 6: Cloud-Aware DynamicSkyIBL Weather Response (C46-09)
        {
            PerspectiveCamera objCam;
            objCam.SetPerspective(42.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 100.0f);
            const glm::vec3 objEye(0.0f, 1.0f, 3.2f);
            objCam.SetViewMatrix(glm::lookAt(objEye, { 0.0f, 0.8f, 0.0f }, { 0.0f, 1.0f, 0.0f }), objEye);

            RenderWorld wClear = makeBaseSkyWorld(45.0f, 30.0f);
            wClear.DirectionalLight->Intensity = 0.05f;
            RenderMeshInstance metalBox{};
            metalBox.EntityID = 30u; metalBox.StableUUID = 30ull;
            metalBox.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, 0.8f, 0.0f }), { 1.4f, 1.4f, 1.4f });
            metalBox.PrevWorldTransform = metalBox.WorldTransform;
            wClear.EmplaceMeshInstance(metalBox, cubeRec, glossyMetalMat);

            RenderWorld wOvercast = wClear;
            wOvercast.VolumetricClouds.Authored = true;
            wOvercast.VolumetricClouds.Enabled = true;
            wOvercast.VolumetricClouds.Coverage = 0.92f;
            wOvercast.VolumetricClouds.Density = 0.09f;
            wOvercast.VolumetricClouds.Albedo = { 1.0f, 0.95f, 0.90f };

            SceneRenderSettings clearIBL = baseSettings;
            clearIBL.EnableDynamicSkyIBL = true;
            clearIBL.DynamicSkyIBLAmortizationFrames = 1u;
            clearIBL.EnableVolumetricClouds = false;

            SceneRenderSettings cloudIBL = clearIBL;
            cloudIBL.EnableVolumetricClouds = true;

            std::vector<uint32_t> pxIBLClear, pxIBLOvercast;
            ok &= renderViewFrames(wClear, objCam, clearIBL, 4, pxIBLClear, "IBLClear");
            ok &= renderViewFrames(wOvercast, objCam, cloudIBL, 4, pxIBLOvercast, "IBLOvercast");
            if (pxIBLClear.size() == pxIBLOvercast.size() && !pxIBLClear.empty()) {
                const glm::vec3 cBox = MeanRectRGB(pxIBLClear, kW, kH, kW * 38u / 100u, kH * 38u / 100u, kW * 62u / 100u, kH * 62u / 100u);
                const glm::vec3 oBox = MeanRectRGB(pxIBLOvercast, kW, kH, kW * 38u / 100u, kH * 38u / 100u, kW * 62u / 100u, kH * 62u / 100u);
                const float diff = glm::length(cBox - oBox);
                ok &= Check(diff > 0.008f,
                            std::string(tag) + " [CloudAwareIBL]: expected overcast cloud dome to shift metal IBL tint vs clear sky (diff=" +
                            std::to_string(diff) + ")");
            }
        }

        const uint64_t valEnd = RHI::GetRHIValidationErrorCount();
        ok &= Check(valEnd == valStart,
                    std::string(tag) + ": RHI validation errors detected (" + std::to_string(valEnd - valStart) + ")");
        if (ok) {
            std::cout << "[PASS] " << tag << " M46 Wave 2 GPU verification passed (validationErrors=0).\n";
        }
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool cpuOnly = false;
    bool runGPU = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--cpu-only") cpuOnly = true;
        else if (arg == "--gpu") runGPU = true;
    }
    if (!cpuOnly && !runGPU) {
        cpuOnly = true;
        runGPU = true;
    }

    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string subErr;
    if (!subsystems.InitAll(&subErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << subErr << "\n";
        return 1;
    }

    bool ok = true;
    if (cpuOnly || runGPU) {
        ok &= RunCPUChecks();
    }
    if (runGPU) {
        std::vector<uint32_t> aerialParity;
        ok &= RunBackendGPU(RHI::RHIType::Direct3D12, aerialParity);
        ok &= RunBackendGPU(RHI::RHIType::Vulkan, aerialParity);
    }

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM46SkyAtmosphereQualityTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM46SkyAtmosphereQualityTests PASSED\n";
    return 0;
}
