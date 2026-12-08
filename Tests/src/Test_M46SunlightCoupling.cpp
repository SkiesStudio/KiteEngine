#include <Kite/AtmosphereMath.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/LightingService.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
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
#include <glm/gtc/quaternion.hpp>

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
        rbDesc.DebugName = "M46SunReadback";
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

    bool RunCPUChecks() {
        bool ok = true;

        // 1. Kelvin Blackbody Chromaticity (C46-04)
        const glm::vec3 warm = KelvinToLinearRGB(2000.0f);
        const glm::vec3 noon = KelvinToLinearRGB(6500.0f);
        const glm::vec3 cool = KelvinToLinearRGB(12000.0f);
        ok &= Check(warm.r > warm.g && warm.g > warm.b * 3.0f,
                    "Kelvin 2000K must be warm orange (r > g >> b)");
        ok &= Check(std::max({ noon.r, noon.g, noon.b }) / std::max(0.01f, std::min({ noon.r, noon.g, noon.b })) < 1.15f,
                    "Kelvin 6500K must be near neutral daylight white");
        ok &= Check(cool.b > cool.g && cool.g > cool.r,
                    "Kelvin 12000K must be cool blue-white (b > g > r)");

        RenderDirectionalLight tempTest{};
        tempTest.Color = { 1.0f, 1.0f, 1.0f };
        tempTest.UseTemperature = false;
        tempTest.TemperatureK = 2200.0f;
        const glm::vec3 withoutTemp = ResolveEffectiveDirectionalColor(tempTest);
        tempTest.UseTemperature = true;
        const glm::vec3 withTemp = ResolveEffectiveDirectionalColor(tempTest);
        ok &= Check(std::abs(withoutTemp.b - 1.0f) < 1e-4f && withTemp.b < 0.15f,
                    "ResolveEffectiveDirectionalColor must only modulate by Kelvin when UseTemperature=true");

        // 2. TransmittanceLUT optical attenuation + No Double-Transmittance on Sky (C46-04)
        LightingService ls;
        RenderWorld wNoon{};
        wNoon.Skybox.Authored = true;
        wNoon.Skybox.Enabled = true;
        wNoon.Skybox.Type = static_cast<int>(SkyboxType::PhysicalAtmosphere);
        wNoon.DirectionalLight = RenderDirectionalLight{};
        wNoon.DirectionalLight->Color = { 1.0f, 0.98f, 0.92f };
        wNoon.DirectionalLight->Intensity = 1.0f;
        wNoon.DirectionalLight->AtmosphereSunLight = true;
        wNoon.DirectionalLight->AtmosphereSunIndex = 0;
        wNoon.DirectionalLight->Direction = glm::normalize(glm::vec3(0.0f, std::sin(glm::radians(50.0f)), std::cos(glm::radians(50.0f))));

        RenderWorld wGold = wNoon;
        wGold.DirectionalLight->Direction = glm::normalize(glm::vec3(0.0f, std::sin(glm::radians(4.0f)), std::cos(glm::radians(4.0f))));

        RenderWorld wUnatt = wGold;
        wUnatt.DirectionalLight->AtmosphereSunLight = false;

        SceneRenderSettings s{};
        s.EnablePhysicalAtmosphere = true;
        const auto fNoon = ls.BuildFrame(wNoon, s, {}, nullptr, 50.0f);
        const auto fGold = ls.BuildFrame(wGold, s, {}, nullptr, 50.0f);
        const auto fUnatt = ls.BuildFrame(wUnatt, s, {}, nullptr, 50.0f);

        const float noonRB = fNoon.Sun.Color.r / std::max(1e-4f, fNoon.Sun.Color.b);
        const float goldRB = fGold.Sun.Color.r / std::max(1e-4f, fGold.Sun.Color.b);
        auto effectiveLux = [](const LightingFrame& f) {
            return (0.2126f * f.Sun.Color.r + 0.7152f * f.Sun.Color.g + 0.0722f * f.Sun.Color.b) * f.Sun.Illuminance;
        };
        ok &= Check(goldRB > noonRB * 2.5f,
                    "Golden Hour (4 deg) sunlight must shift strongly warm vs Noon (50 deg)");
        ok &= Check(effectiveLux(fGold) < effectiveLux(fNoon) * 0.65f,
                    "Golden Hour sunlight illuminance must attenuate cleanly vs Noon");
        ok &= Check(fGold.Scene.AtmosphereSkySunColor.b > 0.85f &&
                    std::abs(fGold.Scene.AtmosphereSkySunColor.b - fNoon.Scene.AtmosphereSkySunColor.b) < 1e-4f,
                    "AtmosphereSkySunColor must stay extra-atmospheric so SkyViewLUT avoids double-transmittance");
        ok &= Check(fUnatt.Sun.Illuminance >= 95000.0f &&
                    effectiveLux(fUnatt) > effectiveLux(fNoon) &&
                    fUnatt.Sun.Color.b > 0.90f,
                    "AtmosphereSunLight=false must bypass TransmittanceLUT attenuation");

        // 3. SunDirectionMode determinism & Moon Takeover (C46-04 & C46-06)
        {
            Scene scene;
            auto sunEnt = scene.CreateEntity("SunLight");
            auto& sunDlc = sunEnt.AddComponent<DirectionalLightComponent>();
            sunDlc.DirectionMode = SunDirectionMode::AzimuthElevation;
            sunDlc.Azimuth = 35.0f;
            sunDlc.Elevation = 25.0f;
            sunDlc.AtmosphereSunLight = true;
            sunDlc.AtmosphereSunIndex = 0;
            // Deliberately apply a conflicting Transform rotation — must NOT alter AzimuthElevation!
            sunEnt.GetComponent<TransformComponent>().Rotation = glm::quat(glm::radians(glm::vec3(-40.0f, 120.0f, 15.0f)));
            sunEnt.RecomputeWorldTransform();

            RenderWorld extW{};
            ExtractRenderWorldInto(scene, extW);
            const glm::vec3 expectedAzEl = sunDlc.GetDirection();
            ok &= Check(extW.DirectionalLight.has_value() &&
                        glm::length(extW.DirectionalLight->Direction - expectedAzEl) < 1e-4f,
                        "SunDirectionMode::AzimuthElevation must ignore entity Transform rotation");

            sunDlc.DirectionMode = SunDirectionMode::TransformRotation;
            extW = RenderWorld{};
            ExtractRenderWorldInto(scene, extW);
            const glm::vec3 expectedRot = glm::normalize(glm::mat3(scene.GetWorldTransform(sunEnt)) * glm::vec3(0.0f, 0.0f, 1.0f));
            ok &= Check(extW.DirectionalLight.has_value() &&
                        glm::length(extW.DirectionalLight->Direction - expectedRot) < 1e-4f &&
                        glm::length(expectedRot - expectedAzEl) > 0.25f,
                        "SunDirectionMode::TransformRotation must track entity +Z axis cleanly");

            // Now drop Sun 0 to -12 deg below horizon and add Moon (Index 1) at +40 deg
            sunDlc.DirectionMode = SunDirectionMode::AzimuthElevation;
            sunDlc.Elevation = -12.0f;
            auto moonEnt = scene.CreateEntity("MoonLight");
            auto& moonDlc = moonEnt.AddComponent<DirectionalLightComponent>();
            moonDlc.AtmosphereSunLight = true;
            moonDlc.AtmosphereSunIndex = 1;
            moonDlc.DirectionMode = SunDirectionMode::AzimuthElevation;
            moonDlc.Azimuth = 210.0f;
            moonDlc.Elevation = 40.0f;
            moonDlc.Color = { 0.55f, 0.72f, 1.0f };
            moonDlc.Intensity = 0.05f;
            auto skyEnt = scene.CreateEntity("Sky");
            auto& sky = skyEnt.AddComponent<SkyboxComponent>();
            sky.Type = SkyboxType::PhysicalAtmosphere;
            sky.SyncWithSun = true;

            RenderWorld nightW{};
            ExtractRenderWorldInto(scene, nightW);
            ok &= Check(nightW.DirectionalLight.has_value() &&
                        nightW.DirectionalLight->AtmosphereSunIndex == 1 && nightW.DirectionalLight->Direction.y > 0.5f,
                        "Moon (Index 1) must take over DirectionalLight when Sun 0 dips below horizon");
            ok &= Check(nightW.Skybox.SunDirection.y < -0.15f,
                        "Skybox.SunDirection must remain locked to Sun 0 during Moon takeover");

            const auto nightFrame = ls.BuildFrame(nightW, s, {}, nullptr, 50.0f);
            ok &= Check(nightFrame.Scene.HasAtmosphereSkySun && nightFrame.Scene.AtmosphereSkySunDirection.y < -0.15f,
                        "LightingFrame.Scene.AtmosphereSkySunDirection must track Sun 0 during Moon takeover");
            ok &= Check(nightFrame.Sun.Color.b > nightFrame.Sun.Color.r,
                        "Promoted Moon frame.Sun must carry cool Moonlight tint");

            // 4. Scene Serialization Roundtrip for all 6 new DirectionalLightComponent fields
            moonDlc.UseTemperature = true;
            moonDlc.TemperatureK = 4100.0f;
            moonDlc.SourceAngleDeg = 3.25f;
            moonDlc.DirectionMode = SunDirectionMode::TransformRotation;
            SceneSerializer ser(&scene);
            const std::string serialized = ser.SerializeToString();
            ok &= Check(!serialized.empty(), "M46 sun scene serialization failed");

            Scene loaded;
            SceneSerializer loader(&loaded);
            ok &= Check(loader.DeserializeFromString(serialized), "M46 sun scene deserialization failed");

            bool foundMoon = false;
            auto view = loaded.GetRegistry().view<TagComponent, DirectionalLightComponent>();
            for (auto e : view) {
                if (view.get<TagComponent>(e).Tag == "MoonLight") {
                    foundMoon = true;
                    const auto& l = view.get<DirectionalLightComponent>(e);
                    ok &= Check(l.UseTemperature && std::abs(l.TemperatureK - 4100.0f) < 1e-2f,
                                "Serialized UseTemperature/TemperatureK mismatch");
                    ok &= Check(std::abs(l.SourceAngleDeg - 3.25f) < 1e-2f,
                                "Serialized SourceAngleDeg mismatch");
                    ok &= Check(l.AtmosphereSunLight && l.AtmosphereSunIndex == 1,
                                "Serialized AtmosphereSunLight/AtmosphereSunIndex mismatch");
                    ok &= Check(l.DirectionMode == SunDirectionMode::TransformRotation,
                                "Serialized SunDirectionMode mismatch");
                }
            }
            ok &= Check(foundMoon, "Loaded scene missing MoonLight entity");
        }

        if (ok) {
            std::cout << "[PASS] KiteM46SunlightCouplingTests CPU verification passed.\n";
        }
        {
            const std::pair<float, float> kRoundtripAngles[] = {
                { 0.0f, 0.0f },
                { 45.0f, 50.0f },
                { 137.5f, 18.25f },
                { 225.0f, -28.0f },
                { 315.0f, 72.5f }
            };
            for (const auto& [az, el] : kRoundtripAngles) {
                const glm::quat q = DirectionalLightComponent::RotationFromAzimuthElevation(az, el);
                const glm::vec3 rotPlusZ = glm::normalize(glm::mat3_cast(q) * glm::vec3(0.0f, 0.0f, 1.0f));
                const glm::vec3 expectedDir = DirectionalLightComponent::DirectionFromAzimuthElevation(az, el);
                ok &= Check(glm::length(rotPlusZ - expectedDir) < 1e-4f,
                            "RotationFromAzimuthElevation +Z axis must match DirectionFromAzimuthElevation");

                float recoveredAz = 0.0f;
                float recoveredEl = 0.0f;
                DirectionalLightComponent::DirectionToAzimuthElevation(rotPlusZ, recoveredAz, recoveredEl);
                ok &= Check(std::abs(recoveredAz - az) < 1e-2f && std::abs(recoveredEl - el) < 1e-2f,
                            "DirectionToAzimuthElevation must roundtrip azimuth and elevation cleanly");
            }
            float zenithAz = 123.0f;
            float zenithEl = 0.0f;
            DirectionalLightComponent::DirectionToAzimuthElevation(glm::vec3(0.0f, 1.0f, 0.0f), zenithAz, zenithEl);
            ok &= Check(std::abs(zenithAz - 123.0f) < 1e-3f && zenithEl > 89.9f,
                        "DirectionToAzimuthElevation must preserve azimuth at exact zenith");
        }

        return ok;
    }

    bool RunBackendGPU(RHI::RHIType backend, std::vector<uint32_t>& outGoldPixels) {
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
        constexpr uint32_t kH = 320u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M46SunCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) && dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M46SunDep")),
                   std::string(tag) + ": Failed creating render targets")) {
            return false;
        }

        auto plane = RHI::RHIMesh::CreatePlane(30.0f, 30.0f, 1u, 1u);
        auto planeView = plane ? plane->CaptureView() : nullptr;
        auto cube = RHI::RHIMesh::CreateCube(1.0f);
        auto cubeView = cube ? cube->CaptureView() : nullptr;
        if (!Check(planeView && cubeView, std::string(tag) + ": Failed creating plane/cube meshes")) {
            return false;
        }

        RHI::RHIMaterialDesc floorMatDesc{};
        floorMatDesc.Name = "M46NeutralFloor";
        floorMatDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        floorMatDesc.BaseColor = { 0.72f, 0.72f, 0.72f, 1.0f };
        floorMatDesc.Roughness = 0.75f;
        floorMatDesc.Metallic = 0.0f;
        auto floorMat = std::make_shared<RHI::RHIMaterial>(floorMatDesc);

        RenderMeshRecord planeRec{};
        planeRec.NativeMesh = plane;
        planeRec.NativeView = planeView;
        RenderMeshRecord cubeRec{};
        cubeRec.NativeMesh = cube;
        cubeRec.NativeView = cubeView;
        RenderMaterialRecord floorMatRec{};
        floorMatRec.RHIMaterialAsset = floorMat;
        floorMatRec.AlbedoColor = floorMatDesc.BaseColor;
        floorMatRec.Roughness = 0.75f;
        floorMatRec.Metallic = 0.0f;

        SceneRenderSettings s = Kite::TestSupport::MakeMinimalRenderSettings();
        s.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        s.EnableBindlessMaterials = true;
        s.EnableSkybox = true;
        s.EnablePhysicalAtmosphere = true;
        s.EnableDynamicSkyIBL = true;
        s.DynamicSkyIBLAmortizationFrames = 1u;
        s.EnableVolumetricFog = true;
        s.FogDensity = 0.015f;
        s.EnableShadows = true;
        s.EnableVirtualShadowMaps = true;
        s.VSMFilter = VSMFilterMode::PCSS;
        s.EnableToneMapping = true;
        s.ToneMappingMode = 0;
        s.Exposure = 1.0f;
        s.EnableTAA = false;

        PerspectiveCamera cam;
        cam.SetPerspective(48.0f, 1.0f, 0.1f, 500.0f);
        cam.SetViewMatrix(
            glm::lookAt(glm::vec3(0.0f, 3.6f, 6.2f), glm::vec3(0.0f, 0.5f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
            glm::vec3(0.0f, 3.6f, 6.2f));

        auto renderSunCase = [&](float elDeg, float sourceAngleDeg, const glm::vec3& color, float intensity, bool moonNight,
                                 std::vector<uint32_t>& outPx, const char* label) -> bool {
            RenderWorld w{};
            w.Skybox.Authored = true;
            w.Skybox.Enabled = true;
            w.Skybox.Type = static_cast<int>(SkyboxType::PhysicalAtmosphere);
            w.Skybox.EnvironmentLighting = true;
            w.Skybox.SyncWithSun = true;
            w.Skybox.SunDirection = glm::vec4(glm::normalize(glm::vec3(0.25f, std::sin(glm::radians(elDeg)), 0.75f)), 0.0f);

            RenderDirectionalLight dl{};
            dl.Color = color;
            dl.Intensity = intensity;
            dl.AmbientIntensity = 0.05f;
            dl.AtmosphereSunLight = !moonNight;
            dl.AtmosphereSunIndex = moonNight ? 1 : 0;
            dl.SolarAngularRadius = glm::radians(sourceAngleDeg * 0.5f);
            dl.CastsShadows = true;
            dl.ShadowBias = 0.0012f;
            dl.ShadowNormalBias = 0.015f;
            dl.MaxShadowDistance = 80.0f;
            dl.Direction = moonNight
                ? glm::normalize(glm::vec3(0.25f, std::sin(glm::radians(35.0f)), 0.75f))
                : glm::normalize(glm::vec3(0.25f, std::sin(glm::radians(elDeg)), 0.75f));
            if (moonNight) {
                RenderDirectionalLight sun0 = dl;
                sun0.AtmosphereSunLight = true;
                sun0.AtmosphereSunIndex = 0;
                sun0.Direction = glm::normalize(glm::vec3(0.25f, std::sin(glm::radians(-12.0f)), 0.75f));
                sun0.Intensity = 0.0f;
                w.AdditionalDirectionalLights.push_back(sun0);
                w.Skybox.SunDirection = glm::vec4(sun0.Direction, 0.0f);
            }
            w.DirectionalLight = dl;

            RenderMeshInstance floor{};
            floor.EntityID = 10u; floor.StableUUID = 10ull;
            floor.WorldTransform = glm::mat4(1.0f);
            floor.PrevWorldTransform = floor.WorldTransform;
            w.EmplaceMeshInstance(floor, planeRec, floorMatRec);

            // Tall shadow caster on the left casting a clean edge across the floor
            RenderMeshInstance caster{};
            caster.EntityID = 11u; caster.StableUUID = 11ull;
            caster.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { -0.8f, 2.0f, 0.0f }), { 1.4f, 4.0f, 1.2f });
            caster.PrevWorldTransform = caster.WorldTransform;
            w.EmplaceMeshInstance(caster, cubeRec, floorMatRec);

            // Sun-facing vertical matte block on the right so grazing 4 deg sunlight hits near N.L ~ 0.95
            RenderMeshInstance sunWall{};
            sunWall.EntityID = 12u; sunWall.StableUUID = 12ull;
            sunWall.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 1.8f, 1.2f, 1.6f }), { 1.6f, 2.4f, 1.6f });
            sunWall.PrevWorldTransform = sunWall.WorldTransform;
            w.EmplaceMeshInstance(sunWall, cubeRec, floorMatRec);

            for (int f = 0; f < 4; ++f) {
                renderer.RenderWorldView(w, cam, &col, &dep, s, nullptr, {}, f == 0);
                device.WaitIdle();
                if (!Check(renderer.WasLastRenderSuccessful(), std::string(tag) + " [" + label + "]: render failed")) {
                    return false;
                }
            }
            return Check(ReadbackRGBA8Texture(device, col, outPx), std::string(tag) + " [" + label + "]: readback failed");
        };

        std::vector<uint32_t> noonPx, moonPx;
        ok &= renderSunCase(50.0f, 0.53f, { 1.0f, 0.98f, 0.94f }, 1.0f, false, noonPx, "Noon50");
        ok &= renderSunCase(4.0f, 0.53f, { 1.0f, 0.98f, 0.94f }, 1.0f, false, outGoldPixels, "GoldenHour4");

        if (!noonPx.empty() && !outGoldPixels.empty()) {
            // Sample sun-facing matte wall + foreground floor ROI on right side
            const glm::vec3 noonGround = MeanRectRGB(noonPx, kW, kH, kW * 68u / 100u, kH * 45u / 100u, kW * 86u / 100u, kH * 82u / 100u);
            const glm::vec3 goldGround = MeanRectRGB(outGoldPixels, kW, kH, kW * 68u / 100u, kH * 45u / 100u, kW * 86u / 100u, kH * 82u / 100u);
            const float noonRB = noonGround.r / std::max(0.01f, noonGround.b);
            const float goldRB = goldGround.r / std::max(0.01f, goldGround.b);
            ok &= Check(goldRB > noonRB * 1.35f,
                        std::string(tag) + " [GoldenHourGround+Fog]: expected warm R/B shift vs Noon (noonRB=" +
                        std::to_string(noonRB) + ", goldRB=" + std::to_string(goldRB) + ")");
        }

        // SourceAngleDeg PCSS Penumbra check: 0.53 deg vs 6.0 deg -> verify shadow edge softens smoothly across floor ROI
        std::vector<uint32_t> sharpPx, softPx;
        ok &= renderSunCase(42.0f, 0.53f, { 1.0f, 0.98f, 0.94f }, 1.0f, false, sharpPx, "PenumbraSharp_0.53");
        ok &= renderSunCase(42.0f, 8.0f,  { 1.0f, 0.98f, 0.94f }, 1.0f, false, softPx,  "PenumbraSoft_8.0");
        if (sharpPx.size() == softPx.size() && !sharpPx.empty()) {
            // Measure shadow edge pixels in lower-left floor ROI around cast shadow boundary
            uint64_t absDiffSum = 0u;
            uint32_t changedPixels = 0u;
            const uint32_t y0 = kH * 50u / 100u, y1 = kH * 95u / 100u;
            const uint32_t x0 = kW * 5u / 100u, x1 = kW * 60u / 100u;
            for (uint32_t y = y0; y < y1; ++y) {
                for (uint32_t x = x0; x < x1; ++x) {
                    const size_t i = static_cast<size_t>(y) * kW + x;
                    int pxDelta = 0;
                    for (int ch = 0; ch < 3; ++ch) {
                        const int va = static_cast<int>((sharpPx[i] >> (ch * 8)) & 0xFFu);
                        const int vb = static_cast<int>((softPx[i] >> (ch * 8)) & 0xFFu);
                        const int d = std::abs(va - vb);
                        absDiffSum += static_cast<uint64_t>(d);
                        pxDelta = std::max(pxDelta, d);
                    }
                    if (pxDelta >= 2) ++changedPixels;
                }
            }
            const double roiPixels = static_cast<double>((x1 - x0) * (y1 - y0));
            const double roiMeanDelta = static_cast<double>(absDiffSum) / (roiPixels * 3.0);
            ok &= Check(changedPixels >= 40u && roiMeanDelta > 0.05,
                        std::string(tag) + " [SourceAnglePCSS]: changing SourceAngleDeg 0.53 -> 8.0 deg must visibly soften VSM penumbra (changedPx=" +
                        std::to_string(changedPixels) + ", roiMeanDelta=" + std::to_string(roiMeanDelta) + ")");
        }

        // Moon Takeover at Night (Sun -12 deg, Moon +35 deg cool blue)
        ok &= renderSunCase(-12.0f, 0.53f, { 0.45f, 0.68f, 1.0f }, 0.08f, true, moonPx, "MoonNight");
        if (!moonPx.empty()) {
            const glm::vec3 moonGround = MeanRectRGB(moonPx, kW, kH, kW * 68u / 100u, kH * 45u / 100u, kW * 86u / 100u, kH * 82u / 100u);
            ok &= Check(moonGround.b > moonGround.r && moonGround.b > 0.02f,
                        std::string(tag) + " [MoonNight]: expected cool blue Moon illumination on night ground (r=" +
                        std::to_string(moonGround.r) + ", b=" + std::to_string(moonGround.b) + ")");
        }

        const uint64_t valEnd = RHI::GetRHIValidationErrorCount();
        ok &= Check(valEnd == valStart,
                    std::string(tag) + ": RHI validation errors detected (" + std::to_string(valEnd - valStart) + ")");
        if (ok) {
            std::cout << "[PASS] " << tag << " M46 Wave 1 GPU verification passed (validationErrors=0).\n";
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
        std::vector<uint32_t> d3dGold, vkGold;
        ok &= RunBackendGPU(RHI::RHIType::Direct3D12, d3dGold);
        ok &= RunBackendGPU(RHI::RHIType::Vulkan, vkGold);
        if (!d3dGold.empty() && d3dGold.size() == vkGold.size()) {
            const double goldPSNR = ComputePSNRRGBA8(d3dGold, vkGold);
            ok &= Check(goldPSNR >= 38.0,
                        "Parity [M46 Wave1]: expected D3D12 vs Vulkan Golden Hour parity >= 38 dB (got " +
                        std::to_string(goldPSNR) + " dB)");
            if (goldPSNR >= 38.0) {
                std::cout << "[PASS] D3D12 vs Vulkan Golden Hour Parity PSNR=" << goldPSNR << " dB.\n";
            }
        }
    }

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM46SunlightCouplingTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM46SunlightCouplingTests PASSED\n";
    return 0;
}
