#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <Kite/DDGIShaderConstants.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/GIService.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RayTracingASManager.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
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

    bool ContainsPass(const RenderFrameDiagnostics& diag, std::string_view name) {
        for (const auto& p : diag.Passes) {
            if (p.Name == name) {
                return true;
            }
        }
        return false;
    }

    bool ContainsFallbackSubstr(const std::vector<std::string>& list, std::string_view substr) {
        for (const auto& s : list) {
            if (s.find(substr) != std::string::npos) {
                return true;
            }
        }
        return false;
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
        rbDesc.DebugName = "M47RTEffectsReadback";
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
        if (px.size() < static_cast<size_t>(w) * h) return glm::vec3(0.0f);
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

    float Luminance(const glm::vec3& rgb) {
        return 0.2126f * rgb.r + 0.7152f * rgb.g + 0.0722f * rgb.b;
    }

    void ExportSideBySidePNG(const std::filesystem::path& exportDir,
                             const std::string& filename,
                             uint32_t w, uint32_t h,
                             const std::vector<uint32_t>& leftPx,
                             const std::vector<uint32_t>& rightPx) {
        if (exportDir.empty() || leftPx.size() != size_t(w) * h || rightPx.size() != size_t(w) * h) {
            return;
        }
        std::error_code ec;
        std::filesystem::create_directories(exportDir, ec);
        constexpr uint32_t kGap = 6u;
        const uint32_t outW = w * 2u + kGap;
        std::vector<uint32_t> combined(size_t(outW) * h, 0xFF282420u);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(combined.data() + size_t(y) * outW,
                        leftPx.data() + size_t(y) * w,
                        size_t(w) * 4u);
            std::memcpy(combined.data() + size_t(y) * outW + w + kGap,
                        rightPx.data() + size_t(y) * w,
                        size_t(w) * 4u);
        }
        stbi_write_png((exportDir / filename).string().c_str(),
                       static_cast<int>(outW), static_cast<int>(h), 4,
                       combined.data(), static_cast<int>(outW * 4u));
    }

    struct TestMaterialPair {
        std::shared_ptr<RHI::RHIMaterial> NativeMat;
        RenderMaterialRecord WorldRec{};
    };

    TestMaterialPair MakeSolidPBRMaterial(const char* name,
                                          const glm::vec4& baseColor,
                                          float roughness,
                                          float metallic,
                                          const glm::vec3& emissiveColor = glm::vec3(0.0f),
                                          float emissiveIntensity = 0.0f) {
        RHI::RHIMaterialDesc desc{};
        desc.Name = name;
        desc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        desc.BaseColor = baseColor;
        desc.Roughness = roughness;
        desc.Metallic = metallic;
        desc.EmissiveColor = emissiveColor;
        desc.EmissiveIntensity = emissiveIntensity;

        TestMaterialPair out{};
        out.NativeMat = std::make_shared<RHI::RHIMaterial>(desc);
        out.WorldRec.RHIMaterialAsset = out.NativeMat;
        out.WorldRec.AlbedoColor = baseColor;
        out.WorldRec.Roughness = roughness;
        out.WorldRec.Metallic = metallic;
        out.WorldRec.SecondaryColor = glm::vec4(emissiveColor, emissiveIntensity);
        out.WorldRec.Emission = emissiveIntensity;
        return out;
    }

    bool RunCPUChecks() {
        bool ok = true;

        // 1. GIService RTDDGI availability & fallback contract
        RenderWorld world{};
        RenderDDGIProbeGrid grid{};
        grid.Enabled = true;
        grid.GridDimensions = { 4, 3, 4 };
        grid.CascadeCount = 2;
        grid.MaxProbesPerFrame = 24;
        grid.RaysPerProbe = 128;
        grid.BackendMode = DDGIBackendMode::RTDDGI;
        world.DDGIProbeGrid = grid;

        SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
        settings.EnableDDGI = true;
        settings.DDGIMaxCascades = 3u;
        settings.DDGIMaxProbesPerFrame = 32u;

        GIService gi;
        settings.EnableRayTracing = false;
        const GIFrame giRTOff = gi.Prepare(world, settings, true, 1ull, true);
        ok &= Check(giRTOff.RequestedBackend == DDGIBackendMode::RTDDGI &&
                    giRTOff.EffectiveBackend == DDGIBackendMode::RasterCapture &&
                    giRTOff.Diagnostic.find("rt_ddgi_deferred_fallback") != std::string::npos,
                    "RTDDGI with EnableRayTracing=false must fall back to RasterCapture");

        settings.EnableRayTracing = true;
        const GIFrame giNoRayQuery = gi.Prepare(world, settings, true, 1ull, false);
        ok &= Check(giNoRayQuery.EffectiveBackend == DDGIBackendMode::RasterCapture,
                    "RTDDGI with rtRayQuerySupported=false must fall back to RasterCapture");

        settings.ForceRayTracingRasterFallback = true;
        const GIFrame giForcedFallback = gi.Prepare(world, settings, true, 1ull, true);
        ok &= Check(giForcedFallback.EffectiveBackend == DDGIBackendMode::RasterCapture,
                    "RTDDGI with ForceRayTracingRasterFallback=true must fall back to RasterCapture");

        settings.ForceRayTracingRasterFallback = false;
        const GIFrame giActive = gi.Prepare(world, settings, true, 1ull, true);
        ok &= Check(giActive.UpdateScheduled &&
                    giActive.RequestedBackend == DDGIBackendMode::RTDDGI &&
                    giActive.EffectiveBackend == DDGIBackendMode::RTDDGI &&
                    giActive.RaysPerProbe == 128u &&
                    giActive.Diagnostic.find("ddgi_rt_rayquery") != std::string::npos,
                    "RTDDGI with EnableRayTracing=true and RayQuery supported must activate RTDDGI");

        world.DDGIProbeGrid->RaysPerProbe = 512;
        const GIFrame giClampedHigh = gi.Prepare(world, settings, true, 1ull, true);
        ok &= Check(giClampedHigh.RaysPerProbe == 256u, "RTDDGI RaysPerProbe must clamp max to 256");

        world.DDGIProbeGrid->RaysPerProbe = 8;
        const GIFrame giClampedLow = gi.Prepare(world, settings, true, 1ull, true);
        ok &= Check(giClampedLow.RaysPerProbe == 32u, "RTDDGI RaysPerProbe must clamp min to 32");

        // 2. Pass group classification coverage for M47 Wave 2 passes
        ok &= Check(ClassifyRenderPassGroup("RayTracedShadows") == "Shadow" &&
                    ClassifyRenderPassGroup("RTShadowTemporal") == "Shadow" &&
                    ClassifyRenderPassGroup("RayTracedReflections") == "Reflection" &&
                    ClassifyRenderPassGroup("RTReflTemporal") == "Reflection" &&
                    ClassifyRenderPassGroup("RTReflAtrous0") == "Reflection" &&
                    ClassifyRenderPassGroup("DDGIRayTrace") == "GI",
                    "M47 Wave 2 pass group classification must map to Shadow/Reflection/GI cleanly");

        if (ok) {
            std::cout << "[PASS] KiteM47RayTracedEffectsTests CPU contracts passed.\n";
        }
        return ok;
    }

    struct BackendCaptureResult {
        bool Passed = true;
        bool Executed = false;
        std::vector<uint32_t> ShowcasePixels;
    };

    BackendCaptureResult RunBackendGPU(RHI::RHIType backend,
                                       const std::filesystem::path& exportDir) {
        BackendCaptureResult res{};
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
            return res;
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

        const auto& caps = device.GetCapabilities();
        if (!caps.IsRayTracingSupported || !caps.SupportsRayQuery || !caps.SupportsShaderModel66) {
            std::cout << "[WARN] " << tag << ": hardware RayQuery/SM6.6 unsupported; skipping RT effects suite.\n";
            return res;
        }
        res.Executed = true;
        const uint64_t valStart = RHI::GetRHIValidationErrorCount();

        RHISceneRenderer renderer;
        if (!Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) {
            res.Passed = false;
            return res;
        }
        struct RendererGuard {
            RHI::RHIDevice* Dev = nullptr;
            RHISceneRenderer* Ren = nullptr;
            ~RendererGuard() {
                if (Dev) Dev->WaitIdle();
                if (Ren) Ren->Shutdown();
            }
        } renGuard{ &device, &renderer };

        constexpr uint32_t kW = 512u;
        constexpr uint32_t kH = 320u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M47EffectsCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) && dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M47EffectsDep")),
                   std::string(tag) + ": Failed creating render targets")) {
            res.Passed = false;
            return res;
        }

        auto plane = RHI::RHIMesh::CreatePlane(30.0f, 30.0f, 1u, 1u);
        auto planeView = plane ? plane->CaptureView() : nullptr;
        auto cube = RHI::RHIMesh::CreateCube(1.0f);
        auto cubeView = cube ? cube->CaptureView() : nullptr;
        if (!Check(planeView && cubeView, std::string(tag) + ": Failed creating test meshes")) {
            res.Passed = false;
            return res;
        }

        RenderMeshRecord planeRec{};
        planeRec.NativeMesh = plane;
        planeRec.NativeView = planeView;
        RenderMeshRecord cubeRec{};
        cubeRec.NativeMesh = cube;
        cubeRec.NativeView = cubeView;

        auto matteFloor = MakeSolidPBRMaterial("M47MatteFloor", { 0.72f, 0.72f, 0.74f, 1.0f }, 0.85f, 0.0f);
        auto mirrorFloor = MakeSolidPBRMaterial("M47MirrorFloor", { 0.28f, 0.30f, 0.32f, 1.0f }, 0.05f, 0.92f);
        auto roughFloor = MakeSolidPBRMaterial("M47RoughFloor", { 0.28f, 0.30f, 0.32f, 1.0f }, 0.72f, 0.92f);
        auto pillarMat = MakeSolidPBRMaterial("M47Occluder", { 0.45f, 0.48f, 0.54f, 1.0f }, 0.65f, 0.05f);
        auto offscreenGlowMat = MakeSolidPBRMaterial(
            "M47OffscreenGlow", { 1.0f, 0.24f, 0.05f, 1.0f }, 0.35f, 0.0f,
            { 1.0f, 0.24f, 0.05f }, 12.0f);
        auto redBounceMat = MakeSolidPBRMaterial("M47RedBounce", { 0.96f, 0.20f, 0.05f, 1.0f }, 0.80f, 0.0f);
        auto whiteWallMat = MakeSolidPBRMaterial("M47WhiteWall", { 0.90f, 0.90f, 0.90f, 1.0f }, 0.85f, 0.0f);

        auto addBox = [&](RenderWorld& w, uint32_t id, const glm::vec3& pos, const glm::vec3& scale,
                          const TestMaterialPair& mat, bool castShadows = true) {
            RenderMeshInstance inst{};
            inst.EntityID = id;
            inst.StableUUID = id;
            inst.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), pos), scale);
            inst.PrevWorldTransform = inst.WorldTransform;
            inst.CastsShadows = castShadows;
            w.EmplaceMeshInstance(inst, cubeRec, mat.WorldRec);
        };

        auto renderNFrames = [&](const RenderWorld& w, const PerspectiveCamera& cam,
                                 const SceneRenderSettings& s, int count,
                                 std::vector<uint32_t>& outPx, RenderFrameDiagnostics& outDiag) -> bool {
            for (int f = 0; f < count; ++f) {
                renderer.RenderWorldView(w, cam, &col, &dep, s, nullptr, {}, f == 0);
                device.WaitIdle();
                if (!Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": RenderWorldView failed")) {
                    return false;
                }
            }
            outDiag = renderer.GetDiagnostics().GetFrame();
            return Check(ReadbackRGBA8Texture(device, col, outPx), std::string(tag) + ": Readback failed");
        };

        // =========================================================================
        // Suite 1: Hardware RT Shadows (SolarAngularRadius penumbra, local lights,
        //          Forward & VisibilityBuffer routes)
        // =========================================================================
        {
            SceneRenderSettings sShad = Kite::TestSupport::MakeMinimalRenderSettings();
            sShad.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            sShad.EnableBindlessMaterials = true;
            sShad.EnableShadows = true;
            sShad.EnableVirtualShadowMaps = false;
            sShad.EnableRayTracing = true;
            sShad.EnableRTShadows = true;
            sShad.EnableRTReflections = false;
            sShad.SSRBackend = SSRBackendMode::StochasticHiZ;
            sShad.EnableSSR = false;
            sShad.EnableTAA = false;
            sShad.EnableToneMapping = true;
            sShad.ToneMappingMode = 0;
            sShad.Exposure = 1.0f;
            sShad.RTShadowSamplesPerPixel = 2u;

            PerspectiveCamera camShad;
            camShad.SetPerspective(48.0f, float(kW) / float(kH), 0.1f, 500.0f);
            camShad.SetViewMatrix(
                glm::lookAt(glm::vec3(0.6f, 4.2f, 5.8f), glm::vec3(0.6f, 0.0f, 0.4f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.6f, 4.2f, 5.8f));

            auto makeShadowWorld = [&](float solarRadiusRad, bool withLocalLights) {
                RenderWorld w{};
                RenderDirectionalLight dl{};
                dl.Direction = glm::normalize(glm::vec3(-0.75f, 0.55f, -0.35f));
                dl.Color = { 1.0f, 0.97f, 0.92f };
                dl.Intensity = withLocalLights ? 0.35f : 2.2f;
                dl.AmbientIntensity = 0.08f;
                dl.SolarAngularRadius = solarRadiusRad;
                dl.AtmosphereSunLight = false;
                dl.CastsShadows = true;
                w.DirectionalLight = dl;

                RenderMeshInstance fl{};
                fl.EntityID = 10u; fl.StableUUID = 10ull;
                fl.WorldTransform = glm::mat4(1.0f);
                fl.PrevWorldTransform = fl.WorldTransform;
                w.EmplaceMeshInstance(fl, planeRec, matteFloor.WorldRec);

                addBox(w, 11u, { -0.8f, 1.6f, -0.4f }, { 0.42f, 3.2f, 0.42f }, pillarMat);

                if (withLocalLights) {
                    addBox(w, 12u, { 1.9f, 0.8f, -1.0f }, { 0.6f, 1.6f, 0.6f }, pillarMat);

                    RenderPointLight pt{};
                    pt.EntityID = 20u;
                    pt.Position = { 3.1f, 1.4f, -0.9f };
                    pt.Color = { 0.45f, 0.85f, 1.0f };
                    pt.Intensity = 10.0f;
                    pt.Radius = 12.0f;
                    pt.Shadows.CastShadows = true;
                    pt.Shadows.FilterRadius = 2.0f;
                    w.PointLights.push_back(pt);

                    RenderSpotLight sp{};
                    sp.EntityID = 21u;
                    sp.Position = { -2.2f, 3.6f, 1.8f };
                    sp.Direction = glm::normalize(glm::vec3(0.55f, -0.8f, -0.55f));
                    sp.Color = { 1.0f, 0.85f, 0.55f };
                    sp.Intensity = 12.0f;
                    sp.Range = 18.0f;
                    sp.InnerAngle = 14.0f;
                    sp.OuterAngle = 32.0f;
                    sp.Shadows.CastShadows = true;
                    w.SpotLights.push_back(sp);

                    RenderRectLight rc{};
                    rc.EntityID = 22ull;
                    rc.Position = { 0.0f, 3.8f, 2.5f };
                    rc.Direction = glm::normalize(glm::vec3(0.0f, -0.75f, -0.65f));
                    rc.Color = { 0.9f, 0.95f, 1.0f };
                    rc.Intensity = 8.0f;
                    rc.Width = 2.0f;
                    rc.Height = 1.0f;
                    rc.Range = 16.0f;
                    rc.Shadows.CastShadows = true;
                    w.RectLights.push_back(rc);
                }
                return w;
            };

            std::vector<uint32_t> sharpPx, softPx, localPx, visPx;
            RenderFrameDiagnostics sharpDiag{}, softDiag{}, localDiag{}, visDiag{};
            const RenderWorld sharpWorld = makeShadowWorld(glm::radians(0.25f), false);
            const RenderWorld softWorld = makeShadowWorld(glm::radians(7.0f), false);

            res.Passed &= renderNFrames(sharpWorld, camShad, sShad, 4, sharpPx, sharpDiag);
            res.Passed &= renderNFrames(softWorld, camShad, sShad, 4, softPx, softDiag);

            res.Passed &= Check(sharpDiag.RayTracingTelemetry.ShadowPassActive &&
                                ContainsPass(sharpDiag, "RayTracedShadows"),
                                std::string(tag) + ": RayTracedShadows must execute cleanly");

            // Verify umbral core is darker than lit region, and soft penumbra lowers peak step gradient
            if (!sharpPx.empty() && !softPx.empty()) {
                float sharpMinL = 1.0f, softMaxGrad = 0.0f, sharpMaxGrad = 0.0f;
                const uint32_t yRow = kH * 50u / 100u;
                for (uint32_t x = kW * 35u / 100u; x < kW * 85u / 100u; ++x) {
                    sharpMinL = std::min(sharpMinL, Luminance(MeanRectRGB(sharpPx, kW, kH, x, yRow - 2u, x + 2u, yRow + 2u)));
                }
                const float sharpLitL = Luminance(MeanRectRGB(sharpPx, kW, kH, kW * 10u / 100u, yRow - 4u, kW * 22u / 100u, yRow + 4u));
                res.Passed &= Check(sharpLitL > sharpMinL + 0.10f,
                                    std::string(tag) + ": RT shadow umbra must darken occluded floor (lit " +
                                    std::to_string(sharpLitL) + " vs umbra " + std::to_string(sharpMinL) + ")");

                auto maxHorizontalGrad = [&](const std::vector<uint32_t>& px) {
                    float maxGrad = 0.0f;
                    for (uint32_t row = kH * 46u / 100u; row <= kH * 56u / 100u; row += 2u) {
                        for (uint32_t x = kW * 35u / 100u; x + 2u < kW * 85u / 100u; ++x) {
                            const float l0 = Luminance(MeanRectRGB(px, kW, kH, x, row - 1u, x + 1u, row + 2u));
                            const float l1 = Luminance(MeanRectRGB(px, kW, kH, x + 2u, row - 1u, x + 3u, row + 2u));
                            maxGrad = std::max(maxGrad, std::abs(l1 - l0));
                        }
                    }
                    return maxGrad;
                };
                sharpMaxGrad = maxHorizontalGrad(sharpPx);
                softMaxGrad = maxHorizontalGrad(softPx);
                res.Passed &= Check(softMaxGrad < sharpMaxGrad * 0.96f,
                                    std::string(tag) + ": Large SolarAngularRadius must produce softer RT shadow penumbra (" +
                                    std::to_string(softMaxGrad) + " vs sharp " + std::to_string(sharpMaxGrad) + ")");

                if (backend == RHI::RHIType::Direct3D12) {
                    ExportSideBySidePNG(exportDir, "wave2_shadows_sharp_vs_soft.png", kW, kH, sharpPx, softPx);
                }
            }

            // Local Point/Spot/Rect shadows on Forward + VisibilityBuffer routes
            const RenderWorld localWorld = makeShadowWorld(glm::radians(0.53f), true);
            res.Passed &= renderNFrames(localWorld, camShad, sShad, 3, localPx, localDiag);
            res.Passed &= Check(localDiag.RayTracingTelemetry.ShadowPassActive &&
                                ContainsPass(localDiag, "RayTracedShadows"),
                                std::string(tag) + ": Local Point/Spot/Rect RT shadows failed on Forward route");

            SceneRenderSettings sVis = sShad;
            sVis.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            res.Passed &= renderNFrames(localWorld, camShad, sVis, 3, visPx, visDiag);
            res.Passed &= Check(visDiag.RayTracingTelemetry.ShadowPassActive &&
                                ContainsPass(visDiag, "RayTracedShadows") &&
                                visDiag.EffectiveRoute.EffectiveGeometryRoute.find("Visibility") != std::string::npos,
                                std::string(tag) + ": RT Shadows must integrate cleanly on VisibilityBuffer route");
        }

        // =========================================================================
        // Suite 2: Hardware RT Reflections (Off-screen geometry, Hi-Z bypassed,
        //          Roughness cutoff fade, M46 PhysicalAtmosphere Sky miss)
        // =========================================================================
        {
            SceneRenderSettings sBase = Kite::TestSupport::MakeMinimalRenderSettings();
            sBase.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            sBase.EnableBindlessMaterials = true;
            sBase.EnableShadows = false;
            sBase.EnableSkybox = true;
            sBase.EnablePhysicalAtmosphere = true;
            sBase.EnableDynamicSkyIBL = false;
            sBase.EnableSSR = true;
            sBase.SSRStrength = 1.0f;
            sBase.SSRMaxRoughness = 0.45f;
            sBase.EnableTAA = false;
            sBase.EnableToneMapping = true;
            sBase.ToneMappingMode = 0;
            sBase.Exposure = 1.0f;

            // Steeply pitched camera: top frustum ray at z=-5 reaches y <= 0.87m.
            // The glowing red-orange panel at y in [2.0, 5.2] is 100% off-screen above viewport!
            PerspectiveCamera camRefl;
            camRefl.SetPerspective(45.0f, float(kW) / float(kH), 0.1f, 500.0f);
            camRefl.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 3.2f, 3.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 3.2f, 3.0f));

            auto makeReflWorld = [&](bool roughSurface) {
                RenderWorld w{};
                w.Skybox.Authored = true;
                w.Skybox.Enabled = true;
                w.Skybox.Type = static_cast<int>(SkyboxType::PhysicalAtmosphere);
                w.Skybox.SyncWithSun = true;
                w.Skybox.EnvironmentLighting = true;

                RenderDirectionalLight dl{};
                dl.Direction = glm::normalize(glm::vec3(0.25f, 0.72f, 0.65f));
                dl.Color = { 1.0f, 0.98f, 0.94f };
                dl.Intensity = 0.18f;
                dl.AmbientIntensity = 0.03f;
                dl.AtmosphereSunLight = true;
                dl.AtmosphereSunIndex = 0;
                dl.CastsShadows = false;
                w.DirectionalLight = dl;

                RenderMeshInstance fl{};
                fl.EntityID = 30u; fl.StableUUID = 30ull;
                fl.WorldTransform = glm::mat4(1.0f);
                fl.PrevWorldTransform = fl.WorldTransform;
                w.EmplaceMeshInstance(fl, planeRec, roughSurface ? roughFloor.WorldRec : mirrorFloor.WorldRec);

                // Off-screen floating wall purely above viewport top edge!
                addBox(w, 31u, { 0.0f, 3.6f, -5.0f }, { 8.0f, 3.2f, 0.6f }, offscreenGlowMat, false);
                return w;
            };

            const RenderWorld mirrorWorld = makeReflWorld(false);
            const RenderWorld roughWorld = makeReflWorld(true);

            // 2A: StochasticHiZ SSR (cannot see off-screen glowing wall)
            SceneRenderSettings sSSR = sBase;
            sSSR.SSRBackend = SSRBackendMode::StochasticHiZ;
            sSSR.EnableRayTracing = false;
            std::vector<uint32_t> ssrPx, rtReflPx, roughPx;
            RenderFrameDiagnostics ssrDiag{}, rtReflDiag{}, roughDiag{};
            res.Passed &= renderNFrames(mirrorWorld, camRefl, sSSR, 4, ssrPx, ssrDiag);

            // 2B: Hardware RayQuery Reflections (sees off-screen glowing wall + M46 Sky miss, Hi-Z bypassed)
            SceneRenderSettings sRT = sBase;
            sRT.SSRBackend = SSRBackendMode::RTReflection;
            sRT.EnableRayTracing = true;
            sRT.EnableRTReflections = true;
            sRT.EnableRTShadows = false;
            for (int f = 0; f < 4; ++f) {
                PerspectiveCamera panCam;
                panCam.SetPerspective(45.0f, float(kW) / float(kH), 0.1f, 500.0f);
                const float dx = static_cast<float>(f) * 0.015f;
                panCam.SetViewMatrix(
                    glm::lookAt(glm::vec3(dx, 3.2f, 3.0f), glm::vec3(dx, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                    glm::vec3(dx, 3.2f, 3.0f));
                renderer.RenderWorldView(mirrorWorld, panCam, &col, &dep, sRT, nullptr, {}, f == 0);
                device.WaitIdle();
                res.Passed &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": RTReflection render failed");
            }
            rtReflDiag = renderer.GetDiagnostics().GetFrame();
            res.Passed &= Check(ReadbackRGBA8Texture(device, col, rtReflPx), std::string(tag) + ": RTReflection readback failed");

            res.Passed &= Check(rtReflDiag.RayTracingTelemetry.ReflectionPassActive &&
                                ContainsPass(rtReflDiag, "RayTracedReflections") &&
                                ContainsPass(rtReflDiag, "RTReflTemporal") &&
                                ContainsPass(rtReflDiag, "RTReflAtrous0") &&
                                ContainsPass(rtReflDiag, "RTReflApply"),
                                std::string(tag) + ": RayTracedReflections + SVGF + Apply passes must execute");
            res.Passed &= Check(!ContainsPass(rtReflDiag, "HiZGen") && !ContainsPass(rtReflDiag, "SSRCompute"),
                                std::string(tag) + ": RTReflection must bypass HiZGen and SSRCompute");
            res.Passed &= Check(!ContainsFallbackSubstr(rtReflDiag.Fallbacks, "ssr_rt_unavailable"),
                                std::string(tag) + ": Active RTReflection must not report ssr_rt_unavailable");

            const glm::vec3 ssrROI = MeanRectRGB(ssrPx, kW, kH, kW * 30u / 100u, kH * 30u / 100u, kW * 70u / 100u, kH * 75u / 100u);
            const glm::vec3 rtROI = MeanRectRGB(rtReflPx, kW, kH, kW * 30u / 100u, kH * 30u / 100u, kW * 70u / 100u, kH * 75u / 100u);
            res.Passed &= Check(rtROI.r > ssrROI.r + 0.08f && (rtROI.r - rtROI.b) > (ssrROI.r - ssrROI.b) + 0.06f,
                                std::string(tag) + ": Hardware RTReflection must capture off-screen emissive wall vs SSR (" +
                                std::to_string(rtROI.r) + " vs " + std::to_string(ssrROI.r) + ")");

            // 2C: Roughness cutoff (roughness 0.72 > 0.45 must attenuate RT reflection contribution)
            res.Passed &= renderNFrames(roughWorld, camRefl, sRT, 4, roughPx, roughDiag);
            const glm::vec3 roughROI = MeanRectRGB(roughPx, kW, kH, kW * 30u / 100u, kH * 30u / 100u, kW * 70u / 100u, kH * 75u / 100u);
            res.Passed &= Check(roughROI.r < rtROI.r - 0.10f,
                                std::string(tag) + ": Roughness above SSRMaxRoughness must suppress RT reflection (" +
                                std::to_string(roughROI.r) + " vs glossy " + std::to_string(rtROI.r) + ")");

            if (backend == RHI::RHIType::Direct3D12) {
                ExportSideBySidePNG(exportDir, "wave2_reflections_ssr_vs_rt.png", kW, kH, ssrPx, rtReflPx);
            }
        }

        // =========================================================================
        // Suite 3: Hardware RayQuery RT-DDGI (zero raster DDGICapture, M46 ToD shift)
        // =========================================================================
        {
            SceneRenderSettings sDDGI = Kite::TestSupport::MakeMinimalRenderSettings();
            sDDGI.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            sDDGI.EnableBindlessMaterials = true;
            sDDGI.EnableShadows = true;
            sDDGI.EnableVirtualShadowMaps = false;
            sDDGI.EnableSkybox = true;
            sDDGI.EnablePhysicalAtmosphere = true;
            sDDGI.EnableDynamicSkyIBL = false;
            sDDGI.EnableDDGI = true;
            sDDGI.DDGIMaxCascades = 1u;
            sDDGI.DDGIMaxProbesPerFrame = 32u;
            sDDGI.EnableRayTracing = true;
            sDDGI.EnableRTShadows = true;
            sDDGI.EnableRTReflections = false;
            sDDGI.EnableTAA = false;
            sDDGI.EnableToneMapping = true;
            sDDGI.ToneMappingMode = 0;
            sDDGI.Exposure = 1.0f;

            PerspectiveCamera camDDGI;
            camDDGI.SetPerspective(50.0f, float(kW) / float(kH), 0.1f, 500.0f);
            camDDGI.SetViewMatrix(
                glm::lookAt(glm::vec3(0.4f, 1.8f, 3.8f), glm::vec3(0.8f, 1.5f, -3.5f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.4f, 1.8f, 3.8f));

            auto makeDDGIWorld = [&](float sunElDeg, bool enableGrid) {
                RenderWorld w{};
                w.Skybox.Authored = true;
                w.Skybox.Enabled = true;
                w.Skybox.Type = static_cast<int>(SkyboxType::PhysicalAtmosphere);
                w.Skybox.SyncWithSun = true;
                w.Skybox.EnvironmentLighting = true;

                const glm::vec3 sunDir = glm::normalize(glm::vec3(
                    0.80f * std::cos(glm::radians(sunElDeg)),
                    std::sin(glm::radians(sunElDeg)),
                    0.20f));
                RenderDirectionalLight dl{};
                dl.Direction = sunDir;
                dl.Color = { 1.0f, 0.98f, 0.94f };
                dl.Intensity = 2.8f;
                dl.AmbientIntensity = 0.015f; // Tiny ambient so RT-DDGI indirect bounce dominates shadowed wall
                dl.AtmosphereSunLight = true;
                dl.AtmosphereSunIndex = 0;
                dl.CastsShadows = true;
                w.DirectionalLight = dl;
                w.Skybox.SunDirection = glm::vec4(sunDir, 0.0f);

                RenderMeshInstance fl{};
                fl.EntityID = 40u; fl.StableUUID = 40ull;
                fl.WorldTransform = glm::mat4(1.0f);
                fl.PrevWorldTransform = fl.WorldTransform;
                w.EmplaceMeshInstance(fl, planeRec, matteFloor.WorldRec);

                // Sunlit left red-orange wall bouncing light into shadowed back-right white alcove
                addBox(w, 41u, { -2.6f, 2.0f, -0.5f }, { 0.5f, 4.0f, 6.0f }, redBounceMat);
                // Shadowed back-right neutral white target wall under roof + east sun baffle
                addBox(w, 42u, { 1.0f, 2.0f, -3.5f }, { 4.2f, 4.0f, 0.5f }, whiteWallMat);
                addBox(w, 43u, { 1.4f, 4.0f, -1.6f }, { 5.6f, 0.4f, 5.4f }, pillarMat);
                addBox(w, 44u, { 3.5f, 2.0f, -2.5f }, { 0.5f, 4.0f, 3.2f }, pillarMat);

                if (enableGrid) {
                    RenderDDGIProbeGrid grid{};
                    grid.Enabled = true;
                    grid.GridDimensions = { 4, 3, 4 };
                    grid.GridSpacing = { 2.0f, 1.5f, 2.0f };
                    grid.GridOrigin = { -3.0f, 0.4f, -4.0f };
                    grid.EnergyMultiplier = 1.6f;
                    grid.RaysPerProbe = 128;
                    grid.UpdateFraction = 1.0f;
                    grid.MaxProbesPerFrame = 32;
                    grid.Hysteresis = 0.20f;
                    grid.CascadeCount = 1;
                    grid.FollowCamera = false;
                    grid.BackendMode = DDGIBackendMode::RTDDGI;
                    w.DDGIProbeGrid = grid;
                }
                return w;
            };

            SceneRenderSettings sNoGI = sDDGI;
            sNoGI.EnableDDGI = false;
            std::vector<uint32_t> noGiPx, rtNoonPx, rtGoldPx;
            RenderFrameDiagnostics noGiDiag{}, rtNoonDiag{}, rtGoldDiag{};

            res.Passed &= renderNFrames(makeDDGIWorld(50.0f, false), camDDGI, sNoGI, 3, noGiPx, noGiDiag);
            res.Passed &= renderNFrames(makeDDGIWorld(50.0f, true), camDDGI, sDDGI, 5, rtNoonPx, rtNoonDiag);

            res.Passed &= Check(renderer.GetGIFrame().EffectiveBackend == DDGIBackendMode::RTDDGI &&
                                !rtNoonDiag.DDGITelemetry.RTRequestedFallbackActive &&
                                rtNoonDiag.RayTracingTelemetry.DDGIActive &&
                                ContainsPass(rtNoonDiag, "DDGIRayTrace") &&
                                !ContainsPass(rtNoonDiag, "DDGICapture"),
                                std::string(tag) + ": RT-DDGI must execute DDGIRayTrace and bypass raster DDGICapture");

            const glm::vec3 noGiROI = MeanRectRGB(noGiPx, kW, kH, kW * 45u / 100u, kH * 38u / 100u, kW * 75u / 100u, kH * 68u / 100u);
            const glm::vec3 rtNoonROI = MeanRectRGB(rtNoonPx, kW, kH, kW * 45u / 100u, kH * 38u / 100u, kW * 75u / 100u, kH * 68u / 100u);
            res.Passed &= Check(Luminance(rtNoonROI) > Luminance(noGiROI) + 0.03f,
                                std::string(tag) + ": RT-DDGI indirect bounce must illuminate shadowed alcove (" +
                                std::to_string(Luminance(rtNoonROI)) + " vs no-GI " + std::to_string(Luminance(noGiROI)) + ")");

            // Time-of-Day M46 sky & sun shift (50 deg noon -> 4 deg golden hour)
            res.Passed &= renderNFrames(makeDDGIWorld(4.0f, true), camDDGI, sDDGI, 5, rtGoldPx, rtGoldDiag);
            const glm::vec3 rtGoldROI = MeanRectRGB(rtGoldPx, kW, kH, kW * 45u / 100u, kH * 38u / 100u, kW * 75u / 100u, kH * 68u / 100u);
            const float noonRB = rtNoonROI.r / std::max(0.01f, rtNoonROI.b);
            const float goldRB = rtGoldROI.r / std::max(0.01f, rtGoldROI.b);
            res.Passed &= Check(Luminance(rtGoldROI) < Luminance(rtNoonROI) || goldRB > noonRB * 1.10f,
                                std::string(tag) + ": RT-DDGI bounce must respond to M46 ToD sun/sky shift");

            if (backend == RHI::RHIType::Direct3D12) {
                ExportSideBySidePNG(exportDir, "wave2_rtddgi_noon_vs_golden.png", kW, kH, rtNoonPx, rtGoldPx);
            }
        }

        // =========================================================================
        // Suite 4: Non-RT Fallback Parity & Combined M47 Cross-Backend PSNR
        // =========================================================================
        {
            RenderWorld combWorld{};
            combWorld.Skybox.Authored = true;
            combWorld.Skybox.Enabled = true;
            combWorld.Skybox.Type = static_cast<int>(SkyboxType::PhysicalAtmosphere);
            combWorld.Skybox.SyncWithSun = true;
            combWorld.Skybox.EnvironmentLighting = true;

            RenderDirectionalLight dl{};
            dl.Direction = glm::normalize(glm::vec3(-0.55f, 0.72f, 0.42f));
            dl.Color = { 1.0f, 0.97f, 0.92f };
            dl.Intensity = 2.0f;
            dl.AmbientIntensity = 0.08f;
            dl.SolarAngularRadius = glm::radians(2.2f);
            dl.CastsShadows = true;
            combWorld.DirectionalLight = dl;

            RenderMeshInstance fl{};
            fl.EntityID = 50u; fl.StableUUID = 50ull;
            fl.WorldTransform = glm::mat4(1.0f);
            fl.PrevWorldTransform = fl.WorldTransform;
            combWorld.EmplaceMeshInstance(fl, planeRec, mirrorFloor.WorldRec);
            addBox(combWorld, 51u, { -1.2f, 1.5f, -1.5f }, { 0.8f, 3.0f, 0.8f }, redBounceMat);
            addBox(combWorld, 52u, { 1.4f, 1.0f, -2.5f }, { 1.4f, 2.0f, 0.8f }, whiteWallMat);

            RenderDDGIProbeGrid grid{};
            grid.Enabled = true;
            grid.GridDimensions = { 4, 3, 4 };
            grid.GridSpacing = { 2.2f, 1.6f, 2.2f };
            grid.GridOrigin = { -3.3f, 0.4f, -4.4f };
            grid.RaysPerProbe = 96;
            grid.UpdateFraction = 1.0f;
            grid.MaxProbesPerFrame = 24;
            grid.Hysteresis = 0.25f;
            grid.CascadeCount = 1;
            grid.FollowCamera = false;
            grid.BackendMode = DDGIBackendMode::RTDDGI;
            combWorld.DDGIProbeGrid = grid;

            PerspectiveCamera camComb;
            camComb.SetPerspective(48.0f, float(kW) / float(kH), 0.1f, 500.0f);
            camComb.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 2.4f, 5.2f), glm::vec3(0.0f, 0.8f, -1.5f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 2.4f, 5.2f));

            SceneRenderSettings sAllRT = Kite::TestSupport::MakeMinimalRenderSettings();
            sAllRT.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            sAllRT.EnableBindlessMaterials = true;
            sAllRT.EnableShadows = true;
            sAllRT.EnableVirtualShadowMaps = false;
            sAllRT.EnableSkybox = true;
            sAllRT.EnablePhysicalAtmosphere = true;
            sAllRT.EnableSSR = true;
            sAllRT.SSRStrength = 1.0f;
            sAllRT.SSRMaxRoughness = 0.45f;
            sAllRT.SSRBackend = SSRBackendMode::RTReflection;
            sAllRT.EnableDDGI = true;
            sAllRT.DDGIMaxCascades = 1u;
            sAllRT.DDGIMaxProbesPerFrame = 24u;
            sAllRT.EnableRayTracing = true;
            sAllRT.EnableRTShadows = true;
            sAllRT.EnableRTReflections = true;
            sAllRT.EnableTAA = false;
            sAllRT.EnableToneMapping = true;
            sAllRT.ToneMappingMode = 0;

            RenderFrameDiagnostics allRTDiag{};
            res.Passed &= renderNFrames(combWorld, camComb, sAllRT, 4, res.ShowcasePixels, allRTDiag);
            res.Passed &= Check(allRTDiag.RayTracingTelemetry.ShadowPassActive &&
                                allRTDiag.RayTracingTelemetry.ReflectionPassActive &&
                                allRTDiag.RayTracingTelemetry.DDGIActive,
                                std::string(tag) + ": Combined M47 scene must keep Shadows + Reflections + RT-DDGI active together");

            // M47-D1.1: Verify all 5 Viewport RT Debug Views & Entity TLAS exclusion mask
            for (RTDebugViewMode dbgMode : { RTDebugViewMode::ASBounds, RTDebugViewMode::RayHitDist,
                                             RTDebugViewMode::ShadowMask, RTDebugViewMode::Reflections,
                                             RTDebugViewMode::DDGI }) {
                SceneRenderSettings sDbg = sAllRT;
                sDbg.RTDebugView = dbgMode;
                std::vector<uint32_t> dbgPx;
                RenderFrameDiagnostics dbgDiag{};
                res.Passed &= renderNFrames(combWorld, camComb, sDbg, 1, dbgPx, dbgDiag);
                res.Passed &= Check(ContainsPass(dbgDiag, "RTDebugView") && !dbgPx.empty() && dbgPx != res.ShowcasePixels,
                                    std::string(tag) + ": RTDebugView (" + RTDebugViewModeName(dbgMode) + ") must execute cleanly");
            }
            {
                RenderWorld exclWorld = combWorld;
                exclWorld.Meshes.back().RTParticipation = RTParticipationMode::ExcludeFromRT;
                std::vector<uint32_t> exclPx;
                RenderFrameDiagnostics exclDiag{};
                res.Passed &= renderNFrames(exclWorld, camComb, sAllRT, 1, exclPx, exclDiag);
                res.Passed &= Check(exclDiag.RayTracingTelemetry.TLASInstanceCount < allRTDiag.RayTracingTelemetry.TLASInstanceCount,
                                    std::string(tag) + ": ExcludeFromRT entity must omit instance from TLAS");
            }

            SceneRenderSettings sFallback = sAllRT;
            sFallback.ForceRayTracingRasterFallback = true;
            std::vector<uint32_t> fbPx;
            RenderFrameDiagnostics fbDiag{};
            res.Passed &= renderNFrames(combWorld, camComb, sFallback, 3, fbPx, fbDiag);
            res.Passed &= Check(fbDiag.RayTracingTelemetry.FallbackActive &&
                                fbDiag.DDGITelemetry.RTRequestedFallbackActive &&
                                ContainsFallbackSubstr(fbDiag.Fallbacks, "ssr_rt_unavailable"),
                                std::string(tag) + ": ForceRayTracingRasterFallback must engage raster fallbacks cleanly");
        }

        const uint64_t valEnd = RHI::GetRHIValidationErrorCount();
        res.Passed &= Check(valEnd == valStart,
                            std::string(tag) + ": Expected 0 RHI validation errors across M47 Wave 2 suite, got " +
                            std::to_string(valEnd - valStart));
        if (res.Passed) {
            std::cout << "[PASS] " << tag << ": Wave 2 RT Shadows + Reflections + RT-DDGI + Fallback passed with 0 validation errors.\n";
        }
        return res;
    }

    bool RunAllGPU(const std::filesystem::path& exportDir) {
        const BackendCaptureResult dx12 = RunBackendGPU(RHI::RHIType::Direct3D12, exportDir);
        const BackendCaptureResult vk = RunBackendGPU(RHI::RHIType::Vulkan, exportDir);
        bool ok = dx12.Passed && vk.Passed;

        if (ok && dx12.Executed && vk.Executed &&
            !dx12.ShowcasePixels.empty() && dx12.ShowcasePixels.size() == vk.ShowcasePixels.size()) {
            const double psnr = ComputePSNRRGBA8(dx12.ShowcasePixels, vk.ShowcasePixels);
            std::cout << "[INFO] D3D12 vs Vulkan M47 combined RT PSNR: " << psnr << " dB\n";
            ok &= Check(psnr >= 22.0,
                        "Cross-backend D3D12 vs Vulkan combined M47 PSNR below 22 dB threshold: " + std::to_string(psnr));
        }
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool runCPU = true;
    bool runGPU = true;
    std::filesystem::path exportDir;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--cpu-only") {
            runCPU = true;
            runGPU = false;
        } else if (arg == "--gpu") {
            runCPU = false;
            runGPU = true;
        } else if (arg.rfind("--export-dir=", 0) == 0) {
            exportDir = std::filesystem::path(std::string(arg.substr(13)));
        }
    }

    bool ok = true;
    if (runCPU) {
        ok &= RunCPUChecks();
    }
    if (runGPU) {
        ok &= RunAllGPU(exportDir);
    }
    return ok ? 0 : 1;
}
