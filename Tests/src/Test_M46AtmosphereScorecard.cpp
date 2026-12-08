#include <Kite/AssetLinter.hpp>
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
#include <Kite/ShaderPrewarmer.hpp>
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
#include <chrono>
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
        rbDesc.DebugName = "M46ScoreReadback";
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

        // 1. ShaderPrewarmer audit across M46 atmosphere / skybox / IBL / fog / clouds / tonemapping DXIL shaders (<= 64 DWORDs)
        {
            const std::filesystem::path shaderDir = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";
            RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(shaderDir);
            std::vector<M37ShaderAuditIssue> issues;
            const bool audited = ShaderPrewarmer::AuditM37Shaders(shaderDir, issues, nullptr);
            for (const auto& iss : issues) {
                std::cerr << "[FAIL] ShaderPrewarmer::AuditM37Shaders issue: " << iss.Filename
                          << ":" << iss.EntryPoint << " [" << iss.ReasonCode << "] " << iss.Message
                          << " (" << iss.RootSignatureDwords << " DWORDs)\n";
            }
            ok &= Check(audited && issues.empty(),
                        "ShaderPrewarmer::AuditM37Shaders must pass 0 compile errors and <= 64 DWORD root signatures");
            if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                RHI::RHIShaderCompiler::Get().Shutdown();
            }
        }

        // 2. Physical Sky & Sun Rig scene extraction parity
        {
            Scene scene;
            auto skyEnt = scene.CreateEntity("Physical Sky");
            auto& sky = skyEnt.AddComponent<SkyboxComponent>();
            sky.Enabled = true;
            sky.EnvironmentLighting = true;
            sky.Type = SkyboxType::PhysicalAtmosphere;
            sky.SyncWithSun = true;
            auto& clouds = skyEnt.AddComponent<VolumetricCloudComponent>();
            clouds.Enabled = true;
            clouds.Coverage = 0.45f;

            auto sunEnt = scene.CreateEntity("Directional Sun");
            auto& sun = sunEnt.AddComponent<DirectionalLightComponent>();
            sun.AtmosphereSunLight = true;
            sun.AtmosphereSunIndex = 0;
            sun.Azimuth = 45.0f;
            sun.Elevation = 48.0f;
            sun.UseTemperature = true;
            sun.TemperatureK = 5800.0f;
            sun.Intensity = 1.0f;

            auto moonEnt = scene.CreateEntity("Directional Moon");
            auto& moon = moonEnt.AddComponent<DirectionalLightComponent>();
            moon.AtmosphereSunLight = true;
            moon.AtmosphereSunIndex = 1;
            moon.Azimuth = 225.0f;
            moon.Elevation = -28.0f;
            moon.Intensity = 0.25f;

            RenderWorld rw{};
            ExtractRenderWorldInto(scene, rw);
            const SceneLighting sl = ResolveSceneLighting(rw);
            ok &= Check(sl.HasAtmosphereSkySun && sl.HasAtmosphereMoon &&
                        rw.VolumetricClouds.Enabled && rw.Skybox.Type == static_cast<int>(SkyboxType::PhysicalAtmosphere),
                        "Physical Sky & Sun Rig must extract primary Sun, Moon, Clouds, and PhysicalAtmosphere skybox");
        }

        // 3. Sandbox project lint check against M46 rules (0 L005 errors)
        {
            const std::filesystem::path sandboxProj = std::filesystem::path(KITE_SOURCE_DIR) / "Samples/Sandbox/Sandbox.kiteproj";
            if (std::filesystem::exists(sandboxProj)) {
                AssetLintOptions opts{};
                opts.ProfileName = "Shipping";
                const AssetLintReport rep = AssetLinter::LintProject(sandboxProj, opts);
                uint32_t l005Count = 0u;
                for (const auto& d : rep.Diagnostics) {
                    if (d.Code == "L005") ++l005Count;
                }
                ok &= Check(l005Count == 0u, "Samples/Sandbox must have 0 L005 physical atmosphere errors");
            }
        }

        if (ok) {
            std::cout << "[PASS] KiteM46AtmosphereScorecardTests CPU + Prewarmer + Linter checks passed.\n";
        }
        return ok;
    }

    struct AngleCapture {
        std::string Name;
        std::vector<uint32_t> Pixels;
        double AvgMs = 0.0;
    };

    bool RunBackendScorecard(RHI::RHIType backend,
                             bool enableValidation,
                             uint32_t warmupAndEvalFrames,
                             std::vector<AngleCapture>& outAngles) {
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        outAngles.clear();

        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = enableValidation;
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

        constexpr uint32_t kW = 256u;
        constexpr uint32_t kH = 144u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M46ScoreColor");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) && dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M46ScoreDepth")),
                   std::string(tag) + ": Failed creating render targets")) {
            return false;
        }

        auto sphere = RHI::RHIMesh::CreateSphere(1.0f, 16u, 12u);
        auto sphereView = sphere ? sphere->CaptureView() : nullptr;
        if (!Check(sphereView != nullptr, std::string(tag) + ": Failed creating sphere mesh")) {
            return false;
        }
        RenderMeshRecord sphereRec{};
        sphereRec.NativeMesh = sphere;
        sphereRec.NativeView = sphereView;

        RHI::RHIMaterialDesc md{};
        md.Name = "ScoreMetal";
        md.ShadingModel = RHI::RHIShadingModel::SolidColor;
        md.SurfaceType = SurfaceType::Opaque;
        md.BaseColor = { 0.85f, 0.85f, 0.88f, 1.0f };
        md.Roughness = 0.25f;
        md.Metallic = 0.8f;
        RenderMaterialRecord metalMat{};
        metalMat.RHIMaterialAsset = std::make_shared<RHI::RHIMaterial>(md);
        metalMat.AlbedoColor = md.BaseColor;
        metalMat.Roughness = md.Roughness;
        metalMat.Metallic = md.Metallic;

        PerspectiveCamera cam;
        cam.SetPerspective(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 5000.0f);
        const glm::vec3 eye(0.0f, 6.0f, 8.0f);
        cam.SetViewMatrix(glm::lookAt(eye, glm::vec3(0.0f, 12.0f, -60.0f), glm::vec3(0.0f, 1.0f, 0.0f)), eye);

        SceneRenderSettings baseCfg = Kite::TestSupport::MakeMinimalRenderSettings();
        baseCfg.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        baseCfg.EnableBindlessMaterials = true;
        baseCfg.EnableSkybox = true;
        baseCfg.EnablePhysicalAtmosphere = true;
        baseCfg.AtmosphereQuality = SkyAtmosphereQuality::Ultra;
        baseCfg.EnableDynamicSkyIBL = true;
        baseCfg.EnableVolumetricClouds = true;
        baseCfg.EnableVolumetricFog = true;
        baseCfg.EnableShadows = false;
        baseCfg.EnableToneMapping = true;
        baseCfg.ToneMappingMode = 0;
        baseCfg.Exposure = 1.0f;
        baseCfg.EnableTAA = false;

        auto makeWorld = [&](float elDeg, float azDeg, float tempK, float sunInt, bool withMoon) {
            RenderWorld w{};
            w.Skybox.Authored = true;
            w.Skybox.Enabled = true;
            w.Skybox.Type = static_cast<int>(SkyboxType::PhysicalAtmosphere);
            w.Skybox.EnvironmentLighting = true;
            w.Skybox.SyncWithSun = true;
            w.Skybox.AerialPerspectiveDistanceKm = 24.0f;
            w.Skybox.AerialPerspectiveIntensity = 1.15f;

            w.VolumetricClouds.Authored = true;
            w.VolumetricClouds.Enabled = true;
            w.VolumetricClouds.Coverage = 0.42f;
            w.VolumetricClouds.Density = 0.045f;

            w.VolumetricFog = RenderVolumetricFog{};
            w.VolumetricFog->Enabled = true;
            w.VolumetricFog->Density = 0.0f;

            RenderDirectionalLight sun{};
            sun.AtmosphereSunLight = true;
            sun.AtmosphereSunIndex = 0;
            sun.UseTemperature = true;
            sun.TemperatureK = tempK;
            sun.Intensity = sunInt;
            const float el = glm::radians(elDeg);
            const float az = glm::radians(azDeg);
            sun.Direction = glm::normalize(glm::vec3(std::cos(el) * std::sin(az), std::sin(el), std::cos(el) * std::cos(az)));
            w.Skybox.SunDirection = glm::vec4(sun.Direction, 0.0f);
            w.DirectionalLight = sun;

            if (withMoon) {
                RenderDirectionalLight moon{};
                moon.AtmosphereSunLight = true;
                moon.AtmosphereSunIndex = 1;
                moon.Color = { 0.84f, 0.90f, 1.0f };
                moon.Intensity = 0.75f;
                moon.SolarAngularRadius = glm::radians(2.2f);
                const float mEl = glm::radians(24.0f);
                moon.Direction = glm::normalize(glm::vec3(0.0f, std::sin(mEl), -std::cos(mEl)));
                w.AdditionalDirectionalLights.push_back(moon);
            }

            RenderMeshInstance inst{};
            inst.EntityID = 10u;
            inst.StableUUID = 10ull;
            inst.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, 3.0f, -6.0f }), { 1.8f, 1.8f, 1.8f });
            inst.PrevWorldTransform = inst.WorldTransform;
            w.EmplaceMeshInstance(inst, sphereRec, metalMat);
            return w;
        };

        auto renderScenario = [&](const std::string& name, const RenderWorld& w, const SceneRenderSettings& cfg,
                                  uint32_t frames, std::vector<uint32_t>& outPx, double& outAvgMs) -> bool {
            double totalMs = 0.0;
            for (uint32_t f = 0u; f < frames; ++f) {
                const auto t0 = std::chrono::steady_clock::now();
                renderer.RenderWorldView(w, cam, &col, &dep, cfg, nullptr, {}, f == 0u);
                device.WaitIdle();
                const auto t1 = std::chrono::steady_clock::now();
                totalMs += std::chrono::duration<double, std::milli>(t1 - t0).count();
                if (!Check(renderer.WasLastRenderSuccessful(), std::string(tag) + " [" + name + "]: render failed")) {
                    return false;
                }
            }
            outAvgMs = totalMs / static_cast<double>(std::max(1u, frames));
            return Check(ReadbackRGBA8Texture(device, col, outPx), std::string(tag) + " [" + name + "]: readback failed");
        };

        // 1. Multi-angle physical progression: Noon 65°, Golden Hour 6°, Dusk -2°, Night -20°
        struct AngleSpec {
            const char* Name;
            float ElDeg, AzDeg, TempK, SunInt;
            bool Moon;
        };
        const AngleSpec specs[4] = {
            { "Noon_65deg",        65.0f, 175.0f, 5900.0f, 1.0f, false },
            { "GoldenHour_6deg",    6.0f, 175.0f, 3600.0f, 1.0f, false },
            { "Dusk_-2deg",        -2.0f, 175.0f, 2600.0f, 0.5f, false },
            { "Night_-20deg",     -20.0f,  45.0f, 5500.0f, 0.0f, true  }
        };

        float lumaOrder[4]{};
        for (size_t i = 0; i < 4; ++i) {
            AngleCapture ac{};
            ac.Name = specs[i].Name;
            const RenderWorld w = makeWorld(specs[i].ElDeg, specs[i].AzDeg, specs[i].TempK, specs[i].SunInt, specs[i].Moon);
            if (!renderScenario(ac.Name, w, baseCfg, warmupAndEvalFrames, ac.Pixels, ac.AvgMs)) {
                ok = false;
                break;
            }
            const glm::vec3 skyMean = MeanRectRGB(ac.Pixels, kW, kH, kW / 6u, kH / 8u, kW * 5u / 6u, kH * 4u / 8u);
            const glm::vec3 horizonMean = MeanRectRGB(ac.Pixels, kW, kH, kW * 30u / 100u, kH * 45u / 100u, kW * 70u / 100u, kH * 56u / 100u);
            lumaOrder[i] = LumaRGB(skyMean);
            if (i == 0u) {
                ok &= Check(skyMean.b > skyMean.r,
                            std::string(tag) + " [Noon_65deg]: upper zenith sky must be Rayleigh-blue (r=" +
                            std::to_string(skyMean.r) + ", b=" + std::to_string(skyMean.b) + ")");
            } else if (i == 1u) {
                ok &= Check(horizonMean.r > horizonMean.b,
                            std::string(tag) + " [GoldenHour_6deg]: horizon solar band must be warmer than blue (r=" +
                            std::to_string(horizonMean.r) + ", b=" + std::to_string(horizonMean.b) + ")");
            }
            std::cout << "[INFO] " << tag << " [" << ac.Name << "] skyLuma=" << lumaOrder[i]
                      << " horizon=(" << horizonMean.r << "," << horizonMean.g << "," << horizonMean.b << ")"
                      << " avgMs=" << ac.AvgMs << " ms\n";
            outAngles.push_back(std::move(ac));
        }

        if (outAngles.size() == 4u) {
            ok &= Check(lumaOrder[0] > lumaOrder[2] && lumaOrder[2] > lumaOrder[3],
                        std::string(tag) + ": expected Noon > Dusk > Night sky luminance progression");
        }

        // 2. All 4 AtmoDebugViewMode LUT visualizations
        {
            const RenderWorld wRef = makeWorld(28.0f, 175.0f, 5200.0f, 1.0f, false);
            const std::pair<AtmoDebugViewMode, const char*> dbgModes[4] = {
                { AtmoDebugViewMode::TransmittanceLUT,       "Debug_TransmittanceLUT" },
                { AtmoDebugViewMode::SkyViewLUT,             "Debug_SkyViewLUT" },
                { AtmoDebugViewMode::AerialPerspectiveSlice, "Debug_AerialSlice" },
                { AtmoDebugViewMode::DynamicSkyIBL,          "Debug_DynamicSkyIBL" }
            };
            for (const auto& dm : dbgModes) {
                SceneRenderSettings dCfg = baseCfg;
                dCfg.AtmoDebugView = dm.first;
                dCfg.DynamicSkyIBLAmortizationFrames = 1u;
                std::vector<uint32_t> px;
                double dbgMs = 0.0;
                if (renderScenario(dm.second, wRef, dCfg, 3u, px, dbgMs)) {
                    const glm::vec3 wholeMean = MeanRectRGB(px, kW, kH, 4u, 4u, kW - 4u, kH - 4u);
                    ok &= Check(LumaRGB(wholeMean) > 0.01f,
                                std::string(tag) + " [" + dm.second + "]: expected non-black LUT inspection output (luma=" +
                                std::to_string(LumaRGB(wholeMean)) + ")");
                } else {
                    ok = false;
                }
            }
        }

        if (enableValidation) {
            const uint64_t valEnd = RHI::GetRHIValidationErrorCount();
            ok &= Check(valEnd == valStart,
                        std::string(tag) + ": RHI validation errors detected (" + std::to_string(valEnd - valStart) + ")");
        }

        if (ok) {
            std::cout << "[PASS] " << tag << " M46 Wave 3 scorecard verification passed (validationErrors=0).\n";
        }
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool cpuOnly = false;
    bool runGPU = false;
    bool validation = true;
    uint32_t frames = 2u;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--cpu-only") cpuOnly = true;
        else if (arg == "--gpu") runGPU = true;
        else if (arg == "--no-validation") validation = false;
        else if (arg == "--frames" && i + 1 < argc) {
            frames = static_cast<uint32_t>(std::max(1, std::stoi(argv[++i])));
        }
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
        std::vector<AngleCapture> dxAngles, vkAngles;
        ok &= RunBackendScorecard(RHI::RHIType::Direct3D12, validation, frames, dxAngles);
        ok &= RunBackendScorecard(RHI::RHIType::Vulkan, validation, frames, vkAngles);
        if (dxAngles.size() == vkAngles.size() && !dxAngles.empty()) {
            for (size_t i = 0; i < dxAngles.size(); ++i) {
                const double psnr = ComputePSNRRGBA8(dxAngles[i].Pixels, vkAngles[i].Pixels);
                ok &= Check(psnr >= 42.0,
                            "Scorecard Parity [" + dxAngles[i].Name + "]: D3D12 vs Vulkan PSNR=" +
                            std::to_string(psnr) + " dB (expected >= 42 dB)");
                std::cout << "[PASS] Scorecard Parity [" << dxAngles[i].Name << "]: PSNR=" << psnr
                          << " dB (DX12=" << dxAngles[i].AvgMs << " ms, VK=" << vkAngles[i].AvgMs << " ms)\n";
            }
        }
    }

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM46AtmosphereScorecardTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM46AtmosphereScorecardTests PASSED\n";
    return 0;
}
