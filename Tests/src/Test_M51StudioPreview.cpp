#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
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
#include <Kite/RHI/RHITexture.hpp>

#ifdef KITE_HAS_EDITOR_UI
#include <Kite/MaterialPreviewEnvironment.hpp>
#endif

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {
    using namespace Kite;
    using namespace Kite::RHI;

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    float SRGBPixelLuma(uint32_t rgba) {
        const float r = static_cast<float>(rgba & 0xFFu) / 255.0f;
        const float g = static_cast<float>((rgba >> 8u) & 0xFFu) / 255.0f;
        const float b = static_cast<float>((rgba >> 16u) & 0xFFu) / 255.0f;
        return 0.2126f * r + 0.7152f * g + 0.0722f * b;
    }

    std::shared_ptr<RHITexture> UploadMipMappedRGBA8(RHIDevice& device,
                                                     uint32_t w,
                                                     uint32_t h,
                                                     const char* name,
                                                     std::vector<uint8_t> rgba) {
        auto tex = std::make_shared<RHITexture>();
        RHITextureDesc td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1u;
        td.ArrayLayers = 1u;
        td.SampleCount = 1u;
        td.Format = RHITextureFormat::RGBA8_UNORM;
        td.Usage = RHITextureUsage::ShaderResource;
        td.DebugName = name;
        if (!tex->Init(td) || !tex->IsValid() || !tex->GetSRV()) return nullptr;

        nri::TextureSubresourceUploadDesc sub{};
        sub.slices = rgba.data();
        sub.sliceNum = 1u;
        sub.rowPitch = w * 4u;
        sub.slicePitch = w * h * 4u;
        nri::TextureUploadDesc up{};
        up.texture = tex->GetNative();
        up.subresources = &sub;
        up.planes = nri::PlaneBits::COLOR;
        up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
        if (device.UploadData(&up, 1, nullptr, 0) != nri::Result::SUCCESS) return nullptr;
        return tex;
    }

    bool ReadbackRGBA8(RHIDevice& device, RHITexture& tex, std::vector<uint32_t>& outPixels) {
        const uint32_t w = tex.GetWidth(), h = tex.GetHeight();
        const auto& align = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment;
        auto alignUp = [](uint64_t v, uint64_t a) { return a ? ((v + a - 1ull) / a * a) : v; };
        const uint64_t rowPitch = alignUp(uint64_t(w) * 4ull, align.uploadBufferTextureRow);
        const uint64_t slicePitch = alignUp(rowPitch * h, align.uploadBufferTextureSlice);

        RHIBuffer rb;
        RHICommandBuffer cmd;
        RHIBufferDesc bd{};
        bd.Size = slicePitch;
        bd.MemoryLocation = RHIMemoryLocation::HostReadback;
        bd.DebugName = "M51StudioPreviewReadback";
        if (!rb.Init(bd) || !cmd.Init() || !cmd.Begin()) return false;

        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = static_cast<uint32_t>(rowPitch);
        layout.slicePitch = slicePitch;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::ColorAttachment, RHIResourceLayout::CopySource);
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ColorAttachment);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return false;
        outPixels.resize(size_t(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + size_t(y) * w, mapped + size_t(y) * rowPitch, size_t(w) * 4u);
        }
        rb.Unmap();
        return true;
    }

    uint32_t CountSphereForeground(const std::vector<uint32_t>& px, uint32_t bgPx) {
        const float bgL = SRGBPixelLuma(bgPx);
        uint32_t cnt = 0u;
        for (uint32_t p : px) {
            const float l = SRGBPixelLuma(p);
            const int dr = std::abs(static_cast<int>(p & 255u) - static_cast<int>(bgPx & 255u));
            const int dg = std::abs(static_cast<int>((p >> 8u) & 255u) - static_cast<int>((bgPx >> 8u) & 255u));
            const int db = std::abs(static_cast<int>((p >> 16u) & 255u) - static_cast<int>((bgPx >> 16u) & 255u));
            if (std::abs(l - bgL) > 0.02f || (dr + dg + db) > 12) {
                ++cnt;
            }
        }
        return cnt;
    }

    bool RunCPUTests() {
        bool ok = true;
#ifdef KITE_HAS_EDITOR_UI
        MaterialPreviewLookDevConfig cfg{};
        ok &= Check(cfg.Preset == MaterialPreviewPreset::DarkStudio, "Default preset must be DarkStudio");
        ok &= Check(std::abs(cfg.KeyAzimuthDeg - 38.0f) < 1e-4f && std::abs(cfg.KeyElevationDeg - 32.0f) < 1e-4f,
                    "Default studio key light must be 38/32 deg");
        ok &= Check(std::abs(cfg.KeyIntensity - 2.6f) < 1e-4f && std::abs(cfg.KeyAmbientIntensity - 0.08f) < 1e-4f,
                    "Default studio key intensity/ambient must be 2.6 / 0.08");
        ok &= Check(std::abs(cfg.RimAzimuthDeg + 140.0f) < 1e-4f && std::abs(cfg.RimIntensity - 0.35f) < 1e-4f,
                    "Default studio rim light must be -140 deg / 0.35");

        MaterialComponent mat{};
        mat.ReliefMode = MaterialReliefMode::None;
        ok &= Check(!MaterialPreviewEnvironment::MaterialWantsAutoTessellation(mat), "None relief must not auto-tessellate");

        mat.ReliefMode = MaterialReliefMode::Auto;
        mat.UseHeightMap = true;
        mat.HeightPath = "textures/test_h.png";
        mat.DisplacementMagnitude = 0.05f;
        ok &= Check(MaterialPreviewEnvironment::MaterialWantsAutoTessellation(mat),
                    "Auto relief with height+displacement must auto-tessellate");

        mat.SurfaceType = SurfaceType::Transparent;
        ok &= Check(!MaterialPreviewEnvironment::MaterialWantsAutoTessellation(mat),
                    "Transparent surface must not auto-tessellate");
        ok &= Check(MaterialPreviewEnvironment::MaterialIsTransparentOrRefractive(mat),
                    "Transparent surface must trigger refractive/checkerboard check");

        Scene scene;
        Entity key, rim, sky;
        MaterialPreviewEnvironment::ApplyStudioEnvironmentToScene(scene, cfg, false, key, rim, sky);
        ok &= Check(key && key.HasComponent<DirectionalLightComponent>() &&
                    key.GetComponent<DirectionalLightComponent>().CastShadows,
                    "Studio Key light must cast shadows");
        ok &= Check(sky && sky.HasComponent<SkyboxComponent>() &&
                    sky.GetComponent<SkyboxComponent>().HDRPath == "builtin://studio_softbox" &&
                    sky.GetComponent<SkyboxComponent>().EnvironmentLighting,
                    "Studio skybox must bind builtin://studio_softbox HDRI IBL");

        const SceneRenderSettings tessSettings = MaterialPreviewEnvironment::BuildPreviewRenderSettings(
            cfg, true, true, false, false, false, false, &scene, nullptr);
        ok &= Check(tessSettings.GeometryRouteMode == GeometryVisibilityMode::VisibilityIndexed &&
                    tessSettings.EnableNaniteTessellation &&
                    tessSettings.MSAASamples == 1u &&
                    tessSettings.EnableFXAA &&
                    tessSettings.EnableShadows &&
                    tessSettings.EnableGTAO &&
                    tessSettings.EnableContactShadows,
                    "Tess preview settings must route through VisibilityBuffer + single-sample + FXAA + GTAO + ContactShadows");
        ok &= Check(tessSettings.ClearColor.a >= 0.99f && tessSettings.ClearColor.r < 0.02f,
                    "DarkStudio ClearColor must be opaque dark charcoal");

        cfg.Preset = MaterialPreviewPreset::Checkerboard;
        const SceneRenderSettings checkerSettings = MaterialPreviewEnvironment::BuildPreviewRenderSettings(
            cfg, true, false, false, false, false, false, &scene, nullptr);
        ok &= Check(checkerSettings.ClearColor.a < 0.1f, "Checkerboard preset must emit alpha=0 clear color");

        EffectiveRouteReport rep{};
        rep.EffectiveGeometryRoute = "VisibilityBuffer";
        const auto telem = MaterialPreviewEnvironment::BuildTelemetrySummary(
            MaterialPreviewLookDevConfig{}, true, nullptr, rep, false, 1234u);
        ok &= Check(telem.RouteLabel == "VisBuffer+Tess" &&
                    telem.IBLLabel == "IBL: Studio HDRI" &&
                    telem.ReliefLabel == "Relief: Tess" &&
                    telem.MicroTriangles == 1234u,
                    "Telemetry summary mismatch");

        std::cout << "[PASS] KiteM51StudioPreviewTests CPU checks passed.\n";
#else
        ok &= Check(false, "KiteM51StudioPreviewTests requires KITE_HAS_EDITOR_UI");
#endif
        return ok;
    }

    bool RunBackendGPU(RHIType backend, const char* tag) {
#ifdef KITE_HAS_EDITOR_UI
        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc{};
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
                RHIMeshRegistry::Get().Shutdown();
                RHIBindlessRegistry::Get().Shutdown();
                RHIPipelineCache::Get().Clear();
                RHIDevice::Get().Shutdown();
                if (RHIShaderCompiler::Get().IsInitialized()) RHIShaderCompiler::Get().Shutdown();
            }
        } devGuard;

        const uint64_t valStart = GetRHIValidationErrorCount();
        RHISceneRenderer renderer;
        if (!Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) return false;
        struct RendererGuard {
            RHIDevice* D = nullptr; RHISceneRenderer* R = nullptr;
            ~RendererGuard() { if (D) D->WaitIdle(); if (R) R->Shutdown(); }
        } renGuard{ &device, &renderer };

        if (!Check(RHIMeshRegistry::Get().Init(), std::string(tag) + ": RHIMeshRegistry::Init failed")) return false;
        auto sphereMesh = RHIMeshRegistry::Get().GetSphere();
        if (!Check(sphereMesh != nullptr, std::string(tag) + ": GetSphere failed")) return false;

        constexpr uint32_t kW = 192u, kH = 192u;
        RHITexture col, dep;
        auto colDesc = RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "M51StudioPreviewCol");
        colDesc.Usage = colDesc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) &&
                   dep.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "M51StudioPreviewDep")),
                   std::string(tag) + ": RT creation failed")) {
            return false;
        }

        auto toByte = [](float v) { return static_cast<uint8_t>(std::clamp(std::lround(v * 255.0f), 0l, 255l)); };
        std::vector<uint8_t> albedoBytes(64u * 64u * 4u, 255u);
        std::vector<uint8_t> heightBytes(64u * 64u * 4u, 255u);
        std::vector<uint8_t> normBytes(64u * 64u * 4u, 255u);
        for (uint32_t y = 0u; y < 64u; ++y) {
            for (uint32_t x = 0u; x < 64u; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / 64.0f;
                const float v = (static_cast<float>(y) + 0.5f) / 64.0f;
                const float ridge = 0.5f + 0.5f * std::cos(u * 6.28318530718f * 4.0f) * std::sin(v * 6.28318530718f * 4.0f);
                const float hVal = (ridge > 0.35f) ? 1.0f : 0.1f;
                const size_t i = (static_cast<size_t>(y) * 64u + x) * 4u;
                albedoBytes[i + 0u] = toByte(0.12f + 0.14f * ridge);
                albedoBytes[i + 1u] = toByte(0.20f + 0.18f * ridge);
                albedoBytes[i + 2u] = toByte(0.07f + 0.07f * ridge);
                heightBytes[i + 0u] = heightBytes[i + 1u] = heightBytes[i + 2u] = toByte(hVal);

                const glm::vec3 n = glm::normalize(glm::vec3(
                    std::cos(u * 6.28318530718f * 4.0f) * 0.6f,
                    std::sin(v * 6.28318530718f * 4.0f) * 0.6f,
                    0.75f));
                normBytes[i + 0u] = toByte(n.x * 0.5f + 0.5f);
                normBytes[i + 1u] = toByte(n.y * 0.5f + 0.5f);
                normBytes[i + 2u] = toByte(n.z * 0.5f + 0.5f);
            }
        }
        auto albedoTex = UploadMipMappedRGBA8(device, 64u, 64u, "M51StudioGrassAlb", std::move(albedoBytes));
        auto heightTex = UploadMipMappedRGBA8(device, 64u, 64u, "M51StudioGrassH", std::move(heightBytes));
        auto normTex = UploadMipMappedRGBA8(device, 64u, 64u, "M51StudioGrassN", std::move(normBytes));
        auto whiteTex = UploadMipMappedRGBA8(device, 4u, 4u, "M51StudioWhite", std::vector<uint8_t>(64u, 255u));
        if (!Check(albedoTex && heightTex && normTex && whiteTex, std::string(tag) + ": texture upload failed")) {
            return false;
        }

        bool ok = true;
        PerspectiveCamera cam(45.0f, 1.0f, 0.05f, 24.0f);
        const glm::vec3 camPos(0.0f, 0.0f, 3.0f);
        cam.SetViewMatrix(glm::lookAt(camPos, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), camPos);

        auto renderSceneSphere = [&](const MaterialPreviewLookDevConfig& cfg,
                                     const std::shared_ptr<RHIMaterial>& rhiMat,
                                     bool wantsTess,
                                     std::vector<uint32_t>& outPx,
                                     RenderResult& outRes,
                                     bool& outTessActive,
                                     bool& outUsedIBL) {
            Scene scene;
            Entity key, rim, sky;
            MaterialPreviewEnvironment::ApplyStudioEnvironmentToScene(scene, cfg, false, key, rim, sky);

            Entity sphereEnt = scene.CreateEntity("PreviewSphere");
            auto& mc = sphereEnt.AddComponent<MeshInstance3D>();
            mc.AssetPath = "builtin://sphere";
            mc.RHIMeshAsset = sphereMesh;
            mc.RHIMaterialAsset = rhiMat;

            const SceneRenderSettings settings = MaterialPreviewEnvironment::BuildPreviewRenderSettings(
                cfg, true, wantsTess, false, false, false, false, &scene, nullptr);

            SceneExtractionOptions exOpts{};
            exOpts.CameraOverride = &cam;
            exOpts.CameraRelativeMode = CameraRelativeOriginMode::Disabled;
            exOpts.ResolveResources = true;

            for (int f = 0; f < 3; ++f) {
                RenderWorld w{};
                ExtractRenderWorldInto(scene, w, exOpts);
                if (!ResolveRenderWorldResources(w)) return false;
                renderer.RenderWorldView(w, cam, &col, &dep, settings, nullptr, {}, f == 0);
            }
            if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) return false;
            const auto& diag = renderer.GetDiagnostics().GetFrame();
            outRes.Success = true;
            outRes.EffectiveRoute = diag.EffectiveRoute;
            outTessActive = diag.NaniteTelemetry.TessellationActive && (diag.NaniteTelemetry.TessellatedInstanceCount >= 1u);
            outUsedIBL = (diag.EffectiveRoute.EffectiveLightingRoute.find("IBL") != std::string::npos) ||
                         (!diag.EffectiveRoute.EffectiveProbeStorageMode.empty() && diag.EffectiveRoute.EffectiveProbeStorageMode != "None");
            return ReadbackRGBA8(device, col, outPx);
        };

        // 1. Procedural Studio Softbox IBL-only verification on chrome sphere (Key=0, Rim=0)
        {
            RHIMaterialDesc chromeMd{};
            chromeMd.Name = "M51StudioChrome";
            chromeMd.ShadingModel = RHIShadingModel::SolidColor;
            chromeMd.BaseColor = { 0.92f, 0.92f, 0.94f, 1.0f };
            chromeMd.Metallic = 1.0f;
            chromeMd.Roughness = 0.14f;
            auto chromeRhi = std::make_shared<RHIMaterial>(chromeMd);
            MaterialComponent chromeComp{};
            chromeComp.AlbedoColor = chromeMd.BaseColor;
            chromeComp.Metallic = chromeMd.Metallic;
            chromeComp.Roughness = chromeMd.Roughness;

            MaterialPreviewLookDevConfig iblOnlyCfg{};
            iblOnlyCfg.EnableKeyLight = false;
            iblOnlyCfg.EnableRimLight = false;
            std::vector<uint32_t> pxChrome;
            RenderResult resChrome{};
            bool tessA = false, usedIBL = false;
            ok &= Check(renderSceneSphere(iblOnlyCfg, chromeRhi, false, pxChrome, resChrome, tessA, usedIBL),
                        std::string(tag) + ": Studio Softbox IBL chrome render failed");
            double centerLuma = 0.0;
            uint32_t centerCount = 0u;
            for (uint32_t y = kH / 2u - 28u; y < kH / 2u + 28u; ++y) {
                for (uint32_t x = kW / 2u - 28u; x < kW / 2u + 28u; ++x) {
                    centerLuma += SRGBPixelLuma(pxChrome[size_t(y) * kW + x]);
                    ++centerCount;
                }
            }
            const double meanChrome = centerLuma / std::max(1u, centerCount);
            std::cout << "[INFO] " << tag << " StudioSoftboxIBL: chromeCenterLuma=" << meanChrome
                      << " useIBL=" << (usedIBL ? 1 : 0) << "\n";
            ok &= Check(meanChrome > 0.04, std::string(tag) + ": Studio Softbox HDRI IBL must illuminate chrome sphere without key/rim lights");
        }

        // 2. Grass PBR Sphere under Dark Studio Rig: POM vs NaniteTessellation
        auto makeGrassMat = [&](bool useTess, float dispMag) {
            RHIMaterialDesc md{};
            md.Name = useTess ? "M51StudioGrassTess" : "M51StudioGrassPOM";
            md.TextureMode = TextureMode::SeparateMaps;
            md.ShadingModel = RHIShadingModel::TexturedPBR;
            md.BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
            md.Roughness = 0.72f;
            md.Metallic = 0.0f;
            md.Specular = 0.35f;
            md.MicroShadowStrength = 0.8f;
            md.SpecularAAStrength = 0.5f;
            md.ReliefMode = useTess ? MaterialReliefMode::NaniteTessellation : MaterialReliefMode::ParallaxOcclusion;
            md.UseHeightMap = true;
            md.HeightScale = 0.036f;
            md.DisplacementMagnitude = useTess ? dispMag : 0.0f;
            md.DisplacementCenter = 0.5f;
            auto mat = std::make_shared<RHIMaterial>(md);
            mat->SetAlbedoTexture(albedoTex);
            mat->SetNormalTexture(normTex);
            mat->SetHeightTexture(heightTex);

            MaterialComponent mc{};
            mc.AlbedoColor = md.BaseColor;
            mc.Roughness = md.Roughness;
            mc.Metallic = md.Metallic;
            mc.Specular = md.Specular;
            mc.MicroShadowStrength = md.MicroShadowStrength;
            mc.SpecularAAStrength = md.SpecularAAStrength;
            mc.ReliefMode = md.ReliefMode;
            mc.UseHeightMap = true;
            mc.HeightScale = md.HeightScale;
            mc.DisplacementMagnitude = md.DisplacementMagnitude;
            mc.DisplacementCenter = md.DisplacementCenter;
            return std::pair{ mat, mc };
        };

        auto [pomMat, pomComp] = makeGrassMat(false, 0.0f);
        auto [tessMat, tessComp] = makeGrassMat(true, 0.14f);

        MaterialPreviewLookDevConfig studioCfg{};
        std::vector<uint32_t> pxPOM, pxTess;
        RenderResult resPOM{}, resTess{};
        bool pomTessActive = false, tessActive = false, iblPOM = false, iblTess = false;
        ok &= Check(renderSceneSphere(studioCfg, pomMat, false, pxPOM, resPOM, pomTessActive, iblPOM) &&
                    renderSceneSphere(studioCfg, tessMat, true, pxTess, resTess, tessActive, iblTess),
                    std::string(tag) + ": Grass Studio Look-Dev renders failed");

        const float bgLumaPOM = SRGBPixelLuma(pxPOM[8u * kW + 8u]);
        const float bgLumaTess = SRGBPixelLuma(pxTess[8u * kW + 8u]);

        // Sphere projected radius is ~78px (Fg~19491); sample interior body r in [22, 60] away from outer Fresnel rim
        double litSum = 0.0, shadowSum = 0.0;
        uint32_t litCnt = 0u, shadowCnt = 0u;
        const float cx = kW * 0.5f, cy = kH * 0.5f;
        for (uint32_t y = 0u; y < kH; ++y) {
            for (uint32_t x = 0u; x < kW; ++x) {
                const float dx = static_cast<float>(x) - cx;
                const float dy = static_cast<float>(y) - cy;
                const float r2 = dx * dx + dy * dy;
                if (r2 < 22.0f * 22.0f || r2 > 60.0f * 60.0f) continue;
                const float l = SRGBPixelLuma(pxPOM[size_t(y) * kW + x]);
                if (dx > 18.0f && dy < -18.0f) {
                    litSum += l;
                    ++litCnt;
                } else if (dx < -18.0f && dy > 18.0f) {
                    shadowSum += l;
                    ++shadowCnt;
                }
            }
        }
        const double litLuma = litSum / std::max(1u, litCnt);
        const double shadowLuma = shadowSum / std::max(1u, shadowCnt);
        const double contrast = litLuma / std::max(shadowLuma, 1e-4);

        const uint32_t fgPOM = CountSphereForeground(pxPOM, pxPOM[8u * kW + 8u]);
        const uint32_t fgTess = CountSphereForeground(pxTess, pxTess[8u * kW + 8u]);

        std::cout << "[INFO] " << tag << " StudioPreview: BgLuma=(" << bgLumaPOM << "," << bgLumaTess
                  << "), LitVsShadow=(" << litLuma << "/" << shadowLuma << ", ratio=" << contrast
                  << "), Fg(" << fgPOM << " -> " << fgTess << "), RouteTess=" << resTess.EffectiveRoute.EffectiveGeometryRoute
                  << ", TessActive=" << (tessActive ? 1 : 0) << "\n";

        ok &= Check(bgLumaPOM < 0.12f && bgLumaTess < 0.12f,
                    std::string(tag) + ": Dark Studio background luminance must be < 0.12");
        ok &= Check(contrast >= 2.5,
                    std::string(tag) + ": Studio key-vs-shadow hemisphere contrast must be >= 2.5x");
        ok &= Check(tessActive && resTess.EffectiveRoute.EffectiveGeometryRoute.find("Visibility") != std::string::npos,
                    std::string(tag) + ": Tess preview must execute through VisibilityBuffer");
        ok &= Check(fgTess > fgPOM + 20u,
                    std::string(tag) + ": Displaced tess preview silhouette must expand");

        const uint64_t valEnd = GetRHIValidationErrorCount();
        ok &= Check(valEnd == valStart,
                    std::string(tag) + ": Expected 0 RHI/NRI validation errors");
        return ok;
#else
        (void)backend; (void)tag;
        return false;
#endif
    }

    bool RunGPUTests() {
        Log::Init();
        bool ok = RunBackendGPU(RHIType::Direct3D12, "Direct3D12");
        ok &= RunBackendGPU(RHIType::Vulkan, "Vulkan");
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool cpuOnly = false;
    bool gpuOnly = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--cpu-only") cpuOnly = true;
        if (std::string_view(argv[i]) == "--gpu") gpuOnly = true;
    }

    bool ok = true;
    if (!gpuOnly) ok &= RunCPUTests();
    if (!cpuOnly) ok &= RunGPUTests();

    if (ok) {
        std::cout << "[PASS] KiteM51StudioPreviewTests passed.\n";
        return 0;
    }
    return 1;
}
