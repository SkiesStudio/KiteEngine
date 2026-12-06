#include <Kite/AnimationComponents.hpp>
#include <Kite/ClusteredLightData.hpp>
#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/IESProfile.hpp>
#include <Kite/LightTextureCache.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/LightingService.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SceneSerializer.hpp>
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
[TEST] Narrow Downward Spot Profile
TILT=NONE
1 1000 1.0 5 1 1 2 0.1 0.1 0.1
1.0 1.0 10.0
0 10 25 40 180
0
1000 1000 50 0 0
)";

    constexpr const char* kTiltIncludeIES = R"(IESNA:LM-63-1995
[TEST] TILT INCLUDE Profile
TILT=INCLUDE
1
2
0 90
1.0 0.5
1 500 1.0 3 1 1 1 0.0 0.0 0.0
1.0 1.0 5.0
0 45 90
0
500 250 0
)";

    constexpr const char* kQuadSymmetryIES = R"(IESNA:LM-63-2002
TILT=NONE
1 400 1.0 2 3 1 2 0 0 0
1.0 1.0 1.0
0 90
0 45 90
100 100
400 200
100 100
)";

    constexpr const char* kHalfSymmetryIES = R"(IESNA:LM-63-2002
TILT=NONE
1 400 1.0 2 3 1 2 0 0 0
1.0 1.0 1.0
0 90
0 90 180
100 100
400 200
100 100
)";

    constexpr const char* kFullAsymmetricIES = R"(IESNA:LM-63-2002
