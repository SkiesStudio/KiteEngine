#include <Kite/ClusteredLightData.hpp>
#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/IESProfile.hpp>
#include <Kite/LightTextureCache.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/LocalShadowSettings.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/ScenePassConstants.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHILight.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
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

    bool ApproxEq(float a, float b, float eps = 1e-3f) {
        return std::abs(a - b) <= eps;
    }

    constexpr const char* kNarrowNadirIES = R"(IESNA:LM-63-2002
[TEST] Wave2 Narrow Nadir Profile
TILT=NONE
1 1000 1.0 5 1 1 2 0.1 0.1 0.1
1.0 1.0 10.0
0 10 25 40 180
0
1000 1000 50 0 0
)";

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

    bool ReadbackRGBA16FTexture(RHI::RHIDevice& device,
                                RHI::RHITexture& tex,
                                std::vector<glm::vec4>& outPixels) {
        if (!tex.IsValid()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t rowAlign = std::max(
            1u,
            device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 8u) + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = bufSize;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M37W2ReadbackRGBA16F";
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

    struct HDRStats {
        double MeanR = 0.0;
        double MeanG = 0.0;
        double MeanB = 0.0;
        double MeanLuma = 0.0;
    };

    HDRStats ComputeHDRStats(const std::vector<glm::vec4>& pixels,
                             uint32_t w,
                             uint32_t x0, uint32_t y0,
                             uint32_t x1, uint32_t y1) {
        HDRStats stats{};
        uint64_t count = 0u;
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x < x1; ++x) {
                const auto& p = pixels[static_cast<size_t>(y) * w + x];
                stats.MeanR += p.r;
                stats.MeanG += p.g;
                stats.MeanB += p.b;
                stats.MeanLuma += 0.2126 * p.r + 0.7152 * p.g + 0.0722 * p.b;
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

    HDRStats ComputePatchAroundPoint(const std::vector<glm::vec4>& pixels,
                                     uint32_t w,
                                     uint32_t h,
                                     const PerspectiveCamera& cam,
                                     const glm::vec3& worldPos,
                                     int halfBoxPx = 6) {
        const glm::vec4 clip = cam.GetViewProjectionMatrixZO() * glm::vec4(worldPos, 1.0f);
        const float invW = (std::abs(clip.w) > 1e-5f) ? (1.0f / clip.w) : 1.0f;
        const float ndcX = clip.x * invW;
        const float ndcY = clip.y * invW;
        const int cx = std::clamp(static_cast<int>((ndcX * 0.5f + 0.5f) * static_cast<float>(w)), halfBoxPx, static_cast<int>(w) - halfBoxPx - 1);
        const int cy = std::clamp(static_cast<int>((0.5f - ndcY * 0.5f) * static_cast<float>(h)), halfBoxPx, static_cast<int>(h) - halfBoxPx - 1);
        return ComputeHDRStats(pixels, w,
                               static_cast<uint32_t>(cx - halfBoxPx), static_cast<uint32_t>(cy - halfBoxPx),
                               static_cast<uint32_t>(cx + halfBoxPx + 1), static_cast<uint32_t>(cy + halfBoxPx + 1));
    }

    bool VerifyHDRFiniteNonNegative(const std::vector<glm::vec4>& pixels, const std::string& label) {
        if (pixels.empty()) return Check(false, label + ": empty HDR readback");
        for (size_t i = 0u; i < pixels.size(); ++i) {
            const auto& p = pixels[i];
            if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b) || !std::isfinite(p.a) ||
                p.r < 0.0f || p.g < 0.0f || p.b < 0.0f) {
                return Check(false, label + ": non-finite or negative HDR pixel at index " + std::to_string(i));
            }
        }
        return true;
    }

    bool RunCPUContractTests() {
        bool ok = true;

        // C37-06 Area Light VSM Soft Shadows & RT Upgrade Seam contracts
        ok &= Check(ResolveEffectiveAreaLightShadowPolicy(AreaLightShadowPolicy::UnshadowedAnalyticLTC, true) ==
                        AreaLightShadowPolicy::UnshadowedAnalyticLTC &&
                    ResolveEffectiveAreaLightShadowPolicy(AreaLightShadowPolicy::VSMSoftArea, true) ==
                        AreaLightShadowPolicy::VSMSoftArea &&
                    ResolveEffectiveAreaLightShadowPolicy(AreaLightShadowPolicy::VSMSoftArea, false) ==
                        AreaLightShadowPolicy::UnshadowedAnalyticLTC &&
                    ResolveEffectiveAreaLightShadowPolicy(AreaLightShadowPolicy::AreaLightRTShadow, true) ==
                        AreaLightShadowPolicy::VSMSoftArea &&
                    ResolveEffectiveAreaLightShadowPolicy(AreaLightShadowPolicy::AreaLightRTShadow, false) ==
                        AreaLightShadowPolicy::UnshadowedAnalyticLTC,
                    "CPU [C37-06]: ResolveEffectiveAreaLightShadowPolicy matrix mismatch");

        ok &= Check(std::string(AreaLightShadowPolicyName(AreaLightShadowPolicy::UnshadowedAnalyticLTC)) == "UnshadowedAnalyticLTC" &&
                    std::string(AreaLightShadowPolicyName(AreaLightShadowPolicy::VSMSoftArea)) == "VSMSoftArea" &&
                    std::string(AreaLightShadowPolicyName(AreaLightShadowPolicy::AreaLightRTShadow)) == "AreaLightRTShadow",
                    "CPU [C37-06]: AreaLightShadowPolicyName mismatch");

        static_assert(sizeof(VSMReceiverConstants) == 256u, "VSMReceiverConstants must be 256 bytes");
        {
            VSMReceiverConstants vsm{};
            vsm.Reserved[0] = { 0.125f, 0.25f, 0.5f, 0.75f };
            VSMResetRectLightViewIndices(vsm);
            for (uint32_t i = 0u; i < kVSMMaxShadowedRectLights; ++i) {
                ok &= Check(VSMGetRectLightViewIndex(vsm, i) == kVSMInvalidPageIndex,
                            "CPU [C37-06]: VSMResetRectLightViewIndices must invalidate slot " + std::to_string(i));
            }
            for (uint32_t i = 0u; i < kVSMMaxShadowedRectLights; ++i) {
                VSMSetRectLightViewIndex(vsm, i, 20u + i);
            }
            for (uint32_t i = 0u; i < kVSMMaxShadowedRectLights; ++i) {
                ok &= Check(VSMGetRectLightViewIndex(vsm, i) == 20u + i,
                            "CPU [C37-06]: VSMSet/GetRectLightViewIndex round-trip failed for slot " + std::to_string(i));
            }
            ok &= Check(ApproxEq(vsm.Reserved[0].x, 0.125f) && ApproxEq(vsm.Reserved[0].w, 0.75f),
                        "CPU [C37-06]: VSMSetRectLightViewIndex must preserve Reserved[0]");
        }

        // Scene YAML round-trip for RectLight ShadowPolicy / Disk / Cookie / ChannelMask
        {
            Scene src;
            auto e1 = src.CreateEntity("RectVSM");
            auto& r1 = e1.AddComponent<RectLightComponent>();
            r1.Shape = AreaLightShape::Disk;
            r1.ShadowPolicy = AreaLightShadowPolicy::VSMSoftArea;
            r1.LightChannelMask = 0x00000019u;
            r1.CookieTexturePath = "cookies/area_softbox.png";

            auto e2 = src.CreateEntity("RectRT");
            auto& r2 = e2.AddComponent<RectLightComponent>();
            r2.Shape = AreaLightShape::Rectangle;
            r2.ShadowPolicy = AreaLightShadowPolicy::AreaLightRTShadow;
            r2.LightChannelMask = 0x000000A5u;

            const std::string yaml = SceneSerializer(&src).SerializeToString();
            Scene dst;
            ok &= Check(SceneSerializer(&dst).DeserializeFromString(yaml),
                        "CPU [C37-06]: SceneSerializer failed round-tripping RectLightComponent");
            if (auto d1 = dst.GetEntityByUUID(e1.GetUUID()); d1 && d1.HasComponent<RectLightComponent>()) {
                const auto& c = d1.GetComponent<RectLightComponent>();
                ok &= Check(c.Shape == AreaLightShape::Disk &&
                            c.ShadowPolicy == AreaLightShadowPolicy::VSMSoftArea &&
                            c.LightChannelMask == 0x00000019u &&
                            c.CookieTexturePath == "cookies/area_softbox.png",
                            "CPU [C37-06]: Disk/VSMSoftArea RectLight YAML round-trip mismatch");
            } else {
                ok &= Check(false, "CPU [C37-06]: missing RectVSM entity after round-trip");
            }
            if (auto d2 = dst.GetEntityByUUID(e2.GetUUID()); d2 && d2.HasComponent<RectLightComponent>()) {
                const auto& c = d2.GetComponent<RectLightComponent>();
                ok &= Check(c.ShadowPolicy == AreaLightShadowPolicy::AreaLightRTShadow &&
                            c.LightChannelMask == 0x000000A5u,
                            "CPU [C37-06]: AreaLightRTShadow RectLight YAML round-trip mismatch");
            } else {
                ok &= Check(false, "CPU [C37-06]: missing RectRT entity after round-trip");
            }
        }

        // C37-07 Stochastic Hi-Z SSR contracts
        static_assert(sizeof(RHISSRConstants) == 512u, "RHISSRConstants must be 512 bytes");
        ok &= Check(sizeof(RHISSRConstants) == 512u, "CPU [C37-07]: RHISSRConstants size == 512");
        {
            SceneRenderSettings defaults{};
            ok &= Check(ApproxEq(defaults.SSRMaxRoughness, 0.45f) &&
                        ApproxEq(defaults.SSRTemporalWeight, 0.88f) &&
                        defaults.SSRBackend == SSRBackendMode::StochasticHiZ &&
                        SSRBackendMode::StochasticHiZ != SSRBackendMode::RTReflection,
                        "CPU [C37-07]: SceneRenderSettings Stochastic SSR defaults mismatch");
        }

        // C37-08 & C37-09 Lighting controls contracts
        static_assert(sizeof(RHI::RHIMultiLightBufferData) == 2560u, "RHIMultiLightBufferData must be 2560 bytes");
        static_assert(sizeof(ClusteredLightRecord) == 96u, "ClusteredLightRecord must be 96 bytes");
        {
            IESProfileData prof{};
            ok &= Check(ParseIESProfileText(kNarrowNadirIES, prof) &&
                        ApproxEq(SampleIESProfileNormalized(prof, 0.0f, 0.0f), 1.0f) &&
                        ApproxEq(SampleIESProfileNormalized(prof, 40.0f, 0.0f), 0.0f),
                        "CPU [C37-08]: IES profile parse/sample mismatch");

            RenderWorld rw{};
            RenderRectLight rc{};
            rc.EntityID = 10u;
            rc.Position = { 0.0f, 4.0f, 0.0f };
            rc.Direction = { 0.0f, -1.0f, 0.0f };
            rc.Up = { 0.0f, 0.0f, -1.0f };
            rc.Width = 2.0f;
            rc.Height = 2.0f;
            rc.Range = 16.0f;
            rc.ShadowPolicy = AreaLightShadowPolicy::VSMSoftArea;
            rc.LightChannelMask = 0x33u;
            rc.CookieBindlessIndex = 7u;
            rw.RectLights.push_back(rc);

            uint32_t globalDir = 0u;
            const auto recs = PackClusteredLightsFromWorld(rw, glm::mat4(1.0f), globalDir);
            ok &= Check(recs.size() == 1u &&
                        recs[0].Meta.x == kClusterLightTypeRect &&
                        recs[0].Meta.y == 0u &&
                        ((recs[0].Meta.z >> 16u) & 0xFFFFu) == 7u &&
                        recs[0].Meta.w == 0x33u,
                        "CPU [C37-06/08/09]: Clustered RectLight packing mismatch");
        }

        if (ok) {
            std::cout << "[PASS] CPU contracts (Area VSM policies/VSMReceiverConstants, Stochastic SSR ABI/defaults, IES/Cookies/LightChannelMask).\n";
        }
        return ok;
    }

    SceneRenderSettings MakeBaseHDRSettings(GeometryVisibilityMode routeMode) {
        SceneRenderSettings s{};
        s.GeometryRouteMode = routeMode;
        s.EnableClusteredLighting = true;
        s.EnableBindlessMaterials = true;
        s.EnableShadows = false;
        s.EnableVirtualShadowMaps = false;
        s.EnableSkybox = false;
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
        s.EnableDDGI = false;
        s.EnableStudioLightLobes = false;
        s.EnableToneMapping = false;
        s.ToneMappingMode = 3; // Linear Bypass
        s.Exposure = 1.0f;
        s.ClearColor = { 0.0f, 0.0f, 0.0f, 1.0f };
        return s;
    }

    void AddMesh(RenderWorld& world,
                 uint32_t entityId,
                 const std::shared_ptr<RHI::RHIMesh>& mesh,
                 const std::shared_ptr<const RHI::RHIMeshView>& view,
                 const std::shared_ptr<RHI::RHIMaterial>& mat,
                 uint64_t matUUID,
                 const glm::mat4& xform,
                 bool castsShadows = false,
                 float emission = 0.0f,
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
        mtRec.Emission = emission;
        world.EmplaceMeshInstance(inst, mRec, mtRec);
    }

    RenderDirectionalLight MakeDisabledSun() {
        RenderDirectionalLight sun{};
        sun.Direction = { 0.0f, 1.0f, 0.0f };
        sun.Color = { 1.0f, 1.0f, 1.0f };
        sun.Intensity = 0.0f;
        sun.AmbientIntensity = 0.0f;
        sun.CastsShadows = false;
        return sun;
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
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping Wave 2 GPU suite.\n";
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

        constexpr uint32_t kW = 192u;
        constexpr uint32_t kH = 192u;
        RHI::RHITexture colHDR, dep;
        auto colHDRDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA16_FLOAT, "M37W2HDR");
        colHDRDesc.Usage = colHDRDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!Check(colHDR.Init(colHDRDesc) &&
                   dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M37W2Dep")),
                   std::string(tag) + ": failed creating 192x192 HDR render targets")) {
            return false;
        }

        auto cubeMesh = RHI::RHIMesh::CreateCube(2.0f);
        auto unitCubeMesh = RHI::RHIMesh::CreateCube(1.0f);
        auto floorMesh = RHI::RHIMesh::CreatePlane(24.0f, 24.0f, 8u, 8u);
        if (!Check(cubeMesh && cubeMesh->IsValid() && unitCubeMesh && unitCubeMesh->IsValid() &&
                   floorMesh && floorMesh->IsValid(),
                   std::string(tag) + ": failed creating test meshes")) {
            return false;
        }
        auto cubeView = cubeMesh->CaptureView();
        auto unitCubeView = unitCubeMesh->CaptureView();
        auto floorView = floorMesh->CaptureView();

        auto makeMat = [](const char* name, const glm::vec4& color, float rough, float metal, float emissive = 0.0f) {
            RHI::RHIMaterialDesc md{};
            md.Name = name;
            md.ShadingModel = RHI::RHIShadingModel::SolidColor;
            md.BaseColor = color;
            md.Roughness = rough;
            md.Metallic = metal;
            if (emissive > 0.0f) {
                md.EmissiveColor = { color.r, color.g, color.b };
                md.EmissiveIntensity = emissive;
            }
            return std::make_shared<RHI::RHIMaterial>(md);
        };

        auto whiteMatte = makeMat("M37W2WhiteMatte", { 1.0f, 1.0f, 1.0f, 1.0f }, 0.9f, 0.0f);
        auto mirrorGloss = makeMat("M37W2MirrorGloss", { 0.85f, 0.85f, 0.85f, 1.0f }, 0.22f, 0.85f);
        auto mirrorRough = makeMat("M37W2MirrorRough", { 0.85f, 0.85f, 0.85f, 1.0f }, 0.85f, 0.85f);
        auto warmEmissive = makeMat("M37W2WarmEmissive", { 1.0f, 0.42f, 0.12f, 1.0f }, 0.9f, 0.0f, 8.0f);

        const uint32_t narrowIESIdx = renderer.GetLightTextureCache().RegisterIESFromText("w2_narrow_nadir", kNarrowNadirIES);
        std::vector<uint8_t> splitCookiePixels(16u * 16u * 4u, 0u);
        for (uint32_t y = 0u; y < 16u; ++y) {
            for (uint32_t x = 0u; x < 16u; ++x) {
                const size_t idx = (static_cast<size_t>(y) * 16u + x) * 4u;
                const uint8_t v = (x >= 8u) ? 255u : 0u;
                splitCookiePixels[idx + 0u] = v;
                splitCookiePixels[idx + 1u] = v;
                splitCookiePixels[idx + 2u] = v;
                splitCookiePixels[idx + 3u] = 255u;
            }
        }
        const uint32_t splitCookieIdx = renderer.GetLightTextureCache().RegisterCookieRGBA8(
            "w2_split_cookie", 16u, 16u, splitCookiePixels.data());
        ok &= Check(narrowIESIdx > 0u && splitCookieIdx > 0u,
                    std::string(tag) + ": LightTextureCache registration returned 0");
        if (!ok) return false;

        auto renderFrames = [&](const RenderWorld& world,
                                const PerspectiveCamera& cam,
                                const SceneRenderSettings& settings,
                                EffectiveGeometryRoute expectedRoute,
                                uint32_t frameCount,
                                const std::string& label,
                                std::vector<glm::vec4>& outPixels) -> bool {
            for (uint32_t f = 0u; f < frameCount; ++f) {
                renderer.RenderWorldView(world, cam, &colHDR, &dep, settings, nullptr, {}, f == 0u);
                device.WaitIdle();
                if (!Check(renderer.WasLastRenderSuccessful(), label + " frame " + std::to_string(f) + ": RenderWorldView failed")) {
                    return false;
                }
            }
            const auto& activeRoute = renderer.GetLastEffectiveViewRoute();
            bool rOk = Check(activeRoute.GeometryRoute == expectedRoute,
                             label + ": unexpected GeometryRoute");
            if (expectedRoute == EffectiveGeometryRoute::VisibilityIndexedIndirect) {
                rOk &= Check(activeRoute.VisibilityBufferActive,
                             label + ": VisibilityBufferActive must be true");
            }
            rOk &= Check(ReadbackRGBA16FTexture(device, colHDR, outPixels), label + ": HDR readback failed");
            rOk &= VerifyHDRFiniteNonNegative(outPixels, label);
            return rOk;
        };

        // ---------------------------------------------------------------------
        // Test 1 (C37-06): Area Light VSM Soft Shadows (Rect/Disk + Penumbra + RT seam)
        // ---------------------------------------------------------------------
        const std::pair<GeometryVisibilityMode, EffectiveGeometryRoute> routes[] = {
            { GeometryVisibilityMode::VisibilityIndexed, EffectiveGeometryRoute::VisibilityIndexedIndirect },
            { GeometryVisibilityMode::CPUForward, EffectiveGeometryRoute::CPUForward }
        };
        for (const auto& [routeMode, expectedRoute] : routes) {
            const std::string routeTag = std::string(tag) +
                (routeMode == GeometryVisibilityMode::CPUForward ? " [CPUForward]" : " [VisIndexedIndirect]");

            SceneRenderSettings vsmSettings = MakeBaseHDRSettings(routeMode);
            vsmSettings.EnableShadows = true;
            vsmSettings.EnableVirtualShadowMaps = true;
            vsmSettings.ForceM23Shadows = false;
            vsmSettings.VSMFilter = VSMFilterMode::SoftPCF;
            vsmSettings.VSMPhysicalPoolBudgetMB = 64u;

            PerspectiveCamera areaCam;
            areaCam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);
            areaCam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 4.2f, 8.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 4.2f, 8.0f));

            auto buildAreaScene = [&](AreaLightShape shape, AreaLightShadowPolicy policy, float width, float height) {
                RenderWorld w{};
                w.Skybox.Authored = true;
                w.Skybox.Enabled = false;
                w.Skybox.EnvironmentLighting = false;
                w.DirectionalLight = MakeDisabledSun();

                AddMesh(w, 101u, floorMesh, floorView, whiteMatte, 8001ull, glm::mat4(1.0f), false);
                AddMesh(w, 102u, cubeMesh, cubeView, whiteMatte, 8001ull,
                        glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 2.5f, 0.0f)), true);

                RenderRectLight rl{};
                rl.EntityID = 201u;
                rl.Position = { 0.0f, 5.5f, 0.0f };
                rl.Direction = { 0.0f, -1.0f, 0.0f };
                rl.Up = { 0.0f, 0.0f, -1.0f };
                rl.Color = { 1.0f, 1.0f, 1.0f };
                rl.Intensity = 30.0f;
                rl.Width = width;
                rl.Height = height;
                rl.Range = 16.0f;
                rl.Shape = shape;
                rl.ShadowPolicy = policy;
                rl.Shadows.CastShadows = true;
                w.RectLights.push_back(rl);
                return w;
            };

            std::vector<glm::vec4> pxCtrl, pxVSM, pxDiskRT, pxWide;
            const RenderWorld wCtrl = buildAreaScene(AreaLightShape::Rectangle, AreaLightShadowPolicy::UnshadowedAnalyticLTC, 2.0f, 2.0f);
            const RenderWorld wVSM = buildAreaScene(AreaLightShape::Rectangle, AreaLightShadowPolicy::VSMSoftArea, 2.0f, 2.0f);
            const RenderWorld wDiskRT = buildAreaScene(AreaLightShape::Disk, AreaLightShadowPolicy::AreaLightRTShadow, 2.0f, 2.0f);
            const RenderWorld wWide = buildAreaScene(AreaLightShape::Rectangle, AreaLightShadowPolicy::VSMSoftArea, 3.6f, 3.6f);

            if (renderFrames(wCtrl, areaCam, vsmSettings, expectedRoute, 2u, routeTag + " C37-06 Control", pxCtrl) &&
                renderFrames(wVSM, areaCam, vsmSettings, expectedRoute, 3u, routeTag + " C37-06 VSMSoftArea", pxVSM)) {
                const auto vsmTele = renderer.GetVSMTelemetryForView(0ull);
                ok &= Check(vsmTele.Active && vsmTele.ActiveLocalVSMViews >= 1u,
                            routeTag + " C37-06: expected ActiveLocalVSMViews >= 1 (got " +
                            std::to_string(vsmTele.ActiveLocalVSMViews) + ")");

                const auto ctrlShadow = ComputePatchAroundPoint(pxCtrl, kW, kH, areaCam, glm::vec3(0.0f, 0.0f, 0.0f), 6);
                const auto vsmShadow = ComputePatchAroundPoint(pxVSM, kW, kH, areaCam, glm::vec3(0.0f, 0.0f, 0.0f), 6);
                const auto vsmLit = ComputePatchAroundPoint(pxVSM, kW, kH, areaCam, glm::vec3(3.8f, 0.0f, 0.0f), 6);

                ok &= Check(ctrlShadow.MeanLuma > 0.05 &&
                            vsmShadow.MeanLuma < ctrlShadow.MeanLuma * 0.55 &&
                            vsmLit.MeanLuma > std::max(vsmShadow.MeanLuma, 1e-4) * 2.0,
                            routeTag + " C37-06 Rect VSMSoftArea occlusion/contrast failed (ctrl=" +
                            std::to_string(ctrlShadow.MeanLuma) + ", vsmShadow=" + std::to_string(vsmShadow.MeanLuma) +
                            ", vsmLit=" + std::to_string(vsmLit.MeanLuma) + ")");

                if (renderFrames(wDiskRT, areaCam, vsmSettings, expectedRoute, 3u, routeTag + " C37-06 DiskRTFallback", pxDiskRT)) {
                    const auto diskTele = renderer.GetVSMTelemetryForView(0ull);
                    const auto diskShadow = ComputePatchAroundPoint(pxDiskRT, kW, kH, areaCam, glm::vec3(0.0f, 0.0f, 0.0f), 6);
                    ok &= Check(diskTele.ActiveLocalVSMViews >= 1u &&
                                diskShadow.MeanLuma < ctrlShadow.MeanLuma * 0.60,
                                routeTag + " C37-06 Disk + AreaLightRTShadow fallback failed (ctrl=" +
                                std::to_string(ctrlShadow.MeanLuma) + ", diskShadow=" + std::to_string(diskShadow.MeanLuma) + ")");
                } else {
                    ok = false;
                }

                if (renderFrames(wWide, areaCam, vsmSettings, expectedRoute, 2u, routeTag + " C37-06 WideEmitter", pxWide)) {
                    const auto wideLit = ComputePatchAroundPoint(pxWide, kW, kH, areaCam, glm::vec3(3.8f, 0.0f, 0.0f), 6);
                    ok &= Check(wideLit.MeanLuma > 0.05,
                                routeTag + " C37-06 WideEmitter unoccluded floor must stay lit");
                } else {
                    ok = false;
                }
            } else {
                ok = false;
            }
        }

        // ---------------------------------------------------------------------
        // Test 2 (C37-07): Roughness-Aware Stochastic Hi-Z SSR + Denoiser
        // ---------------------------------------------------------------------
        for (const auto& [routeMode, expectedRoute] : routes) {
            const std::string routeTag = std::string(tag) +
                (routeMode == GeometryVisibilityMode::CPUForward ? " [CPUForward]" : " [VisIndexedIndirect]");

            PerspectiveCamera ssrCam;
            ssrCam.SetPerspective(60.0f, 1.0f, 0.1f, 100.0f);
            ssrCam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 1.8f, 3.8f), glm::vec3(0.0f, 0.6f, -2.5f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 1.8f, 3.8f));

            auto buildSSRWorld = [&](const std::shared_ptr<RHI::RHIMaterial>& floorMaterial) {
                RenderWorld w{};
                w.Skybox.Authored = true;
                w.Skybox.Enabled = false;
                w.Skybox.EnvironmentLighting = false;
                w.DirectionalLight = MakeDisabledSun();

                AddMesh(w, 301u, floorMesh, floorView, floorMaterial,
                        floorMaterial == mirrorGloss ? 8101ull : 8102ull, glm::mat4(1.0f), false);
                AddMesh(w, 302u, unitCubeMesh, unitCubeView, warmEmissive, 8103ull,
                        glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 2.0f, -3.5f)),
                                   glm::vec3(10.0f, 4.0f, 0.4f)),
                        false, 8.0f);
                return w;
            };

            const RenderWorld wGloss = buildSSRWorld(mirrorGloss);
            const RenderWorld wRough = buildSSRWorld(mirrorRough);

            SceneRenderSettings ssrOffSettings = MakeBaseHDRSettings(routeMode);
            ssrOffSettings.EnableSSR = false;

            SceneRenderSettings ssrOnSettings = MakeBaseHDRSettings(routeMode);
            ssrOnSettings.EnableSSR = true;
            ssrOnSettings.SSRStrength = 1.0f;
            ssrOnSettings.SSRMaxRoughness = 0.45f;
            ssrOnSettings.SSRTemporalWeight = 0.88f;
            ssrOnSettings.SSRMaxSteps = 64u;
            ssrOnSettings.SSRLengthPixels = 96.0f;
            ssrOnSettings.SSRBackend = SSRBackendMode::StochasticHiZ;

            std::vector<glm::vec4> pxOff, pxOn, pxRough;
            if (renderFrames(wGloss, ssrCam, ssrOffSettings, expectedRoute, 1u, routeTag + " C37-07 SSR Off", pxOff) &&
                renderFrames(wGloss, ssrCam, ssrOnSettings, expectedRoute, 6u, routeTag + " C37-07 StochasticSSR", pxOn)) {
                const auto offFloor = ComputePatchAroundPoint(pxOff, kW, kH, ssrCam, glm::vec3(0.0f, 0.0f, 0.0f), 10);
                const auto onFloor = ComputePatchAroundPoint(pxOn, kW, kH, ssrCam, glm::vec3(0.0f, 0.0f, 0.0f), 10);
                ok &= Check(onFloor.MeanR > offFloor.MeanR + 0.04 &&
                            onFloor.MeanLuma > offFloor.MeanLuma + 0.02,
                            routeTag + " C37-07 glossy floor must receive warm SSR energy (offR=" +
                            std::to_string(offFloor.MeanR) + ", onR=" + std::to_string(onFloor.MeanR) +
                            ", offLuma=" + std::to_string(offFloor.MeanLuma) + ", onLuma=" + std::to_string(onFloor.MeanLuma) + ")");

                if (renderFrames(wRough, ssrCam, ssrOnSettings, expectedRoute, 2u, routeTag + " C37-07 RoughCutoff", pxRough)) {
                    const auto roughFloor = ComputePatchAroundPoint(pxRough, kW, kH, ssrCam, glm::vec3(0.0f, 0.0f, 0.0f), 10);
                    ok &= Check(roughFloor.MeanR < onFloor.MeanR * 0.45,
                                routeTag + " C37-07 rough floor (>0.45) must suppress SSR (glossR=" +
                                std::to_string(onFloor.MeanR) + ", roughR=" + std::to_string(roughFloor.MeanR) + ")");
                } else {
                    ok = false;
                }

                SceneRenderSettings ssrRTSettings = ssrOnSettings;
                ssrRTSettings.SSRBackend = SSRBackendMode::RTReflection;
                std::vector<glm::vec4> pxRT;
                if (renderFrames(wGloss, ssrCam, ssrRTSettings, expectedRoute, 2u, routeTag + " C37-07 RTReflectionSeam", pxRT)) {
                    const auto& fallbacks = renderer.GetDiagnostics().GetFrame().Fallbacks;
                    const bool sawFallback = std::any_of(fallbacks.begin(), fallbacks.end(), [](const std::string& msg) {
                        return msg.find("ssr_rt_unavailable:fallback_stochastic_hiz") != std::string::npos;
                    });
                    ok &= Check(sawFallback, routeTag + " C37-07: SSRBackendMode::RTReflection must record ssr_rt_unavailable fallback");
                } else {
                    ok = false;
                }
            } else {
                ok = false;
            }
        }

        // ---------------------------------------------------------------------
        // Test 3 (C37-08 & C37-09): Combined IES + Cookie + LightChannelMask Smoke
        // ---------------------------------------------------------------------
        for (const auto& [routeMode, expectedRoute] : routes) {
            const std::string routeTag = std::string(tag) +
                (routeMode == GeometryVisibilityMode::CPUForward ? " [CPUForward]" : " [VisIndexedIndirect]");
            SceneRenderSettings settings = MakeBaseHDRSettings(routeMode);

            PerspectiveCamera boxCam;
            boxCam.SetPerspective(60.0f, 1.0f, 0.1f, 100.0f);
            boxCam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 0.0f, 4.5f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 0.0f, 4.5f));
            {
                RenderWorld w{};
                w.Skybox.Authored = true;
                w.Skybox.Enabled = false;
                w.Skybox.EnvironmentLighting = false;
                w.DirectionalLight = MakeDisabledSun();

                AddMesh(w, 401u, cubeMesh, cubeView, whiteMatte, 8001ull,
                        glm::translate(glm::mat4(1.0f), glm::vec3(-1.2f, 0.0f, 0.0f)), false, 0.0f, 0x1u);
                AddMesh(w, 402u, cubeMesh, cubeView, whiteMatte, 8001ull,
                        glm::translate(glm::mat4(1.0f), glm::vec3(+1.2f, 0.0f, 0.0f)), false, 0.0f, 0x2u);

                RenderPointLight redPt{};
                redPt.EntityID = 501u;
                redPt.Position = { -1.2f, 0.0f, 3.0f };
                redPt.Color = { 1.0f, 0.0f, 0.0f };
                redPt.Intensity = 12.0f;
                redPt.Radius = 15.0f;
                redPt.LightChannelMask = 0x1u;
                w.PointLights.push_back(redPt);

                RenderPointLight bluePt{};
                bluePt.EntityID = 502u;
                bluePt.Position = { +1.2f, 0.0f, 3.0f };
                bluePt.Color = { 0.0f, 0.0f, 1.0f };
                bluePt.Intensity = 12.0f;
                bluePt.Radius = 15.0f;
                bluePt.LightChannelMask = 0x2u;
                w.PointLights.push_back(bluePt);

                std::vector<glm::vec4> px;
                if (renderFrames(w, boxCam, settings, expectedRoute, 1u, routeTag + " C37-09 Channels", px)) {
                    const auto leftStats = ComputePatchAroundPoint(px, kW, kH, boxCam, glm::vec3(-1.2f, 0.0f, 1.0f), 10);
                    const auto rightStats = ComputePatchAroundPoint(px, kW, kH, boxCam, glm::vec3(+1.2f, 0.0f, 1.0f), 10);
                    ok &= Check(leftStats.MeanR > 0.05 && leftStats.MeanR > leftStats.MeanB * 5.0 &&
                                rightStats.MeanB > 0.05 && rightStats.MeanB > rightStats.MeanR * 5.0,
                                routeTag + " C37-09 channel isolation failed");
                } else {
                    ok = false;
                }
            }

            PerspectiveCamera floorCam;
            floorCam.SetPerspective(90.0f, 1.0f, 0.1f, 100.0f);
            floorCam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 6.0f, 0.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f)),
                glm::vec3(0.0f, 6.0f, 0.0f));
            {
                RenderWorld w{};
                w.Skybox.Authored = true;
                w.Skybox.Enabled = false;
                w.Skybox.EnvironmentLighting = false;
                w.DirectionalLight = MakeDisabledSun();
                AddMesh(w, 403u, floorMesh, floorView, whiteMatte, 8001ull, glm::mat4(1.0f));

                RenderSpotLight sp{};
                sp.EntityID = 503u;
                sp.Position = { 0.0f, 3.0f, 0.0f };
                sp.Direction = { 0.0f, -1.0f, 0.0f };
                sp.InnerAngle = 60.0f;
                sp.OuterAngle = 70.0f;
                sp.Range = 15.0f;
                sp.Intensity = 20.0f;
                sp.Color = { 1.0f, 1.0f, 1.0f };
                sp.IESBindlessIndex = narrowIESIdx;
                sp.CookieBindlessIndex = splitCookieIdx;
                w.SpotLights.push_back(sp);

                std::vector<glm::vec4> px;
                if (renderFrames(w, floorCam, settings, expectedRoute, 1u, routeTag + " C37-08 IES+Cookie", px)) {
                    const auto rightCenter = ComputePatchAroundPoint(px, kW, kH, floorCam, glm::vec3(+0.25f, 0.0f, 0.0f), 4);
                    const auto leftDark = ComputePatchAroundPoint(px, kW, kH, floorCam, glm::vec3(-1.5f, 0.0f, 0.0f), 6);
                    const auto farOffAxis = ComputePatchAroundPoint(px, kW, kH, floorCam, glm::vec3(+3.5f, 0.0f, 0.0f), 6);
                    ok &= Check(rightCenter.MeanLuma > 0.05 &&
                                rightCenter.MeanLuma > std::max(leftDark.MeanLuma, 1e-4) * 4.0 &&
                                rightCenter.MeanLuma > std::max(farOffAxis.MeanLuma, 1e-4) * 3.0,
                                routeTag + " C37-08 combined IES+Cookie failed (center=" +
                                std::to_string(rightCenter.MeanLuma) + ", leftDark=" + std::to_string(leftDark.MeanLuma) +
                                ", farOff=" + std::to_string(farOffAxis.MeanLuma) + ")");
                } else {
                    ok = false;
                }
            }
        }

        device.WaitIdle();
        renderer.Shutdown();

        const uint64_t valEnd = RHI::GetRHIValidationErrorCount();
        ok &= Check(valEnd == valStart,
                    std::string(tag) + ": RHI validation errors detected (" + std::to_string(valEnd - valStart) + ")");
        if (ok) {
            std::cout << "[PASS] " << tag << ": Wave 2 (Area VSM soft shadows, Stochastic Hi-Z SSR + Denoiser, IES, Cookies, LightChannelMask) passed with 0 validation errors.\n";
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
    ok &= RunCPUContractTests();
    ok &= RunBackendSuite(RHI::RHIType::Direct3D12);
    ok &= RunBackendSuite(RHI::RHIType::Vulkan);

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteAreaShadowSSRAndLightingControlsTests FAILED\n";
        return 1;
    }
    std::cout << "KiteAreaShadowSSRAndLightingControlsTests PASSED\n";
    return 0;
}