TILT=NONE
1 800 1.0 2 5 1 2 0 0 0
1.0 1.0 1.0
0 90
0 90 180 270 360
200 200
800 400
200 200
100 50
200 200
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
        rbDesc.DebugName = "M37C21ReadbackRGBA16F";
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

        // 1. Struct ABI alignment checks
        static_assert(sizeof(RHI::RHIMultiLightBufferData) == 2560u, "RHIMultiLightBufferData must be 2560 bytes");
        static_assert(sizeof(ClusteredLightRecord) == 96u, "ClusteredLightRecord must be 96 bytes");
        static_assert(sizeof(GPUInstanceData) == 256u, "GPUInstanceData must be 256 bytes");
        ok &= Check(sizeof(RHI::RHIMultiLightBufferData) == 2560u, "CPU: RHIMultiLightBufferData size == 2560");
        ok &= Check(sizeof(ClusteredLightRecord) == 96u, "CPU: ClusteredLightRecord size == 96");
        ok &= Check(sizeof(GPUInstanceData) == 256u, "CPU: GPUInstanceData size == 256");

        // 2. IES Parser & Sampling & Baking tests
        {
            IESProfileData prof{};
            std::string err;
            ok &= Check(ParseIESProfileText(kNarrowNadirIES, prof, &err), "CPU: ParseIESProfileText(TILT=NONE) failed: " + err);
            ok &= Check(prof.VerticalCount == 5u && prof.HorizontalCount == 1u && prof.PhotometricType == 1u,
                        "CPU: TILT=NONE metadata mismatch");
            ok &= Check(ApproxEq(prof.PeakCandela, 1000.0f, 1e-2f), "CPU: PeakCandela == 1000");
            ok &= Check(ApproxEq(SampleIESProfileNormalized(prof, 0.0f, 0.0f), 1.0f), "CPU: nadir sample == 1.0");
            ok &= Check(ApproxEq(SampleIESProfileNormalized(prof, 40.0f, 0.0f), 0.0f), "CPU: 40 deg sample == 0.0");
            ok &= Check(ApproxEq(SampleIESProfileNormalized(prof, 25.0f, 180.0f), 0.05f, 1e-2f),
                        "CPU: isotropic azimuth invariance");

            std::vector<uint16_t> baked;
            ok &= Check(BakeIESProfileToRGBA16F(prof, 64u, 16u, baked), "CPU: BakeIESProfileToRGBA16F failed");
            ok &= Check(baked.size() == 64u * 16u * 4u, "CPU: baked IES size mismatch");
            bool allFinite = true;
            for (uint16_t h : baked) {
                const float v = HalfToFloat(h);
                if (!std::isfinite(v) || v < 0.0f || v > 1.001f) {
                    allFinite = false;
                    break;
                }
            }
            ok &= Check(allFinite, "CPU: baked IES half-floats must be finite in [0, 1]");
            ok &= Check(HalfToFloat(baked[0]) > 0.9f, "CPU: baked IES nadir texel must be near 1.0");
            ok &= Check(HalfToFloat(baked[(63u) * 4u]) < 0.05f, "CPU: baked IES zenith texel must be near 0.0");
        }
        {
            IESProfileData tiltProf{};
            std::string err;
            ok &= Check(ParseIESProfileText(kTiltIncludeIES, tiltProf, &err),
                        "CPU: ParseIESProfileText(TILT=INCLUDE) failed: " + err);
            ok &= Check(tiltProf.VerticalCount == 3u && tiltProf.HorizontalCount == 1u && ApproxEq(tiltProf.PeakCandela, 500.0f, 1e-2f),
                        "CPU: TILT=INCLUDE count/peak mismatch");
            ok &= Check(ApproxEq(SampleIESProfileNormalized(tiltProf, 45.0f, 0.0f), 0.5f, 1e-2f),
                        "CPU: TILT=INCLUDE midpoint sample == 0.5");
        }
        {
            IESProfileData qProf{};
            ok &= Check(ParseIESProfileText(kQuadSymmetryIES, qProf), "CPU: ParseIES quad symmetry failed");
            const float a45 = SampleIESProfileNormalized(qProf, 0.0f, 45.0f);
            ok &= Check(ApproxEq(a45, 1.0f, 1e-2f), "CPU: quad 45 deg peak == 1.0");
            ok &= Check(ApproxEq(SampleIESProfileNormalized(qProf, 0.0f, 135.0f), a45, 1e-2f) &&
                        ApproxEq(SampleIESProfileNormalized(qProf, 0.0f, 225.0f), a45, 1e-2f) &&
                        ApproxEq(SampleIESProfileNormalized(qProf, 0.0f, 315.0f), a45, 1e-2f),
                        "CPU: 0..90 quadrant symmetry folding mismatch");

            IESProfileData hProf{};
            ok &= Check(ParseIESProfileText(kHalfSymmetryIES, hProf), "CPU: ParseIES half symmetry failed");
            ok &= Check(ApproxEq(SampleIESProfileNormalized(hProf, 0.0f, 90.0f), 1.0f, 1e-2f) &&
                        ApproxEq(SampleIESProfileNormalized(hProf, 0.0f, 270.0f), 1.0f, 1e-2f),
                        "CPU: 0..180 half symmetry folding mismatch");

            IESProfileData fProf{};
            ok &= Check(ParseIESProfileText(kFullAsymmetricIES, fProf), "CPU: ParseIES full 0..360 failed");
            const float f90 = SampleIESProfileNormalized(fProf, 0.0f, 90.0f);
            const float f270 = SampleIESProfileNormalized(fProf, 0.0f, 270.0f);
            ok &= Check(ApproxEq(f90, 1.0f, 1e-2f) && ApproxEq(f270, 0.125f, 1e-2f),
                        "CPU: 0..360 asymmetry must distinguish 90 from 270 deg");
        }
        {
            IESProfileData bad{};
            std::string err;
            ok &= Check(!ParseIESProfileText("", bad, &err) && !err.empty(), "CPU: empty IES must fail");
            err.clear();
            ok &= Check(!ParseIESProfileText("IESNA:LM-63-2002\n1 100 1 1 1 1 2 0 0 0\n1 1 1\n0\n0\n100\n", bad, &err) && !err.empty(),
                        "CPU: IES missing TILT= must fail");
            err.clear();
            ok &= Check(!ParseIESProfileText("IESNA:LM-63-2002\nTILT=NONE\n1 0 1 2 1 1 2 0 0 0\n1 1 1\n0 90\n0\n0 0\n", bad, &err) && !err.empty(),
                        "CPU: IES zero peak candela must fail");
            err.clear();
            ok &= Check(!ParseIESProfileText("IESNA:LM-63-2002\nTILT=NONE\n1 100 1 3 1 1 2 0 0 0\n1 1 1\n0 45 90\n0\n100 50\n", bad, &err) && !err.empty(),
                        "CPU: truncated IES candela table must fail");
        }

        // 3. LightingService & ClusteredLightData packing checks
        {
            RenderWorld rw{};
            RenderDirectionalLight sun{};
            sun.Direction = { 0.0f, 1.0f, 0.0f };
            sun.LightChannelMask = 0x11u;
            sun.CookieTexturePath = "c_sun";
            sun.CookieScale = 12.0f;
            rw.DirectionalLight = sun;

            RenderDirectionalLight addDir{};
            addDir.Direction = { 0.0f, 1.0f, 0.0f };
            addDir.LightChannelMask = 0x22u;
            addDir.CookieTexturePath = "c_addir";
            addDir.CookieScale = 7.5f;
            rw.AdditionalDirectionalLights.push_back(addDir);

            RenderPointLight pt{};
            pt.Position = { 1.0f, 2.0f, 3.0f };
            pt.LightChannelMask = 0x44u;
            pt.IESProfilePath = "ies_pt";
            rw.PointLights.push_back(pt);

            RenderSpotLight sp{};
            sp.Position = { -1.0f, 2.0f, 3.0f };
            sp.LightChannelMask = 0x88u;
            sp.IESProfilePath = "ies_sp";
            sp.CookieTexturePath = "c_sp";
            rw.SpotLights.push_back(sp);

            RenderRectLight rc{};
            rc.Position = { 0.0f, 3.0f, 0.0f };
            rc.LightChannelMask = 0x101u;
            rc.CookieTexturePath = "c_rc";
            rw.RectLights.push_back(rc);

            const LightProfileResolver resolver{
                [](void*, const std::string& path) -> uint32_t {
                    if (path == "ies_pt") return 20u;
                    if (path == "ies_sp") return 21u;
                    return 0u;
                },
                [](void*, const std::string& path) -> uint32_t {
                    if (path == "c_sun") return 10u;
                    if (path == "c_addir") return 11u;
                    if (path == "c_sp") return 22u;
                    if (path == "c_rc") return 23u;
                    return 0u;
                },
                nullptr
            };

            LightingService svc;
            SceneRenderSettings settings{};
            const LightingFrame frame = svc.BuildFrame(rw, settings, {}, &resolver);
            ok &= Check(frame.Sun.LightChannelMask == 0x11u && frame.Sun.CookieBindlessIndex == 10u && ApproxEq(frame.Sun.CookieScale, 12.0f),
                        "CPU: LightingFrame Sun channel/cookie mismatch");
            ok &= Check(frame.PointCount == 2u &&
                        frame.PointLights[0].Directional &&
                        frame.PointLights[0].LightChannelMask == 0x22u &&
                        frame.PointLights[0].CookieBindlessIndex == 11u &&
                        ApproxEq(frame.PointLights[0].CookieScale, 7.5f),
                        "CPU: LightingFrame AdditionalDirectional channel/cookie mismatch");
            ok &= Check(frame.PointLights[1].LightChannelMask == 0x44u &&
                        frame.PointLights[1].IESBindlessIndex == 20u,
                        "CPU: LightingFrame Point channel/IES mismatch");
            ok &= Check(frame.SpotCount == 1u &&
                        frame.SpotLights[0].LightChannelMask == 0x88u &&
                        frame.SpotLights[0].IESBindlessIndex == 21u &&
                        frame.SpotLights[0].CookieBindlessIndex == 22u,
                        "CPU: LightingFrame Spot channel/IES/cookie mismatch");
            ok &= Check(frame.RectCount == 1u &&
                        frame.RectLights[0].LightChannelMask == 0x101u &&
                        frame.RectLights[0].CookieBindlessIndex == 23u,
                        "CPU: LightingFrame Rect channel/cookie mismatch");

            uint32_t globalDirCount = 0u;
            const auto clustered = PackClusteredLightsFromWorld(rw, glm::mat4(1.0f), globalDirCount, kClusterMaxLights, &resolver);
            ok &= Check(globalDirCount == 1u && clustered.size() == 4u,
                        "CPU: PackClusteredLightsFromWorld count mismatch");
            bool sawDir = false, sawPt = false, sawSp = false, sawRc = false;
            for (const auto& r : clustered) {
                if (r.Meta.x == kClusterLightTypeDirectional) {
                    sawDir = true;
                    ok &= Check(r.Meta.w == 0x22u && ((r.Meta.z >> 16u) & 0xFFFFu) == 11u && ApproxEq(r.ColorAndParam0.w, 7.5f),
                                "CPU: Clustered Directional LightRecord mismatch");
                } else if (r.Meta.x == kClusterLightTypePoint) {
                    sawPt = true;
                    ok &= Check(r.Meta.w == 0x44u && (r.Meta.z & 0xFFFFu) == 20u,
                                "CPU: Clustered Point LightRecord mismatch");
                } else if (r.Meta.x == kClusterLightTypeSpot) {
                    sawSp = true;
                    ok &= Check(r.Meta.w == 0x88u && (r.Meta.z & 0xFFFFu) == 21u && ((r.Meta.z >> 16u) & 0xFFFFu) == 22u,
                                "CPU: Clustered Spot LightRecord mismatch");
                } else if (r.Meta.x == kClusterLightTypeRect) {
                    sawRc = true;
                    ok &= Check(r.Meta.w == 0x101u && ((r.Meta.z >> 16u) & 0xFFFFu) == 23u,
                                "CPU: Clustered Rect LightRecord mismatch");
                }
            }
            ok &= Check(sawDir && sawPt && sawSp && sawRc, "CPU: missing clustered light type");
        }

        // 4. Scene YAML round-trip checks
        {
            Scene srcScene;
            auto eDir = srcScene.CreateEntity("DirLight");
            auto& dlc = eDir.AddComponent<DirectionalLightComponent>();
            dlc.LightChannelMask = 0x00000015u;
            dlc.CookieTexturePath = "cookies/sun_clouds.png";
            dlc.CookieScale = 42.5f;

            auto ePt = srcScene.CreateEntity("PointLight");
            auto& plc = ePt.AddComponent<PointLightComponent>();
            plc.LightChannelMask = 0x0000002Au;
            plc.IESProfilePath = "ies/narrow_downlight.ies";

            auto eSp = srcScene.CreateEntity("SpotLight");
            auto& slc = eSp.AddComponent<SpotLightComponent>();
            slc.LightChannelMask = 0x000000C3u;
            slc.IESProfilePath = "ies/spot_theater.ies";
            slc.CookieTexturePath = "cookies/window_gobo.png";

            auto eRc = srcScene.CreateEntity("RectLight");
            auto& rlc = eRc.AddComponent<RectLightComponent>();
            rlc.LightChannelMask = 0x80000007u;
            rlc.CookieTexturePath = "cookies/softbox_grid.png";

            auto eMesh = srcScene.CreateEntity("ReceiverMesh");
            auto& mi = eMesh.AddComponent<MeshInstance3D>();
            mi.LightChannelMask = 0x12345678u;

            auto eSkel = srcScene.CreateEntity("ReceiverSkel");
            auto& sk = eSkel.AddComponent<SkeletalMeshComponent>();
            sk.LightChannelMask = 0x0F0F0F0Fu;

            const std::string yaml = SceneSerializer(&srcScene).SerializeToString();
            Scene dstScene;
            ok &= Check(SceneSerializer(&dstScene).DeserializeFromString(yaml),
                        "CPU: SceneSerializer round-trip deserialize failed");

            if (auto rd = dstScene.GetEntityByUUID(eDir.GetUUID()); rd && rd.HasComponent<DirectionalLightComponent>()) {
                const auto& c = rd.GetComponent<DirectionalLightComponent>();
                ok &= Check(c.LightChannelMask == 0x00000015u &&
                            c.CookieTexturePath == "cookies/sun_clouds.png" &&
                            ApproxEq(c.CookieScale, 42.5f),
                            "CPU: DirectionalLightComponent YAML round-trip mismatch");
            } else {
                ok &= Check(false, "CPU: missing DirectionalLightComponent after YAML round-trip");
            }

            if (auto rp = dstScene.GetEntityByUUID(ePt.GetUUID()); rp && rp.HasComponent<PointLightComponent>()) {
                const auto& c = rp.GetComponent<PointLightComponent>();
                ok &= Check(c.LightChannelMask == 0x0000002Au &&
                            c.IESProfilePath == "ies/narrow_downlight.ies",
                            "CPU: PointLightComponent YAML round-trip mismatch");
            } else {
                ok &= Check(false, "CPU: missing PointLightComponent after YAML round-trip");
            }

            if (auto rs = dstScene.GetEntityByUUID(eSp.GetUUID()); rs && rs.HasComponent<SpotLightComponent>()) {
                const auto& c = rs.GetComponent<SpotLightComponent>();
                ok &= Check(c.LightChannelMask == 0x000000C3u &&
                            c.IESProfilePath == "ies/spot_theater.ies" &&
                            c.CookieTexturePath == "cookies/window_gobo.png",
                            "CPU: SpotLightComponent YAML round-trip mismatch");
            } else {
                ok &= Check(false, "CPU: missing SpotLightComponent after YAML round-trip");
            }

            if (auto rr = dstScene.GetEntityByUUID(eRc.GetUUID()); rr && rr.HasComponent<RectLightComponent>()) {
                const auto& c = rr.GetComponent<RectLightComponent>();
                ok &= Check(c.LightChannelMask == 0x80000007u &&
                            c.CookieTexturePath == "cookies/softbox_grid.png",
                            "CPU: RectLightComponent YAML round-trip mismatch");
            } else {
                ok &= Check(false, "CPU: missing RectLightComponent after YAML round-trip");
            }

            if (auto rm = dstScene.GetEntityByUUID(eMesh.GetUUID()); rm && rm.HasComponent<MeshInstance3D>()) {
                ok &= Check(rm.GetComponent<MeshInstance3D>().LightChannelMask == 0x12345678u,
                            "CPU: MeshInstance3D LightChannelMask YAML round-trip mismatch");
            } else {
                ok &= Check(false, "CPU: missing MeshInstance3D after YAML round-trip");
            }

            if (auto rsk = dstScene.GetEntityByUUID(eSkel.GetUUID()); rsk && rsk.HasComponent<SkeletalMeshComponent>()) {
                ok &= Check(rsk.GetComponent<SkeletalMeshComponent>().LightChannelMask == 0x0F0F0F0Fu,
                            "CPU: SkeletalMeshComponent LightChannelMask YAML round-trip mismatch");
            } else {
                ok &= Check(false, "CPU: missing SkeletalMeshComponent after YAML round-trip");
            }
        }

        if (ok) {
            std::cout << "[PASS] CPU contracts (IES parser/sampler/bake, struct ABIs, lighting packing, Scene YAML round-trip).\n";
        }
        return ok;
    }

    SceneRenderSettings MakeCleanHDRTestSettings(GeometryVisibilityMode routeMode) {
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

    void AddWhiteMatteMesh(RenderWorld& world,
                           uint32_t entityId,
                           const std::shared_ptr<RHI::RHIMesh>& mesh,
                           const std::shared_ptr<const RHI::RHIMeshView>& view,
                           const std::shared_ptr<RHI::RHIMaterial>& mat,
                           const glm::mat4& xform,
                           uint32_t lightChannelMask) {
        RenderMeshInstance inst{};
        inst.EntityID = entityId;
        inst.StableUUID = static_cast<uint64_t>(entityId);
        inst.WorldTransform = xform;
        inst.PrevWorldTransform = xform;
        inst.CastsShadows = false;
        inst.LightChannelMask = lightChannelMask;

        RenderMeshRecord mRec{};
        mRec.NativeMesh = mesh;
        mRec.NativeView = view;

        RenderMaterialRecord mtRec{};
        mtRec.RHIMaterialAsset = mat;
        mtRec.MaterialUUID = 7001ull;
        mtRec.PatternMode = 3;
        mtRec.AlbedoColor = mat->GetDesc().BaseColor;
        mtRec.Roughness = mat->GetDesc().Roughness;
        mtRec.Metallic = mat->GetDesc().Metallic;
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
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping M37-C2.1 GPU check.\n";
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

        constexpr uint32_t kW = 128u;
        constexpr uint32_t kH = 128u;
        RHI::RHITexture colHDR, dep;
        auto colHDRDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA16_FLOAT, "M37C21HDR");
        colHDRDesc.Usage = colHDRDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!Check(colHDR.Init(colHDRDesc) &&
                   dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M37C21Dep")),
                   std::string(tag) + ": failed creating 128x128 HDR render targets")) {
            return false;
        }

        auto cubeMesh = RHI::RHIMesh::CreateCube(2.0f);
        auto floorMesh = RHI::RHIMesh::CreatePlane(24.0f, 24.0f, 8u, 8u);
        if (!Check(cubeMesh && cubeMesh->IsValid() && floorMesh && floorMesh->IsValid(),
                   std::string(tag) + ": failed creating cube/plane meshes")) {
            return false;
        }
        auto cubeView = cubeMesh->CaptureView();
        auto floorView = floorMesh->CaptureView();

        RHI::RHIMaterialDesc whiteDesc{};
        whiteDesc.Name = "M37C21WhiteMatte";
        whiteDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        whiteDesc.BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
        whiteDesc.Roughness = 0.9f;
        whiteDesc.Metallic = 0.0f;
        auto whiteMat = std::make_shared<RHI::RHIMaterial>(whiteDesc);

        // Register narrow IES profile and split black/white cookie texture once for this backend
        const uint32_t narrowIESIdx = renderer.GetLightTextureCache().RegisterIESFromText("test_narrow_nadir", kNarrowNadirIES);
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
            "test_split_cookie", 16u, 16u, splitCookiePixels.data());
        ok &= Check(narrowIESIdx > 0u && splitCookieIdx > 0u,
                    std::string(tag) + ": LightTextureCache registration returned zero bindless index");
        if (!ok) return false;

        const std::pair<GeometryVisibilityMode, EffectiveGeometryRoute> routes[] = {
            { GeometryVisibilityMode::CPUForward, EffectiveGeometryRoute::CPUForward },
            { GeometryVisibilityMode::VisibilityIndexed, EffectiveGeometryRoute::VisibilityIndexedIndirect }
        };

        auto renderHDR = [&](const RenderWorld& world,
                             const PerspectiveCamera& cam,
                             const SceneRenderSettings& settings,
                             EffectiveGeometryRoute expectedRoute,
                             const std::string& label,
                             std::vector<glm::vec4>& outPixels) -> bool {
            renderer.RenderWorldView(world, cam, &colHDR, &dep, settings, nullptr, {}, true);
            device.WaitIdle();
            const auto& activeRoute = renderer.GetLastEffectiveViewRoute();
            bool rOk = Check(renderer.WasLastRenderSuccessful(), label + ": RenderWorldView failed");
            rOk &= Check(activeRoute.GeometryRoute == expectedRoute,
                         label + ": expected GeometryRoute " + std::to_string(static_cast<int>(expectedRoute)) +
                         " but got " + std::to_string(static_cast<int>(activeRoute.GeometryRoute)));
            if (expectedRoute == EffectiveGeometryRoute::VisibilityIndexedIndirect) {
                rOk &= Check(activeRoute.VisibilityBufferActive,
                             label + ": VisibilityBufferActive must be true");
            }
            rOk &= Check(ReadbackRGBA16FTexture(device, colHDR, outPixels), label + ": HDR readback failed");
            rOk &= VerifyHDRFiniteNonNegative(outPixels, label);
            return rOk;
        };

        for (const auto& [routeMode, expectedRoute] : routes) {
            const std::string routeTag = std::string(tag) +
                (routeMode == GeometryVisibilityMode::CPUForward ? " [CPUForward]" : " [VisIndexedIndirect]");
            SceneRenderSettings settings = MakeCleanHDRTestSettings(routeMode);

            PerspectiveCamera boxCam;
            boxCam.SetPerspective(60.0f, 1.0f, 0.1f, 100.0f);
            boxCam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 0.0f, 4.5f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 0.0f, 4.5f));

            // Case A1: Light Channel Isolation (local point lights)
            {
                RenderWorld w{};
                w.Skybox.Authored = true;
                w.Skybox.Enabled = false;
                w.Skybox.EnvironmentLighting = false;
                w.DirectionalLight = MakeDisabledSun();

                AddWhiteMatteMesh(w, 101u, cubeMesh, cubeView, whiteMat,
                                  glm::translate(glm::mat4(1.0f), glm::vec3(-1.2f, 0.0f, 0.0f)), 0x1u);
                AddWhiteMatteMesh(w, 102u, cubeMesh, cubeView, whiteMat,
                                  glm::translate(glm::mat4(1.0f), glm::vec3(+1.2f, 0.0f, 0.0f)), 0x2u);

                RenderPointLight redPt{};
                redPt.EntityID = 201u;
                redPt.Position = { -1.2f, 0.0f, 3.0f };
                redPt.Color = { 1.0f, 0.0f, 0.0f };
                redPt.Intensity = 12.0f;
                redPt.Radius = 15.0f;
                redPt.LightChannelMask = 0x1u;
                w.PointLights.push_back(redPt);

                RenderPointLight bluePt{};
                bluePt.EntityID = 202u;
                bluePt.Position = { +1.2f, 0.0f, 3.0f };
                bluePt.Color = { 0.0f, 0.0f, 1.0f };
                bluePt.Intensity = 12.0f;
                bluePt.Radius = 15.0f;
                bluePt.LightChannelMask = 0x2u;
                w.PointLights.push_back(bluePt);

                std::vector<glm::vec4> px;
                if (renderHDR(w, boxCam, settings, expectedRoute, routeTag + " A1 ChannelLocal", px)) {
                    const auto leftStats = ComputeHDRStats(px, kW, 18u, 50u, 48u, 78u);
                    const auto rightStats = ComputeHDRStats(px, kW, 80u, 50u, 110u, 78u);
                    ok &= Check(leftStats.MeanR > 0.05 && leftStats.MeanR > leftStats.MeanB * 5.0,
                                routeTag + " A1 Left(0x1) must receive Red light without Blue bleed (R=" +
                                std::to_string(leftStats.MeanR) + ", B=" + std::to_string(leftStats.MeanB) + ")");
                    ok &= Check(rightStats.MeanB > 0.05 && rightStats.MeanB > rightStats.MeanR * 5.0,
                                routeTag + " A1 Right(0x2) must receive Blue light without Red bleed (R=" +
                                std::to_string(rightStats.MeanR) + ", B=" + std::to_string(rightStats.MeanB) + ")");
                } else {
                    ok = false;
                }
            }

            // Case A2: Light Channel Isolation (Primary Sun)
            {
                RenderWorld w{};
                w.Skybox.Authored = true;
                w.Skybox.Enabled = false;
                w.Skybox.EnvironmentLighting = false;

                RenderDirectionalLight sun{};
                sun.Direction = { 0.0f, 0.0f, 1.0f };
                sun.Color = { 1.0f, 1.0f, 1.0f };
                sun.Intensity = 1.0f;
                sun.AmbientIntensity = 0.0f;
                sun.CastsShadows = false;
                sun.LightChannelMask = 0x1u;
                w.DirectionalLight = sun;

                AddWhiteMatteMesh(w, 103u, cubeMesh, cubeView, whiteMat,
                                  glm::translate(glm::mat4(1.0f), glm::vec3(-1.2f, 0.0f, 0.0f)), 0x1u);
                AddWhiteMatteMesh(w, 104u, cubeMesh, cubeView, whiteMat,
                                  glm::translate(glm::mat4(1.0f), glm::vec3(+1.2f, 0.0f, 0.0f)), 0x2u);

                std::vector<glm::vec4> px;
                if (renderHDR(w, boxCam, settings, expectedRoute, routeTag + " A2 ChannelSun", px)) {
                    const auto leftStats = ComputeHDRStats(px, kW, 18u, 50u, 48u, 78u);
                    const auto rightStats = ComputeHDRStats(px, kW, 80u, 50u, 110u, 78u);
                    ok &= Check(leftStats.MeanLuma > 0.25 && rightStats.MeanLuma < 0.02 &&
                                leftStats.MeanLuma > std::max(rightStats.MeanLuma, 1e-4) * 5.0,
                                routeTag + " A2 Sun channel 0x1 must light left box only (left=" +
                                std::to_string(leftStats.MeanLuma) + ", right=" + std::to_string(rightStats.MeanLuma) + ")");
                } else {
                    ok = false;
                }
            }

            // Camera overhead for floor tests (Case B IES & Case C Cookies)
            PerspectiveCamera floorCam;
            floorCam.SetPerspective(90.0f, 1.0f, 0.1f, 100.0f);
            floorCam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 6.0f, 0.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f)),
                glm::vec3(0.0f, 6.0f, 0.0f));

            // Case B1: PointLight IES Attenuation (control vs narrow nadir IES)
            {
                RenderWorld wCtrl{};
                wCtrl.Skybox.Authored = true;
                wCtrl.Skybox.Enabled = false;
                wCtrl.Skybox.EnvironmentLighting = false;
                wCtrl.DirectionalLight = MakeDisabledSun();
                AddWhiteMatteMesh(wCtrl, 105u, floorMesh, floorView, whiteMat, glm::mat4(1.0f), 0xFFFFFFFFu);

                RenderPointLight pt{};
                pt.EntityID = 203u;
                pt.Position = { 0.0f, 3.0f, 0.0f };
                pt.Color = { 1.0f, 1.0f, 1.0f };
                pt.Intensity = 20.0f;
                pt.Radius = 15.0f;
                pt.Falloff = 1.0f;
                wCtrl.PointLights.push_back(pt);

                RenderWorld wIES = wCtrl;
                wIES.PointLights[0].IESBindlessIndex = narrowIESIdx;

                std::vector<glm::vec4> pxCtrl, pxIES;
                if (renderHDR(wCtrl, floorCam, settings, expectedRoute, routeTag + " B1 PointIES Control", pxCtrl) &&
                    renderHDR(wIES, floorCam, settings, expectedRoute, routeTag + " B1 PointIES Active", pxIES)) {
                    const auto cIES = ComputeHDRStats(pxIES, kW, 58u, 58u, 70u, 70u);
                    const auto oIES = ComputeHDRStats(pxIES, kW, 96u, 58u, 108u, 70u);
                    const auto oCtrl = ComputeHDRStats(pxCtrl, kW, 96u, 58u, 108u, 70u);
                    ok &= Check(cIES.MeanLuma > 0.05 &&
                                cIES.MeanLuma > std::max(oIES.MeanLuma, 1e-4) * 3.0 &&
                                oCtrl.MeanLuma > std::max(oIES.MeanLuma, 1e-4) * 3.0,
                                routeTag + " B1 PointIES ratio failed (centerIES=" + std::to_string(cIES.MeanLuma) +
                                ", offIES=" + std::to_string(oIES.MeanLuma) +
                                ", offCtrl=" + std::to_string(oCtrl.MeanLuma) + ")");
                } else {
                    ok = false;
                }
            }

            // Case B2: SpotLight IES Attenuation (wide cone + narrow nadir IES)
            {
                RenderWorld wCtrl{};
                wCtrl.Skybox.Authored = true;
                wCtrl.Skybox.Enabled = false;
                wCtrl.Skybox.EnvironmentLighting = false;
                wCtrl.DirectionalLight = MakeDisabledSun();
                AddWhiteMatteMesh(wCtrl, 106u, floorMesh, floorView, whiteMat, glm::mat4(1.0f), 0xFFFFFFFFu);

                RenderSpotLight sp{};
                sp.EntityID = 204u;
                sp.Position = { 0.0f, 3.0f, 0.0f };
                sp.Direction = { 0.0f, -1.0f, 0.0f };
                sp.InnerAngle = 60.0f;
                sp.OuterAngle = 70.0f;
                sp.Range = 15.0f;
                sp.Intensity = 20.0f;
                sp.Color = { 1.0f, 1.0f, 1.0f };
                wCtrl.SpotLights.push_back(sp);

                RenderWorld wIES = wCtrl;
                wIES.SpotLights[0].IESBindlessIndex = narrowIESIdx;

                std::vector<glm::vec4> pxCtrl, pxIES;
                if (renderHDR(wCtrl, floorCam, settings, expectedRoute, routeTag + " B2 SpotIES Control", pxCtrl) &&
                    renderHDR(wIES, floorCam, settings, expectedRoute, routeTag + " B2 SpotIES Active", pxIES)) {
                    const auto cIES = ComputeHDRStats(pxIES, kW, 58u, 58u, 70u, 70u);
                    const auto oIES = ComputeHDRStats(pxIES, kW, 96u, 58u, 108u, 70u);
                    const auto oCtrl = ComputeHDRStats(pxCtrl, kW, 96u, 58u, 108u, 70u);
                    ok &= Check(cIES.MeanLuma > 0.05 &&
                                cIES.MeanLuma > std::max(oIES.MeanLuma, 1e-4) * 3.0 &&
                                oCtrl.MeanLuma > std::max(oIES.MeanLuma, 1e-4) * 3.0,
                                routeTag + " B2 SpotIES ratio failed (centerIES=" + std::to_string(cIES.MeanLuma) +
                                ", offIES=" + std::to_string(oIES.MeanLuma) +
                                ", offCtrl=" + std::to_string(oCtrl.MeanLuma) + ")");
                } else {
                    ok = false;
                }
            }

            // Case C1: SpotLight Cookie Projection (left half dark, right half bright)
            {
                RenderWorld w{};
                w.Skybox.Authored = true;
                w.Skybox.Enabled = false;
                w.Skybox.EnvironmentLighting = false;
                w.DirectionalLight = MakeDisabledSun();
                AddWhiteMatteMesh(w, 107u, floorMesh, floorView, whiteMat, glm::mat4(1.0f), 0xFFFFFFFFu);

                RenderSpotLight sp{};
                sp.EntityID = 205u;
                sp.Position = { 0.0f, 3.0f, 0.0f };
                sp.Direction = { 0.0f, -1.0f, 0.0f };
                sp.InnerAngle = 55.0f;
                sp.OuterAngle = 65.0f;
                sp.Range = 15.0f;
                sp.Intensity = 20.0f;
                sp.Color = { 1.0f, 1.0f, 1.0f };
                sp.CookieBindlessIndex = splitCookieIdx;
                w.SpotLights.push_back(sp);

                std::vector<glm::vec4> px;
                if (renderHDR(w, floorCam, settings, expectedRoute, routeTag + " C1 SpotCookie", px)) {
                    const auto leftStats = ComputeHDRStats(px, kW, 24u, 54u, 44u, 74u);
                    const auto rightStats = ComputeHDRStats(px, kW, 84u, 54u, 104u, 74u);
                    ok &= Check(rightStats.MeanLuma > 0.05 &&
                                rightStats.MeanLuma > std::max(leftStats.MeanLuma, 1e-4) * 4.0,
                                routeTag + " C1 SpotCookie right/left > 4x failed (left=" +
                                std::to_string(leftStats.MeanLuma) + ", right=" + std::to_string(rightStats.MeanLuma) + ")");
                } else {
                    ok = false;
                }
            }

            // Case C2: DirectionalLight Cookie Projection
            {
                RenderWorld w{};
                w.Skybox.Authored = true;
                w.Skybox.Enabled = false;
                w.Skybox.EnvironmentLighting = false;

                RenderDirectionalLight sun{};
                sun.Direction = { 0.0f, 1.0f, 0.0f };
                sun.Color = { 1.0f, 1.0f, 1.0f };
                sun.Intensity = 1.0f;
                sun.AmbientIntensity = 0.0f;
                sun.CastsShadows = false;
                sun.CookieBindlessIndex = splitCookieIdx;
                sun.CookieScale = 8.0f;
                w.DirectionalLight = sun;

                AddWhiteMatteMesh(w, 108u, floorMesh, floorView, whiteMat, glm::mat4(1.0f), 0xFFFFFFFFu);

                std::vector<glm::vec4> px;
                if (renderHDR(w, floorCam, settings, expectedRoute, routeTag + " C2 DirCookie", px)) {
                    const auto leftStats = ComputeHDRStats(px, kW, 24u, 54u, 44u, 74u);
                    const auto rightStats = ComputeHDRStats(px, kW, 84u, 54u, 104u, 74u);
                    ok &= Check(rightStats.MeanLuma > 0.05 &&
                                rightStats.MeanLuma > std::max(leftStats.MeanLuma, 1e-4) * 3.0,
                                routeTag + " C2 DirCookie right/left > 3x failed (left=" +
                                std::to_string(leftStats.MeanLuma) + ", right=" + std::to_string(rightStats.MeanLuma) + ")");
                } else {
                    ok = false;
                }
            }

            // Case C3: RectLight Cookie Projection
            {
                RenderWorld w{};
                w.Skybox.Authored = true;
                w.Skybox.Enabled = false;
                w.Skybox.EnvironmentLighting = false;
                w.DirectionalLight = MakeDisabledSun();
                AddWhiteMatteMesh(w, 109u, floorMesh, floorView, whiteMat, glm::mat4(1.0f), 0xFFFFFFFFu);

                RenderRectLight rc{};
                rc.EntityID = 206u;
                rc.Position = { 0.0f, 3.0f, 0.0f };
                rc.Direction = { 0.0f, -1.0f, 0.0f };
                rc.Up = { 0.0f, 0.0f, -1.0f };
                rc.Width = 2.0f;
                rc.Height = 2.0f;
                rc.Range = 15.0f;
                rc.Intensity = 20.0f;
                rc.Color = { 1.0f, 1.0f, 1.0f };
                rc.CookieBindlessIndex = splitCookieIdx;
                w.RectLights.push_back(rc);

                std::vector<glm::vec4> px;
                if (renderHDR(w, floorCam, settings, expectedRoute, routeTag + " C3 RectCookie", px)) {
                    const auto leftStats = ComputeHDRStats(px, kW, 24u, 54u, 44u, 74u);
                    const auto rightStats = ComputeHDRStats(px, kW, 84u, 54u, 104u, 74u);
                    ok &= Check(rightStats.MeanLuma > 0.05 &&
                                rightStats.MeanLuma > std::max(leftStats.MeanLuma, 1e-4) * 2.5,
                                routeTag + " C3 RectCookie right/left > 2.5x failed (left=" +
                                std::to_string(leftStats.MeanLuma) + ", right=" + std::to_string(rightStats.MeanLuma) + ")");
                } else {
                    ok = false;
                }
            }

            // Case D: Regression Sanity (GTAO + Studio Lobes + IES/Cookie lights)
            {
                SceneRenderSettings sanitySettings = MakeCleanHDRTestSettings(routeMode);
                sanitySettings.EnableGTAO = true;
                sanitySettings.EnableStudioLightLobes = true;

                RenderWorld w{};
                w.Skybox.Authored = true;
                w.Skybox.Enabled = false;
                w.Skybox.EnvironmentLighting = false;

                RenderDirectionalLight sun{};
                sun.Direction = { 0.25f, 0.90f, 0.35f };
                sun.Color = { 1.0f, 0.98f, 0.95f };
                sun.Intensity = 1.0f;
                sun.AmbientIntensity = 0.05f;
                sun.CastsShadows = false;
                sun.CookieBindlessIndex = splitCookieIdx;
                sun.CookieScale = 8.0f;
                w.DirectionalLight = sun;

                RenderSpotLight sp{};
                sp.EntityID = 207u;
                sp.Position = { 0.0f, 3.0f, 0.0f };
                sp.Direction = { 0.0f, -1.0f, 0.0f };
                sp.InnerAngle = 50.0f;
                sp.OuterAngle = 60.0f;
                sp.Range = 15.0f;
                sp.Intensity = 10.0f;
                sp.IESBindlessIndex = narrowIESIdx;
                sp.CookieBindlessIndex = splitCookieIdx;
                w.SpotLights.push_back(sp);

                AddWhiteMatteMesh(w, 110u, floorMesh, floorView, whiteMat, glm::mat4(1.0f), 0xFFFFFFFFu);

                std::vector<glm::vec4> px;
                if (renderHDR(w, floorCam, sanitySettings, expectedRoute, routeTag + " D GTAO+StudioSanity", px)) {
                    const auto allStats = ComputeHDRStats(px, kW, 16u, 16u, kW - 16u, kH - 16u);
                    ok &= Check(allStats.MeanLuma > 0.01, routeTag + " D expected non-black HDR output");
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
            std::cout << "[PASS] " << tag << ": CPUForward + VisibilityIndexedIndirect IES, cookies, and 32-bit light channels verified with 0 validation errors.\n";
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
        std::cerr << "KiteIESCookiesAndLightChannelsTests FAILED\n";
        return 1;
    }
    std::cout << "KiteIESCookiesAndLightChannelsTests PASSED\n";
    return 0;
}
