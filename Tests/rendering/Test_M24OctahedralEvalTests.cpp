#include <Kite/Components.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/ScenePassConstants.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#define M24_EVAL_CHECK(cond, msg)                                                              \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";    \
            return false;                                                                      \
        }                                                                                      \
    } while (0)

namespace {
    using namespace Kite;
    using namespace Kite::RHI;

    // Frozen M24-B2.2 (C24-04.2) promotion gate thresholds
    constexpr double kGateMinPSNRdB = 42.0;
    constexpr double kGateMaxSeamDiscontinuity = 0.015;
    constexpr double kGateMinVRAMSavingPct = 25.0;
    constexpr double kGateMaxConversionDeltaPct = 15.0;
    constexpr double kGateMax1080pSamplingDeltaMs = 0.10;

    std::shared_ptr<RHIMaterial> MakeChromeMaterial(float roughness, float metallic = 1.0f) {
        RHIMaterialDesc desc{};
        desc.ShadingModel = RHIShadingModel::SolidColor;
        desc.SurfaceType = SurfaceType::Opaque;
        desc.CullMode = CullMode::None;
        desc.BaseColor = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f);
        desc.Metallic = metallic;
        desc.Roughness = roughness;
        return std::make_shared<RHIMaterial>(desc);
    }

    std::shared_ptr<RHIMaterial> MakeEmissiveMaterial(const glm::vec3& color, float intensity = 1.0f) {
        RHIMaterialDesc desc{};
        desc.ShadingModel = RHIShadingModel::SolidColor;
        desc.SurfaceType = SurfaceType::Opaque;
        desc.CullMode = CullMode::None;
        desc.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
        desc.Roughness = 1.0f;
        desc.Metallic = 0.0f;
        desc.EmissiveColor = color;
        desc.EmissiveIntensity = intensity;
        return std::make_shared<RHIMaterial>(desc);
    }

    RenderMeshInstance MakeMeshInstance(uint32_t entityID,
                                        const std::shared_ptr<RHIMesh>& mesh,
                                        const std::shared_ptr<const RHIMeshView>& meshView,
                                        const std::shared_ptr<RHIMaterial>& material,
                                        const glm::vec3& position,
                                        const glm::vec3& scale) {
        RenderMeshInstance inst{};
        inst.EntityID = entityID;
        inst.StableUUID = entityID;
        inst.NativeMesh = mesh;
        inst.NativeView = meshView;
        inst.Material.RHIMaterialAsset = material;
        inst.Material.AlbedoColor = material->GetDesc().BaseColor;
        inst.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), position), scale);
        inst.CastsShadows = false;
        return inst;
    }

    struct EvalCleanupGuard {
        RHIDevice* Device = nullptr;
        RHISceneRenderer* Renderer = nullptr;
        std::vector<RHITexture*> Textures;
        bool Dismissed = false;
        ~EvalCleanupGuard() {
            if (Dismissed) return;
            if (Device) Device->WaitIdle();
            for (auto* t : Textures) {
                if (t) t->Shutdown();
            }
            if (Renderer) Renderer->Shutdown();
            if (Device) {
                Device->WaitIdle();
                Device->Shutdown();
            }
        }
    };

    bool ReadTexture2DRGBA16(RHITexture& texture, std::vector<glm::vec4>& pixels) {
        if (!texture.IsValid() || texture.GetFormat() != RHITextureFormat::RGBA16_FLOAT) return false;
        auto& device = RHIDevice::Get();
        const auto alignment = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment;
        const auto align = [](uint32_t value, uint32_t step) { return (value + step - 1u) / step * step; };
        const uint32_t w = texture.GetWidth();
        const uint32_t h = texture.GetHeight();
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = align(w * 8u, alignment.uploadBufferTextureRow);
        layout.slicePitch = align(layout.rowPitch * h, alignment.uploadBufferTextureSlice);

        RHIBufferDesc desc{};
        desc.Size = layout.slicePitch;
        desc.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHIBuffer readback;
        RHICommandBuffer cmd;
        if (!readback.Init(desc) || !cmd.Init() || !cmd.Begin()) return false;

        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        region.planes = nri::PlaneBits::COLOR;

        cmd.TransitionTexture(texture.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::CopySource);
        cmd.ReadbackTextureToBuffer(*readback.GetNative(), layout, *texture.GetNative(), region);
        cmd.TransitionTexture(texture.GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const auto* data = static_cast<const uint8_t*>(readback.Map());
        if (!data) return false;
        pixels.resize(size_t(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            const uint8_t* row = data + size_t(y) * layout.rowPitch;
            for (uint32_t x = 0u; x < w; ++x) {
                uint32_t packed[2]{};
                std::memcpy(packed, row + size_t(x) * 8u, 8);
                pixels[size_t(y) * w + x] = glm::vec4(glm::unpackHalf2x16(packed[0]), glm::unpackHalf2x16(packed[1]));
            }
        }
        readback.Unmap();
        return true;
    }

    bool ReadTexture2DMipRGBA16(RHITexture& texture, uint32_t mip, std::vector<glm::vec4>& pixels, uint32_t& outW, uint32_t& outH) {
        if (!texture.IsValid() || texture.GetFormat() != RHITextureFormat::RGBA16_FLOAT || mip >= texture.GetMipCount()) {
            return false;
        }
        auto& device = RHIDevice::Get();
        const auto alignment = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment;
        const auto align = [](uint32_t value, uint32_t step) { return (value + step - 1u) / step * step; };
        outW = std::max(1u, texture.GetWidth() >> mip);
        outH = std::max(1u, texture.GetHeight() >> mip);
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = align(outW * 8u, alignment.uploadBufferTextureRow);
        layout.slicePitch = align(layout.rowPitch * outH, alignment.uploadBufferTextureSlice);

        RHIBufferDesc desc{};
        desc.Size = layout.slicePitch;
        desc.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHIBuffer readback;
        RHICommandBuffer cmd;
        if (!readback.Init(desc) || !cmd.Init() || !cmd.Begin()) return false;

        nri::TextureRegionDesc region{};
        region.mipOffset = static_cast<nri::Dim_t>(mip);
        region.width = static_cast<nri::Dim_t>(outW);
        region.height = static_cast<nri::Dim_t>(outH);
        region.depth = 1u;
        region.planes = nri::PlaneBits::COLOR;

        cmd.TransitionTexture(texture.GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
        cmd.ReadbackTextureToBuffer(*readback.GetNative(), layout, *texture.GetNative(), region);
        cmd.TransitionTexture(texture.GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const auto* data = static_cast<const uint8_t*>(readback.Map());
        if (!data) return false;
        pixels.resize(size_t(outW) * outH);
        for (uint32_t y = 0u; y < outH; ++y) {
            const uint8_t* row = data + size_t(y) * layout.rowPitch;
            for (uint32_t x = 0u; x < outW; ++x) {
                uint32_t packed[2]{};
                std::memcpy(packed, row + size_t(x) * 8u, 8);
                pixels[size_t(y) * outW + x] = glm::vec4(glm::unpackHalf2x16(packed[0]), glm::unpackHalf2x16(packed[1]));
            }
        }
        readback.Unmap();
        return true;
    }

    float VerifyOctahedralBorderGutterMaxError(RHITexture& octTex, uint32_t mip) {
        std::vector<glm::vec4> tex;
        uint32_t w = 0u, h = 0u;
        if (!ReadTexture2DMipRGBA16(octTex, mip, tex, w, h) || w != h || w < 4u) return 1e9f;
        float maxErr = 0.0f;
        const auto checkPair = [&](uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
            const glm::vec3 a(tex[size_t(y0) * w + x0]);
            const glm::vec3 b(tex[size_t(y1) * w + x1]);
            maxErr = std::max({ maxErr, std::abs(a.x - b.x), std::abs(a.y - b.y), std::abs(a.z - b.z) });
        };
        checkPair(0u,     0u,     w - 2u, w - 2u);
        checkPair(w - 1u, 0u,     1u,     w - 2u);
        checkPair(0u,     w - 1u, w - 2u, 1u);
        checkPair(w - 1u, w - 1u, 1u,     1u);
        for (uint32_t x = 1u; x < w - 1u; ++x) {
            checkPair(x, 0u,     w - 1u - x, 1u);
            checkPair(x, w - 1u, w - 1u - x, w - 2u);
        }
        for (uint32_t y = 1u; y < w - 1u; ++y) {
            checkPair(0u,     y, 1u,     w - 1u - y);
            checkPair(w - 1u, y, w - 2u, w - 1u - y);
        }
        return maxErr;
    }

    struct ImageParityMetrics {
        double FullLDRPsnrDb = 0.0;
        double ForegroundLDRPsnrDb = 0.0;
        double ForegroundHDRPeakPsnrDb = 0.0;
        double MaxSeamDiscontinuityRel = 0.0;
        double MeanHDRDiff = 0.0;
        uint64_t ForegroundPixels = 0;
    };

    ImageParityMetrics ComputeParityMetrics(const std::vector<glm::vec4>& cubeLDR,
                                            const std::vector<glm::vec4>& octLDR,
                                            const std::vector<glm::vec4>& cubeHDR,
                                            const std::vector<glm::vec4>& octHDR,
                                            uint32_t width,
                                            uint32_t height,
                                            double circleMaskRadiusUV = 0.0) {
        ImageParityMetrics out{};
        if (cubeLDR.size() != size_t(width) * height ||
            octLDR.size() != cubeLDR.size() ||
            cubeHDR.size() != cubeLDR.size() ||
            octHDR.size() != cubeLDR.size()) {
            return out;
        }

        double mseFullLDR = 0.0;
        double mseFgLDR = 0.0;
        double mseFgHDR = 0.0;
        double meanDiffHDR = 0.0;
        double maxHDRVal = 1.0;

        auto isFgXY = [&](uint32_t x, uint32_t y) {
            if (circleMaskRadiusUV > 0.0) {
                const double u = (double(x) + 0.5) / double(width) - 0.5;
                const double v = (double(y) + 0.5) / double(height) - 0.5;
                return (u * u + v * v) <= (circleMaskRadiusUV * circleMaskRadiusUV);
            }
            const size_t idx = size_t(y) * width + x;
            const glm::vec3 c = glm::vec3(cubeHDR[idx]);
            const glm::vec3 o = glm::vec3(octHDR[idx]);
            return std::max({ c.r, c.g, c.b, o.r, o.g, o.b }) > 1e-3f;
        };

        for (uint32_t y = 0u; y < height; ++y) {
            for (uint32_t x = 0u; x < width; ++x) {
                const size_t i = size_t(y) * width + x;
                for (int c = 0; c < 3; ++c) {
                    const double dL = std::clamp<double>(octLDR[i][c], 0.0, 1.0) - std::clamp<double>(cubeLDR[i][c], 0.0, 1.0);
                    mseFullLDR += dL * dL;
                }
                if (isFgXY(x, y)) {
                    ++out.ForegroundPixels;
                    for (int c = 0; c < 3; ++c) {
                        const double dL = std::clamp<double>(octLDR[i][c], 0.0, 1.0) - std::clamp<double>(cubeLDR[i][c], 0.0, 1.0);
                        const double dH = double(octHDR[i][c]) - double(cubeHDR[i][c]);
                        mseFgLDR += dL * dL;
                        mseFgHDR += dH * dH;
                        meanDiffHDR += std::abs(dH);
                        maxHDRVal = std::max<double>(maxHDRVal, std::max<double>(cubeHDR[i][c], octHDR[i][c]));
                    }
                }
            }
        }

        const auto toPsnr = [](double mse, double peak) {
            if (mse <= 1e-12) return 99.0;
            return 10.0 * std::log10((peak * peak) / mse);
        };

        out.FullLDRPsnrDb = toPsnr(mseFullLDR / double(cubeLDR.size() * 3u), 1.0);
        if (out.ForegroundPixels > 0u) {
            const double fgCh = double(out.ForegroundPixels * 3u);
            out.ForegroundLDRPsnrDb = toPsnr(mseFgLDR / fgCh, 1.0);
            out.ForegroundHDRPeakPsnrDb = toPsnr(mseFgHDR / fgCh, maxHDRVal);
            out.MeanHDRDiff = meanDiffHDR / fgCh;
        }

        // Measure max seam discontinuity excess in linear HDR across all interior foreground neighbors
        // (horizontal & vertical adjacent pixel jumps compared against the Cubemap reference jump).
        double maxSeam = 0.0;
        for (uint32_t y = 1u; y + 1u < height; ++y) {
            for (uint32_t x = 1u; x + 1u < width; ++x) {
                const size_t i0 = size_t(y) * width + x;
                if (!isFgXY(x, y)) continue;
                const std::array<std::pair<uint32_t, uint32_t>, 2> nbrXY = {{ { x + 1u, y }, { x, y + 1u } }};
                for (const auto& [nx, ny] : nbrXY) {
                    if (!isFgXY(nx, ny)) continue;
                    const size_t i1 = size_t(ny) * width + nx;
                    for (int c = 0; c < 3; ++c) {
                        const double cubeJump = std::abs(double(cubeHDR[i1][c]) - double(cubeHDR[i0][c]));
                        const double octJump = std::abs(double(octHDR[i1][c]) - double(octHDR[i0][c]));
                        const double scale = std::max<double>({ 1.0, double(cubeHDR[i0][c]), double(cubeHDR[i1][c]) });
                        const double relExcess = std::max(0.0, octJump - cubeJump) / scale;
                        maxSeam = std::max(maxSeam, relExcess);
                    }
                }
            }
        }
        out.MaxSeamDiscontinuityRel = maxSeam;
        return out;
    }

    double ComputeMedian(std::vector<double> vals) {
        if (vals.empty()) return 0.0;
        std::sort(vals.begin(), vals.end());
        const size_t n = vals.size();
        if ((n & 1u) != 0u) return vals[n / 2u];
        return 0.5 * (vals[n / 2u - 1u] + vals[n / 2u]);
    }

    double ComputePercentile(std::vector<double> vals, double p) {
        if (vals.empty()) return 0.0;
        std::sort(vals.begin(), vals.end());
        const double idx = std::clamp(p, 0.0, 1.0) * double(vals.size() - 1u);
        const size_t lo = static_cast<size_t>(std::floor(idx));
        const size_t hi = std::min(vals.size() - 1u, lo + 1u);
        const double t = idx - double(lo);
        return vals[lo] * (1.0 - t) + vals[hi] * t;
    }

    SceneRenderSettings MakeEvalSettings(ReflectionProbeStorageMode mode,
                                         GeometryVisibilityMode geoMode,
                                         bool enableSkybox = false) {
        SceneRenderSettings s{};
        s.GeometryRouteMode = geoMode;
        s.ProbeStorageMode = mode;
        s.ReflectionCaptureMaxProbesPerFrame = 4u;
        s.ReflectionCaptureMaxFacesPerFrame = 24u;
        s.EnableBindlessMaterials = true;
        s.EnableClusteredLighting = false;
        s.EnableShadows = false;
        s.EnableSkybox = enableSkybox;
        s.EnableGTAO = false;
        s.EnableSSR = false;
        s.EnablePlanarReflections = false;
        s.EnableToneMapping = true;
        s.EnableParticles = false;
        s.EnableStudioLightLobes = false;
        s.EnableTAA = false;
        return s;
    }

    RenderWorld BuildSmoothSkyEnvironment(uint64_t revision) {
        RenderWorld w{};
        w.SceneInstanceID = 8400u;
        w.SceneLifetimeEpoch = 1u;
        w.SceneRevision = revision;
        w.Skybox.Authored = true;
        w.Skybox.Enabled = true;
        w.Skybox.EnvironmentLighting = true;
        w.Skybox.Type = 0;
        w.Skybox.Intensity = 1.6f;
        w.Skybox.ZenithColor = { 0.25f, 0.55f, 1.55f, 1.0f };
        w.Skybox.HorizonColor = { 1.45f, 0.85f, 0.45f, 1.0f };
        w.Skybox.GroundColor = { 0.50f, 0.25f, 0.85f, 1.0f };
        w.Skybox.SunSize = 0.0f;
        w.Skybox.SunGlow = 0.0f;
        w.Skybox.SunDirection = glm::normalize(glm::vec4(0.35f, 0.45f, -0.75f, 0.0f));
        w.Skybox.SunColor = { 0.0f, 0.0f, 0.0f, 1.0f };
        return w;
    }

    // Continuous multi-zone emissive studio dome without high-frequency hard checkerboard noise,
    // plus soft emissive panels covering +X/-X/+Y/-Y/+Z/-Z so octahedral folds/poles/-Z corners are stressed smoothly.
    RenderWorld BuildStudioEnvironmentBase(uint64_t revision,
                                           const std::shared_ptr<RHIMesh>& cube,
                                           const std::shared_ptr<const RHIMeshView>& cubeView) {
        RenderWorld w{};
        w.SceneInstanceID = 8401u;
        w.SceneLifetimeEpoch = 1u;
        w.SceneRevision = revision;
        w.Skybox.Authored = true;
        w.Skybox.Enabled = false;
        w.Meshes.push_back(MakeMeshInstance(1001u, cube, cubeView, MakeEmissiveMaterial({ 1.6f, 0.35f, 0.20f }), {  9.0f,  0.0f,  0.0f }, { 0.5f, 18.0f, 18.0f }));
        w.Meshes.push_back(MakeMeshInstance(1002u, cube, cubeView, MakeEmissiveMaterial({ 0.20f, 1.3f,  1.8f  }), { -9.0f,  0.0f,  0.0f }, { 0.5f, 18.0f, 18.0f }));
        w.Meshes.push_back(MakeMeshInstance(1003u, cube, cubeView, MakeEmissiveMaterial({ 0.35f, 1.65f, 0.45f }), {  0.0f,  9.0f,  0.0f }, { 18.0f, 0.5f, 18.0f }));
        w.Meshes.push_back(MakeMeshInstance(1004u, cube, cubeView, MakeEmissiveMaterial({ 1.4f,  0.95f, 0.25f }), {  0.0f, -9.0f,  0.0f }, { 18.0f, 0.5f, 18.0f }));
        w.Meshes.push_back(MakeMeshInstance(1005u, cube, cubeView, MakeEmissiveMaterial({ 0.30f, 0.75f, 1.75f }), {  0.0f,  0.0f,  9.0f }, { 18.0f, 18.0f, 0.5f }));
        w.Meshes.push_back(MakeMeshInstance(1006u, cube, cubeView, MakeEmissiveMaterial({ 1.55f, 0.30f, 1.45f }), {  0.0f,  0.0f, -9.0f }, { 18.0f, 18.0f, 0.5f }));
        // Softbox panels over poles, seams, and corners
        w.Meshes.push_back(MakeMeshInstance(1007u, cube, cubeView, MakeEmissiveMaterial({ 1.2f,  2.4f,  3.6f  }), {  0.0f,  1.8f,  7.5f }, { 3.5f, 3.5f, 0.3f }));
        w.Meshes.push_back(MakeMeshInstance(1008u, cube, cubeView, MakeEmissiveMaterial({ 3.2f,  1.2f,  2.8f  }), {  0.0f,  0.0f, -7.5f }, { 3.5f, 3.5f, 0.3f }));
        w.Meshes.push_back(MakeMeshInstance(1009u, cube, cubeView, MakeEmissiveMaterial({ 1.0f,  3.2f,  1.2f  }), {  0.0f,  7.5f,  0.0f }, { 3.5f, 0.3f, 3.5f }));
        return w;
    }

    struct EvalSummary {
        std::string BackendName;
        std::string BuildConfig;
        std::string AdapterName;
        uint64_t DedicatedVRAMMB = 0;
        uint64_t TimestampFreqHz = 0;

        double MinPSNRFullLDR = 99.0;
        double MinPSNRFgLDR = 99.0;
        double MinPSNRFgHDR = 99.0;
        double MaxSeamRel = 0.0;
        double SmoothMinPSNRFgLDR = 99.0;
        double SmoothMaxSeamRel = 0.0;
        double ArchMinPSNRFgLDR = 99.0;
        double ArchMaxEdgeJumpRel = 0.0;
        double MaxGutterErr = 0.0;

        uint64_t DynCube128Bytes = 0;
        uint64_t DynOct256Bytes = 0;
        double DynVRAMSavingPct = 0.0;
        uint64_t StaticCube64Bytes = 0;
        uint64_t StaticOct128Bytes = 0;
        double StaticVRAMSavingPct = 0.0;

        double ConvCubeMedianMs = 0.0;
        double ConvCubeP95Ms = 0.0;
        double ConvOctMedianMs = 0.0;
        double ConvOctP95Ms = 0.0;
        double ConvDeltaPct = 0.0;

        double Fwd1080FrameCubeMedMs = 0.0;
        double Fwd1080FrameOctMedMs = 0.0;
        double Fwd1080PassCubeMedMs = 0.0;
        double Fwd1080PassOctMedMs = 0.0;
        double Fwd1080PassDeltaMs = 0.0;

        double Vis1080FrameCubeMedMs = 0.0;
        double Vis1080FrameOctMedMs = 0.0;
        double Vis1080PassCubeMedMs = 0.0;
        double Vis1080PassOctMedMs = 0.0;
        double Vis1080PassDeltaMs = 0.0;

        double Micro1080CubeMedMs = 0.0;
        double Micro1080CubeP95Ms = 0.0;
        double Micro1080OctMedMs = 0.0;
        double Micro1080OctP95Ms = 0.0;
        double Micro1080DeltaMs = 0.0;

        bool ReplacementAndFallbackPass = false;
        uint32_t ValidationErrorDelta = 0;

        bool Gate1VisualSeamPass = false;
        bool Gate2VRAMSavingPass = false;
        bool Gate3ConversionPass = false;
        bool Gate3SamplingPass = false;
        bool Gate4FallbackPass = false;
        bool PromoteRecommended = false;

        std::vector<std::string> DetailedRows;
    };

    bool RunIsolatedMicrobenchmark1080p(RHIDevice& device,
                                         const std::array<std::shared_ptr<RHITexture>, 4>& cubeTextures,
                                         const std::array<std::shared_ptr<RHITexture>, 4>& octTextures,
                                         const std::array<RenderReflectionProbe, 4>& probes,
                                         EvalSummary& summary) {
        constexpr uint32_t kW = 1920u;
        constexpr uint32_t kH = 1080u;
        constexpr uint32_t kWarmup = 8u;
        constexpr uint32_t kMeasured = 41u;

        const std::string shaderSource = R"(
#define KITE_REFLECTION_PROBE_CBUFFER_REGISTER b0
SamplerState u_EnvSampler : register(s0, space1);
TextureCube<float4> u_ReflectionProbeCube0 : register(t0, space4);
TextureCube<float4> u_ReflectionProbeCube1 : register(t1, space4);
TextureCube<float4> u_ReflectionProbeCube2 : register(t2, space4);
TextureCube<float4> u_ReflectionProbeCube3 : register(t3, space4);
Texture2D<float4>   u_ReflectionProbeOct0  : register(t4, space4);
Texture2D<float4>   u_ReflectionProbeOct1  : register(t5, space4);
Texture2D<float4>   u_ReflectionProbeOct2  : register(t6, space4);
Texture2D<float4>   u_ReflectionProbeOct3  : register(t7, space4);
[[vk::image_format("rgba16f")]]
RWTexture2D<float4> u_OutSample            : register(u0, space2);
#include "ReflectionProbeCommon.hlsli"

[numthreads(8, 8, 1)]
void ProbeSampleMicrobenchCS(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= 1920u || tid.y >= 1080u) return;
    float2 uv = (float2(tid.xy) + 0.5) / float2(1920.0, 1080.0);
    float theta = uv.x * 6.28318530718;
    float yDir = uv.y * 2.0 - 1.0;
    float radial = sqrt(max(1.0 - yDir * yDir, 0.0));
    float3 reflDir = float3(cos(theta) * radial, yDir, sin(theta) * radial);
    float3 worldPos = float3((uv.x - 0.5) * 4.0, (uv.y - 0.5) * 2.0, 0.0);
    float roughness = frac(uv.x * 5.0 + uv.y * 3.0);
    MultiProbeBlendResult res = EvaluateMultiProbeBlendHLSL(
        worldPos, reflDir, roughness, u_EnvSampler, float3(0.05, 0.08, 0.12));
    u_OutSample[tid.xy] = float4(res.BlendedEnvColor, res.ProbeCoverage);
}
)";

        RHIShaderCompileDesc compDesc{};
        compDesc.Source = shaderSource;
        compDesc.SourcePath = std::string(KITE_SHADER_DIR) + "/ProbeSampleMicrobench_inline.hlsl";
        compDesc.EntryPoint = "ProbeSampleMicrobenchCS";
        compDesc.Stage = RHIShaderStage::Compute;
        compDesc.Format = device.GetCapabilities().ActiveBackend == RHIType::Vulkan ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;
        compDesc.ShaderModel = "6_0";
        compDesc.HLSLVersion = "2021";
        compDesc.IncludeDirs = { KITE_SHADER_DIR };
        compDesc.Optimization = true;
        const auto compiled = RHIShaderCompiler::Get().Compile(compDesc);
        M24_EVAL_CHECK(compiled.Success && compiled.Bytecode.IsValid(), "Compile ProbeSampleMicrobenchCS: " + compiled.ErrorMessage);

        nri::RootDescriptorDesc rootCB{};
        rootCB.registerIndex = 0;
        rootCB.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootCB.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc samplerRange{};
        samplerRange.baseRegisterIndex = 0;
        samplerRange.descriptorNum = 1;
        samplerRange.descriptorType = nri::DescriptorType::SAMPLER;
        samplerRange.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc storageRange{};
        storageRange.baseRegisterIndex = 0;
        storageRange.descriptorNum = 1;
        storageRange.descriptorType = nri::DescriptorType::STORAGE_TEXTURE;
        storageRange.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc texRange{};
        texRange.baseRegisterIndex = 0;
        texRange.descriptorNum = 8;
        texRange.descriptorType = nri::DescriptorType::TEXTURE;
        texRange.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorSetDesc sets[3]{};
        sets[0].registerSpace = 1;
        sets[0].ranges = &samplerRange;
        sets[0].rangeNum = 1;
        sets[1].registerSpace = 2;
        sets[1].ranges = &storageRange;
        sets[1].rangeNum = 1;
        sets[2].registerSpace = 4;
        sets[2].ranges = &texRange;
        sets[2].rangeNum = 1;

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootDescriptors = &rootCB;
        layoutDesc.rootDescriptorNum = 1;
        layoutDesc.descriptorSets = sets;
        layoutDesc.descriptorSetNum = 3;
        layoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;

        RHIPipelineLayout pipeLayout;
        M24_EVAL_CHECK(pipeLayout.Init(layoutDesc), "Microbench layout init");

        RHIComputePipelineDesc psoDesc{};
        psoDesc.Layout = &pipeLayout;
        psoDesc.ComputeShader = compiled.Bytecode;
        auto pipeline = RHIPipelineCache::Get().GetOrCreateComputePipeline(psoDesc);
        M24_EVAL_CHECK(pipeline != nullptr, "Microbench PSO creation");

        RHISampler sampler;
        M24_EVAL_CHECK(sampler.Init(RHISamplerDesc::Trilinear(RHIAddressMode::ClampToEdge)), "Microbench sampler init");

        RHITexture outTex;
        M24_EVAL_CHECK(outTex.Init(RHITextureDesc::StorageTexture2D(kW, kH, RHITextureFormat::RGBA16_FLOAT, "Microbench1080pOut")) &&
                       outTex.IsValid(),
                       "Microbench 1080p output init");

        RHIDescriptorPoolDesc poolDesc{};
        poolDesc.MaxDescriptorSets = 3;
        poolDesc.MaxSamplers = 1;
        poolDesc.MaxStorageTextures = 1;
        poolDesc.MaxTextures = 8;
        RHIDescriptorPool pool;
        M24_EVAL_CHECK(pool.Init(poolDesc), "Microbench descriptor pool init");
        nri::DescriptorSet* sampSet = pool.AllocateDescriptorSet(pipeLayout, 0);
        nri::DescriptorSet* outSet = pool.AllocateDescriptorSet(pipeLayout, 1);
        nri::DescriptorSet* probeSet = pool.AllocateDescriptorSet(pipeLayout, 2);
        M24_EVAL_CHECK(sampSet && outSet && probeSet, "Microbench allocate sets");
        M24_EVAL_CHECK(pool.UpdateSampler(sampSet, 0, 0, sampler.GetNative()) &&
                       pool.UpdateStorageTexture(outSet, 0, 0, outTex.GetUAV()),
                       "Microbench update sampler/out");
        for (uint32_t i = 0u; i < 4u; ++i) {
            M24_EVAL_CHECK(cubeTextures[i] && cubeTextures[i]->IsValid() &&
                           octTextures[i] && octTextures[i]->IsValid() &&
                           pool.UpdateTexture(probeSet, 0, i, cubeTextures[i]->GetSRV()) &&
                           pool.UpdateTexture(probeSet, 0, 4u + i, octTextures[i]->GetSRV()),
                           "Microbench bind probe SRVs");
        }

        auto fillProbeCB = [&](bool octMode, RHIBuffer& outCB) -> bool {
            RHIReflectionProbeBufferData data{};
            data.Header = { 4u, 0u, 0u, 0u };
            data.Params = { 0.0f, 1.0f, 0.0f, 0.0f };
            for (uint32_t i = 0u; i < 4u; ++i) {
                auto& gp = data.Probes[i];
                gp.PositionAndShape = { probes[i].Position, 0.0f };
                gp.HalfExtentsAndRadius = { probes[i].BoxExtents, 10.0f };
                gp.Params = { 1.0f, 1.0f, 3.0f, 0.0f };
                gp.AxisX = { 1.0f, 0.0f, 0.0f, 0.0f };
                gp.AxisY = { 0.0f, 1.0f, 0.0f, 0.0f };
                gp.AxisZ = { 0.0f, 0.0f, 1.0f, 0.0f };
                const float maxLod = float((octMode ? octTextures[i]->GetMipCount() : cubeTextures[i]->GetMipCount()) - 1u);
                gp.PrefilterInfo = {
                    maxLod,
                    1.0f,
                    octMode ? 2.0f : 1.0f,
                    octMode ? float(octTextures[i]->GetWidth()) : 0.0f
                };
            }
            return outCB.Init(RHIBufferDesc::Constant(sizeof(data), RHIMemoryLocation::HostUpload,
                                                      octMode ? "MicrobenchProbeCB_Oct" : "MicrobenchProbeCB_Cube"),
                              &data);
        };

        RHIBuffer cbCube, cbOct;
        M24_EVAL_CHECK(fillProbeCB(false, cbCube) && fillProbeCB(true, cbOct), "Microbench constant buffers init");

        nri::QueryPool* qPool = nullptr;
        nri::QueryPoolDesc qpDesc{};
        qpDesc.queryType = nri::QueryType::TIMESTAMP;
        qpDesc.capacity = 2u;
        M24_EVAL_CHECK(device.GetNRICore().CreateQueryPool(*device.GetNRIDevice(), qpDesc, qPool) == nri::Result::SUCCESS && qPool,
                       "Microbench timestamp QueryPool init");
        RHIBufferDesc rbDesc{};
        rbDesc.Size = 2u * sizeof(uint64_t);
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "MicrobenchTimestampRB";
        RHIBuffer rbStamp;
        M24_EVAL_CHECK(rbStamp.Init(rbDesc),
                       "Microbench timestamp readback buffer init");

        std::vector<double> cubeMs, octMs;
        {
            const uint64_t freq = device.GetCapabilities().TimestampFrequencyHz;
            M24_EVAL_CHECK(freq > 0u, "TimestampFrequencyHz > 0");
            bool initBarriersDone = false;
            for (uint32_t iter = 0u; iter < kWarmup + kMeasured; ++iter) {
                for (uint32_t kind = 0u; kind < 2u; ++kind) {
                    RHIBuffer& cb = ((iter + kind) % 2u == 0u) ? cbCube : cbOct;
                    const bool isOct = (((iter + kind) % 2u) == 1u);
                    RHICommandBuffer cmd;
                    if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
                    if (!initBarriersDone) {
                        RHITextureBarrier b(outTex.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResourceStorage);
                        b.AfterStage = RHIPipelineStage::ComputeShader;
                        RHIBarrierGroup g;
                        g.AddTexture(b);
                        cmd.PipelineBarrier(g);
                        initBarriersDone = true;
                    }
                    device.GetNRICore().ResetQueries(*qPool, 0u, 2u);
                    device.GetNRICore().CmdEndQuery(*cmd.GetNative(), *qPool, 0u);
                    cmd.SetPipeline(pipeline);
                    cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, pipeLayout);
                    cmd.SetRootDescriptor(0, cb.GetCBV(), 0, nri::BindPoint::COMPUTE);
                    pool.Bind(cmd.GetNative());
                    RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0, sampSet, nri::BindPoint::COMPUTE);
                    RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 1, outSet, nri::BindPoint::COMPUTE);
                    RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 2, probeSet, nri::BindPoint::COMPUTE);
                    cmd.Dispatch((kW + 7u) / 8u, (kH + 7u) / 8u, 1u);
                    device.GetNRICore().CmdEndQuery(*cmd.GetNative(), *qPool, 1u);
                    device.GetNRICore().CmdCopyQueries(*cmd.GetNative(), *qPool, 0u, 2u, *rbStamp.GetNative(), 0ull);
                    M24_EVAL_CHECK(cmd.End() && cmd.Submit() &&
                                   device.WaitForCompletion(device.GetLastSubmittedToken()),
                                   "Microbench wait completion");
                    if (iter >= kWarmup) {
                        const void* mapped = rbStamp.Map();
                        M24_EVAL_CHECK(mapped != nullptr, "Microbench timestamp map");
                        uint64_t ts[2]{};
                        std::memcpy(ts, mapped, sizeof(ts));
                        rbStamp.Unmap();
                        if (ts[1] >= ts[0]) {
                            const double dtMs = (double(ts[1] - ts[0]) * 1000.0) / double(freq);
                            (isOct ? octMs : cubeMs).push_back(dtMs);
                        }
                    }
                }
            }
        }
        device.WaitIdle();
        rbStamp.Shutdown();
        if (qPool && device.GetNRICore().DestroyQueryPool) {
            device.GetNRICore().DestroyQueryPool(qPool);
            qPool = nullptr;
        }
        M24_EVAL_CHECK(cubeMs.size() == kMeasured && octMs.size() == kMeasured,
                       "Microbench 1080p interleaved sampling runs succeeded");

        summary.Micro1080CubeMedMs = ComputeMedian(cubeMs);
        summary.Micro1080CubeP95Ms = ComputePercentile(cubeMs, 0.95);
        summary.Micro1080OctMedMs = ComputeMedian(octMs);
        summary.Micro1080OctP95Ms = ComputePercentile(octMs, 0.95);
        summary.Micro1080DeltaMs = summary.Micro1080OctMedMs - summary.Micro1080CubeMedMs;
        return true;
    }

    bool WriteSummaryJson(const std::filesystem::path& outPath, const EvalSummary& s) {
        std::filesystem::create_directories(outPath.parent_path());
        std::ofstream os(outPath, std::ios::binary | std::ios::trunc);
        if (!os.is_open()) return false;
        os << std::fixed << std::setprecision(6);
        os << "{\n";
        os << "  \"backend\": \"" << s.BackendName << "\",\n";
        os << "  \"config\": \"" << s.BuildConfig << "\",\n";
        os << "  \"adapter\": \"" << s.AdapterName << "\",\n";
        os << "  \"dedicatedVRAMMB\": " << s.DedicatedVRAMMB << ",\n";
        os << "  \"timestampFreqHz\": " << s.TimestampFreqHz << ",\n";
        os << "  \"minPSNRFullLDR_dB\": " << s.MinPSNRFullLDR << ",\n";
        os << "  \"minPSNRFgLDR_dB\": " << s.MinPSNRFgLDR << ",\n";
        os << "  \"minPSNRFgHDR_dB\": " << s.MinPSNRFgHDR << ",\n";
        os << "  \"maxSeamDiscontinuityRel\": " << s.MaxSeamRel << ",\n";
        os << "  \"smoothMinPSNRFgLDR_dB\": " << s.SmoothMinPSNRFgLDR << ",\n";
        os << "  \"smoothMaxSeamRel\": " << s.SmoothMaxSeamRel << ",\n";
        os << "  \"archMinPSNRFgLDR_dB\": " << s.ArchMinPSNRFgLDR << ",\n";
        os << "  \"archMaxEdgeJumpRel\": " << s.ArchMaxEdgeJumpRel << ",\n";
        os << "  \"maxMipBorderGutterErr\": " << s.MaxGutterErr << ",\n";
        os << "  \"dynCube128Bytes\": " << s.DynCube128Bytes << ",\n";
        os << "  \"dynOct256Bytes\": " << s.DynOct256Bytes << ",\n";
        os << "  \"dynVRAMSavingPct\": " << s.DynVRAMSavingPct << ",\n";
        os << "  \"staticCube64Bytes\": " << s.StaticCube64Bytes << ",\n";
        os << "  \"staticOct128Bytes\": " << s.StaticOct128Bytes << ",\n";
        os << "  \"staticVRAMSavingPct\": " << s.StaticVRAMSavingPct << ",\n";
        os << "  \"convCubeMedianMs\": " << s.ConvCubeMedianMs << ",\n";
        os << "  \"convCubeP95Ms\": " << s.ConvCubeP95Ms << ",\n";
        os << "  \"convOctMedianMs\": " << s.ConvOctMedianMs << ",\n";
        os << "  \"convOctP95Ms\": " << s.ConvOctP95Ms << ",\n";
        os << "  \"convDeltaPct\": " << s.ConvDeltaPct << ",\n";
        os << "  \"fwd1080FrameCubeMedMs\": " << s.Fwd1080FrameCubeMedMs << ",\n";
        os << "  \"fwd1080FrameOctMedMs\": " << s.Fwd1080FrameOctMedMs << ",\n";
        os << "  \"fwd1080PassCubeMedMs\": " << s.Fwd1080PassCubeMedMs << ",\n";
        os << "  \"fwd1080PassOctMedMs\": " << s.Fwd1080PassOctMedMs << ",\n";
        os << "  \"fwd1080PassDeltaMs\": " << s.Fwd1080PassDeltaMs << ",\n";
        os << "  \"vis1080FrameCubeMedMs\": " << s.Vis1080FrameCubeMedMs << ",\n";
        os << "  \"vis1080FrameOctMedMs\": " << s.Vis1080FrameOctMedMs << ",\n";
        os << "  \"vis1080PassCubeMedMs\": " << s.Vis1080PassCubeMedMs << ",\n";
        os << "  \"vis1080PassOctMedMs\": " << s.Vis1080PassOctMedMs << ",\n";
        os << "  \"vis1080PassDeltaMs\": " << s.Vis1080PassDeltaMs << ",\n";
        os << "  \"micro1080CubeMedMs\": " << s.Micro1080CubeMedMs << ",\n";
        os << "  \"micro1080CubeP95Ms\": " << s.Micro1080CubeP95Ms << ",\n";
        os << "  \"micro1080OctMedMs\": " << s.Micro1080OctMedMs << ",\n";
        os << "  \"micro1080OctP95Ms\": " << s.Micro1080OctP95Ms << ",\n";
        os << "  \"micro1080DeltaMs\": " << s.Micro1080DeltaMs << ",\n";
        os << "  \"replacementAndFallbackPass\": " << (s.ReplacementAndFallbackPass ? "true" : "false") << ",\n";
        os << "  \"validationErrorDelta\": " << s.ValidationErrorDelta << ",\n";
        os << "  \"gate1VisualSeamPass\": " << (s.Gate1VisualSeamPass ? "true" : "false") << ",\n";
        os << "  \"gate2VRAMSavingPass\": " << (s.Gate2VRAMSavingPass ? "true" : "false") << ",\n";
        os << "  \"gate3ConversionPass\": " << (s.Gate3ConversionPass ? "true" : "false") << ",\n";
        os << "  \"gate3SamplingPass\": " << (s.Gate3SamplingPass ? "true" : "false") << ",\n";
        os << "  \"gate4FallbackPass\": " << (s.Gate4FallbackPass ? "true" : "false") << ",\n";
        os << "  \"promoteRecommended\": " << (s.PromoteRecommended ? "true" : "false") << ",\n";
        os << "  \"rows\": [\n";
        for (size_t i = 0; i < s.DetailedRows.size(); ++i) {
            os << "    \"" << s.DetailedRows[i] << "\"" << ((i + 1u < s.DetailedRows.size()) ? "," : "") << "\n";
        }
        os << "  ]\n";
        os << "}\n";
        return static_cast<bool>(os);
    }

    bool RunOctahedralEvaluation(RHIType backend, const std::filesystem::path& outputDir) {
        const char* backendName = (backend == RHIType::Vulkan) ? "vulkan" : "dx12";
#ifdef NDEBUG
        const char* configName = "Release";
#else
        const char* configName = "Debug";
#endif
        std::cout << "=== M24OctahedralEval (" << configName << " / " << backendName << ") ===\n";
        std::cout << "  [Frozen Gates] PSNR>=" << kGateMinPSNRdB << "dB, Seam<=" << kGateMaxSeamDiscontinuity
                  << ", VRAM>=" << kGateMinVRAMSavingPct << "%, Conv<=" << kGateMaxConversionDeltaPct
                  << "%, 1080pDelta<=" << kGateMax1080pSamplingDeltaMs << "ms, ValErr=0\n";

        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        M24_EVAL_CHECK(device.Init(devDesc), "RHIDevice::Init failed");
        const uint64_t errStart = Kite::RHI::GetRHIValidationErrorCount();
        const auto& caps = device.GetCapabilities();
        RHISceneRenderer renderer;
        EvalCleanupGuard cleanup{ &device, &renderer };
        M24_EVAL_CHECK(caps.TimestampFrequencyHz > 0u, "Native GPU timestamps required (TimestampFrequencyHz > 0)");

        FileSystem::SetAssetDirectory(outputDir);
        EvalSummary summary{};
        summary.BackendName = backendName;
        summary.BuildConfig = configName;
        summary.AdapterName = caps.AdapterName;
        summary.DedicatedVRAMMB = caps.DedicatedVideoMemory / (1024ull * 1024ull);
        summary.TimestampFreqHz = caps.TimestampFrequencyHz;

        M24_EVAL_CHECK(renderer.Init(device, false), "RHISceneRenderer::Init failed");

        const auto cube = RHIMesh::CreateCube(1.0f);
        const auto sphere = RHIMesh::CreateSphere(1.05f, 48u, 64u);
        M24_EVAL_CHECK(cube && cube->IsValid() && sphere && sphere->IsValid(), "Eval meshes valid");
        const auto cubeView = cube->CaptureView();
        const auto sphereView = sphere->CaptureView();

        // ---------------------------------------------------------------------
        // Section 1: Visual PSNR & Seam Discontinuity (512x512)
        // Roughness sweep {0.04, 0.15, 0.35, 0.65, 1.0} x 3 views (front, rear -Z corner, +Y pole)
        // + Box/Sphere parallax + 4-probe blend across CPUForward & VisibilityIndexed.
        // ---------------------------------------------------------------------
        constexpr uint32_t kVisualW = 512u;
        constexpr uint32_t kVisualH = 512u;
        RHITexture visColor, visDepth;
        cleanup.Textures.push_back(&visColor);
        cleanup.Textures.push_back(&visDepth);
        M24_EVAL_CHECK(visColor.Init(RHITextureDesc::RenderTarget2D(kVisualW, kVisualH, RHITextureFormat::RGBA16_FLOAT)) &&
                       visDepth.Init(RHITextureDesc::DepthStencil2D(kVisualW, kVisualH)),
                       "Eval 512x512 targets init");

        struct CamSpec {
            const char* Name;
            glm::vec3 Eye;
            glm::vec3 Target;
            glm::vec3 Up;
        };
        const std::array<CamSpec, 3> cams = {{
            { "Front_+Z_Seams",     { 0.0f, 0.0f,  2.75f }, { 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f } },
            { "Rear_-Z_4Corners",   { 0.0f, 0.0f, -2.75f }, { 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f } },
            { "Top_+Y_Pole_Equator",{ 2.65f, 0.75f, 0.0f }, { 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f } }
        }};

        uint64_t revCounter = 1u;
        const std::array<GeometryVisibilityMode, 2> geoModes = {
            GeometryVisibilityMode::CPUForward,
            GeometryVisibilityMode::VisibilityIndexed
        };

        // 1A: Smooth continuous HDR sky dome (measures true octahedral fold/pole/corner seams without sharp box edge artifacts)
        for (const float r : { 0.04f, 0.15f, 0.35f, 0.65f, 1.0f }) {
            RenderWorld rw = BuildSmoothSkyEnvironment(++revCounter);
            rw.Meshes.push_back(MakeMeshInstance(2000u, sphere, sphereView, MakeChromeMaterial(r), { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f }));
            RenderReflectionProbe p{};
            p.EntityID = 8100u;
            p.StableUUID = UUID(8100u);
            p.Position = { 0.0f, 1.8f, 0.0f };
            p.BoxExtents = { 8.5f, 8.5f, 8.5f };
            p.DynamicCapture = true;
            p.ParallaxCorrected = false;
            p.CaptureResolution = 128u;
            p.StorageMode = ReflectionProbeStorageMode::Auto;
            rw.ReflectionProbes.push_back(p);

            std::vector<glm::vec4> cubeLDR[2][3], octLDR[2][3], cubeHDR[2][3], octHDR[2][3];
            for (const auto storageMode : { ReflectionProbeStorageMode::Cubemap, ReflectionProbeStorageMode::Octahedral }) {
                for (size_t gi = 0u; gi < geoModes.size(); ++gi) {
                    for (size_t ci = 0u; ci < cams.size(); ++ci) {
                        PerspectiveCamera cam(50.0f, 1.0f, 0.1f, 60.0f);
                        cam.SetViewMatrix(glm::lookAtRH(cams[ci].Eye, cams[ci].Target, cams[ci].Up), cams[ci].Eye);
                        renderer.RenderWorldView(rw, cam, &visColor, &visDepth,
                                                 MakeEvalSettings(storageMode, geoModes[gi], true));
                        auto& dstLDR = (storageMode == ReflectionProbeStorageMode::Cubemap) ? cubeLDR[gi][ci] : octLDR[gi][ci];
                        auto& dstHDR = (storageMode == ReflectionProbeStorageMode::Cubemap) ? cubeHDR[gi][ci] : octHDR[gi][ci];
                        M24_EVAL_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle() &&
                                       ReadTexture2DRGBA16(visColor, dstLDR) &&
                                       renderer.GetIntermediateHDRTarget() &&
                                       ReadTexture2DRGBA16(*renderer.GetIntermediateHDRTarget(), dstHDR),
                                       "Eval smooth sky capture render");
                    }
                }
            }
            for (size_t gi = 0u; gi < geoModes.size(); ++gi) {
                const char* geoName = (gi == 0u) ? "Fwd" : "Vis";
                for (size_t ci = 0u; ci < cams.size(); ++ci) {
                    const auto m = ComputeParityMetrics(cubeLDR[gi][ci], octLDR[gi][ci],
                                                        cubeHDR[gi][ci], octHDR[gi][ci], kVisualW, kVisualH, 0.41);
                    summary.SmoothMinPSNRFgLDR = std::min(summary.SmoothMinPSNRFgLDR, m.ForegroundLDRPsnrDb);
                    summary.SmoothMaxSeamRel = std::max(summary.SmoothMaxSeamRel, m.MaxSeamDiscontinuityRel);
                    summary.MinPSNRFullLDR = std::min(summary.MinPSNRFullLDR, m.FullLDRPsnrDb);
                    summary.MinPSNRFgLDR = std::min(summary.MinPSNRFgLDR, m.ForegroundLDRPsnrDb);
                    summary.MinPSNRFgHDR = std::min(summary.MinPSNRFgHDR, m.ForegroundHDRPeakPsnrDb);
                    summary.MaxSeamRel = std::max(summary.MaxSeamRel, m.MaxSeamDiscontinuityRel);

                    std::ostringstream oss;
                    oss << std::fixed << std::setprecision(4)
                        << "SmoothSky " << geoName << " r=" << r << " view=" << cams[ci].Name
                        << " fullPSNR=" << m.FullLDRPsnrDb
                        << " fgLDR_PSNR=" << m.ForegroundLDRPsnrDb
                        << " fgHDR_PSNR=" << m.ForegroundHDRPeakPsnrDb
                        << " seamRel=" << m.MaxSeamDiscontinuityRel;
                    summary.DetailedRows.push_back(oss.str());
                    std::cout << "  [Visual] " << oss.str() << "\n";
                }
            }
        }

        // 1B: High-contrast studio room + emissive panels (measures sharp-edge architectural response & border gutters)
        for (const float r : { 0.04f, 0.15f, 0.35f, 0.65f, 1.0f }) {
            RenderWorld rw = BuildStudioEnvironmentBase(++revCounter, cube, cubeView);
            rw.Meshes.push_back(MakeMeshInstance(2001u, sphere, sphereView, MakeChromeMaterial(r), { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f }));
            RenderReflectionProbe p{};
            p.EntityID = 8101u;
            p.StableUUID = UUID(8101u);
            p.Position = { 0.0f, 1.8f, 0.0f };
            p.BoxExtents = { 8.5f, 8.5f, 8.5f };
            p.DynamicCapture = true;
            p.ParallaxCorrected = false;
            p.CaptureResolution = 128u;
            p.StorageMode = ReflectionProbeStorageMode::Auto;
            rw.ReflectionProbes.push_back(p);

            std::vector<glm::vec4> cubeLDR[2][3], octLDR[2][3], cubeHDR[2][3], octHDR[2][3];
            for (const auto storageMode : { ReflectionProbeStorageMode::Cubemap, ReflectionProbeStorageMode::Octahedral }) {
                for (size_t gi = 0u; gi < geoModes.size(); ++gi) {
                    for (size_t ci = 0u; ci < cams.size(); ++ci) {
                        PerspectiveCamera cam(50.0f, 1.0f, 0.1f, 60.0f);
                        cam.SetViewMatrix(glm::lookAtRH(cams[ci].Eye, cams[ci].Target, cams[ci].Up), cams[ci].Eye);
                        renderer.RenderWorldView(rw, cam, &visColor, &visDepth,
                                                 MakeEvalSettings(storageMode, geoModes[gi], false));
                        auto& dstLDR = (storageMode == ReflectionProbeStorageMode::Cubemap) ? cubeLDR[gi][ci] : octLDR[gi][ci];
                        auto& dstHDR = (storageMode == ReflectionProbeStorageMode::Cubemap) ? cubeHDR[gi][ci] : octHDR[gi][ci];
                        M24_EVAL_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle() &&
                                       ReadTexture2DRGBA16(visColor, dstLDR) &&
                                       renderer.GetIntermediateHDRTarget() &&
                                       ReadTexture2DRGBA16(*renderer.GetIntermediateHDRTarget(), dstHDR),
                                       "Eval visual capture render");
                    }
                }
                if (storageMode == ReflectionProbeStorageMode::Octahedral) {
                    const auto genOct = renderer.GetDynamicReflectionProbe(p);
                    if (genOct && genOct->Octahedral && genOct->Octahedral->IsValid()) {
                        for (uint32_t mip = 0u; mip < genOct->Octahedral->GetMipCount(); ++mip) {
                            summary.MaxGutterErr = std::max(
                                summary.MaxGutterErr,
                                double(VerifyOctahedralBorderGutterMaxError(*genOct->Octahedral, mip)));
                        }
                    }
                }
            }

            for (size_t gi = 0u; gi < geoModes.size(); ++gi) {
                const char* geoName = (gi == 0u) ? "Fwd" : "Vis";
                for (size_t ci = 0u; ci < cams.size(); ++ci) {
                    const auto m = ComputeParityMetrics(cubeLDR[gi][ci], octLDR[gi][ci],
                                                        cubeHDR[gi][ci], octHDR[gi][ci], kVisualW, kVisualH);
                    summary.ArchMinPSNRFgLDR = std::min(summary.ArchMinPSNRFgLDR, m.ForegroundLDRPsnrDb);
                    summary.ArchMaxEdgeJumpRel = std::max(summary.ArchMaxEdgeJumpRel, m.MaxSeamDiscontinuityRel);
                    summary.MinPSNRFullLDR = std::min(summary.MinPSNRFullLDR, m.FullLDRPsnrDb);
                    summary.MinPSNRFgLDR = std::min(summary.MinPSNRFgLDR, m.ForegroundLDRPsnrDb);
                    summary.MinPSNRFgHDR = std::min(summary.MinPSNRFgHDR, m.ForegroundHDRPeakPsnrDb);

                    std::ostringstream oss;
                    oss << std::fixed << std::setprecision(4)
                        << "ArchRoom " << geoName << " r=" << r << " view=" << cams[ci].Name
                        << " fullPSNR=" << m.FullLDRPsnrDb
                        << " fgLDR_PSNR=" << m.ForegroundLDRPsnrDb
                        << " fgHDR_PSNR=" << m.ForegroundHDRPeakPsnrDb
                        << " edgeJumpRel=" << m.MaxSeamDiscontinuityRel;
                    summary.DetailedRows.push_back(oss.str());
                    std::cout << "  [Visual] " << oss.str() << "\n";
                }
            }
        }

        // Parallax Box/Sphere + 4-probe blend parity check
        {
            RenderWorld mw = BuildStudioEnvironmentBase(++revCounter, cube, cubeView);
            mw.Meshes.push_back(MakeMeshInstance(2101u, sphere, sphereView, MakeChromeMaterial(0.15f), { -1.2f, 0.0f, 0.0f }, { 0.85f, 0.85f, 0.85f }));
            mw.Meshes.push_back(MakeMeshInstance(2102u, cube, cubeView, MakeChromeMaterial(0.35f), { 1.2f, 0.0f, 0.0f }, { 1.5f, 1.5f, 1.5f }));
            for (uint32_t pi = 0u; pi < 4u; ++pi) {
                RenderReflectionProbe pr{};
                pr.EntityID = 8200u + pi;
                pr.StableUUID = UUID(8200u + pi);
                pr.Position = { -1.8f + float(pi) * 1.2f, 1.6f, 0.0f };
                pr.Shape = (pi % 2u == 0u) ? 0 : 1; // 0: Box, 1: Sphere
                pr.BoxExtents = { 3.5f, 3.5f, 3.5f };
                pr.Radius = 3.5f;
                pr.BlendDistance = 2.0f;
                pr.DynamicCapture = true;
                pr.ParallaxCorrected = true;
                pr.CaptureResolution = 128u;
                pr.StorageMode = ReflectionProbeStorageMode::Auto;
                mw.ReflectionProbes.push_back(pr);
            }
            PerspectiveCamera cam(52.0f, 1.0f, 0.1f, 60.0f);
            cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.5f, 4.2f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                              glm::vec3(0.0f, 0.5f, 4.2f));
            for (const auto geoMode : { GeometryVisibilityMode::CPUForward, GeometryVisibilityMode::VisibilityIndexed }) {
                std::vector<glm::vec4> cubeLDR, octLDR, cubeHDR, octHDR;
                renderer.RenderWorldView(mw, cam, &visColor, &visDepth, MakeEvalSettings(ReflectionProbeStorageMode::Cubemap, geoMode));
                M24_EVAL_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle() &&
                               ReadTexture2DRGBA16(visColor, cubeLDR) &&
                               ReadTexture2DRGBA16(*renderer.GetIntermediateHDRTarget(), cubeHDR),
                               "Eval 4-probe Cube");
                renderer.RenderWorldView(mw, cam, &visColor, &visDepth, MakeEvalSettings(ReflectionProbeStorageMode::Octahedral, geoMode));
                M24_EVAL_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle() &&
                               ReadTexture2DRGBA16(visColor, octLDR) &&
                               ReadTexture2DRGBA16(*renderer.GetIntermediateHDRTarget(), octHDR),
                               "Eval 4-probe Oct");
                const auto m = ComputeParityMetrics(cubeLDR, octLDR, cubeHDR, octHDR, kVisualW, kVisualH);
                summary.ArchMinPSNRFgLDR = std::min(summary.ArchMinPSNRFgLDR, m.ForegroundLDRPsnrDb);
                summary.ArchMaxEdgeJumpRel = std::max(summary.ArchMaxEdgeJumpRel, m.MaxSeamDiscontinuityRel);
                summary.MinPSNRFullLDR = std::min(summary.MinPSNRFullLDR, m.FullLDRPsnrDb);
                summary.MinPSNRFgLDR = std::min(summary.MinPSNRFgLDR, m.ForegroundLDRPsnrDb);
                summary.MinPSNRFgHDR = std::min(summary.MinPSNRFgHDR, m.ForegroundHDRPeakPsnrDb);
                std::ostringstream oss;
                oss << std::fixed << std::setprecision(4)
                    << ((geoMode == GeometryVisibilityMode::CPUForward) ? "Fwd" : "Vis")
                    << " 4Probe+Parallax fullPSNR=" << m.FullLDRPsnrDb
                    << " fgLDR_PSNR=" << m.ForegroundLDRPsnrDb
                    << " seamRel=" << m.MaxSeamDiscontinuityRel;
                summary.DetailedRows.push_back(oss.str());
                std::cout << "  [Visual] " << oss.str() << "\n";
            }
        }

        // ---------------------------------------------------------------------
        // Section 2: Resident VRAM Footprint Measurement (>= 25% saving)
        // ---------------------------------------------------------------------
        summary.DynCube128Bytes = ReflectionCaptureContract::EstimateCubemapTextureBytes(128u, 5u, nri::Format::RGBA16_SFLOAT);
        summary.DynOct256Bytes = ReflectionCaptureContract::EstimateOctahedralTextureBytes(256u, 5u, nri::Format::RGBA16_SFLOAT);
        summary.DynVRAMSavingPct = 100.0 * double(summary.DynCube128Bytes - summary.DynOct256Bytes) / double(summary.DynCube128Bytes);
        summary.StaticCube64Bytes = ReflectionCaptureContract::EstimateCubemapTextureBytes(64u, 5u, nri::Format::RGBA16_SFLOAT);
        summary.StaticOct128Bytes = ReflectionCaptureContract::EstimateOctahedralTextureBytes(128u, 5u, nri::Format::RGBA16_SFLOAT);
        summary.StaticVRAMSavingPct = 100.0 * double(summary.StaticCube64Bytes - summary.StaticOct128Bytes) / double(summary.StaticCube64Bytes);
        {
            const auto stats = renderer.GetOctahedralPrefilterStats();
            M24_EVAL_CHECK(stats.OctahedralProbeCount >= 4u && stats.TotalOctahedralBytes > 0ull && stats.SavedVsCubemapBytes > 0ull,
                           "Eval live Octahedral VRAM telemetry active");
            std::cout << "  [VRAM] Cube128=" << summary.DynCube128Bytes << "B -> Oct256=" << summary.DynOct256Bytes
                      << "B (saving=" << summary.DynVRAMSavingPct << "%), Static Cube64=" << summary.StaticCube64Bytes
                      << "B -> Oct128=" << summary.StaticOct128Bytes << "B (saving=" << summary.StaticVRAMSavingPct << "%)\n";
        }

        // ---------------------------------------------------------------------
        // Section 5: Sliced replacement, forced allocation failure -> Cubemap fallback, toggle stability
        // ---------------------------------------------------------------------
        {
            renderer.ClearDynamicReflectionProbes();
            M24_EVAL_CHECK(device.WaitIdle(), "Fallback waitIdle");
            RenderWorld fbWorld = BuildStudioEnvironmentBase(++revCounter, cube, cubeView);
            fbWorld.Meshes.push_back(MakeMeshInstance(2501u, sphere, sphereView, MakeChromeMaterial(0.08f), { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f }));
            RenderReflectionProbe fbProbe{};
            fbProbe.EntityID = 8901u;
            fbProbe.StableUUID = UUID(8901u);
            fbProbe.Position = { 0.0f, 1.8f, 0.0f };
            fbProbe.BoxExtents = { 8.0f, 8.0f, 8.0f };
            fbProbe.DynamicCapture = true;
            fbProbe.CaptureResolution = 128u;
            fbProbe.StorageMode = ReflectionProbeStorageMode::Octahedral;
            fbWorld.ReflectionProbes.push_back(fbProbe);

            PerspectiveCamera cam(50.0f, 1.0f, 0.1f, 60.0f);
            cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 2.75f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                              glm::vec3(0.0f, 0.0f, 2.75f));

            auto sOct = MakeEvalSettings(ReflectionProbeStorageMode::Octahedral, GeometryVisibilityMode::CPUForward);
            renderer.RenderWorldView(fbWorld, cam, &visColor, &visDepth, sOct);
            M24_EVAL_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "Fallback baseline oct capture");

            auto sCube = MakeEvalSettings(ReflectionProbeStorageMode::Cubemap, GeometryVisibilityMode::CPUForward);
            for (int f = 0; f < 4; ++f) {
                renderer.RenderWorldView(fbWorld, cam, &visColor, &visDepth, (f % 2 == 0) ? sCube : sOct);
                M24_EVAL_CHECK(renderer.WasLastRenderSuccessful(), "Mode toggle render successful");
            }

            fbWorld.SceneRevision = ++revCounter;
            auto sSlice = sOct;
            sSlice.ReflectionCaptureMaxFacesPerFrame = 2u;
            bool injected = false;
            {
                Kite::RHI::ScopedRHIFault allocFault([&](std::string_view op) -> std::optional<nri::Result> {
                    if (op == "CreateTexture" && !injected &&
                        Kite::RHI::ScopedRHIOperation::Resource().starts_with("DynamicReflectionProbeOctahedral_")) {
                        injected = true;
                        return nri::Result::OUT_OF_MEMORY;
                    }
                    return {};
                });
                for (int step = 0; step < 4; ++step) {
                    renderer.RenderWorldView(fbWorld, cam, &visColor, &visDepth, sSlice);
                    M24_EVAL_CHECK(renderer.WasLastRenderSuccessful(), "Sliced fallback frame succeeded");
                }
            }
            M24_EVAL_CHECK(device.WaitIdle() && injected, "Forced Octahedral fallback fired");
            const auto stFb = renderer.GetDynamicReflectionProbeStatus(fbProbe);
            summary.ReplacementAndFallbackPass = stFb.has_value() &&
                stFb->HasGeneration &&
                stFb->EffectiveStorageMode == ReflectionProbeStorageMode::Cubemap &&
                stFb->FallbackReason.find("OCTAHEDRAL_ALLOCATION_FAILED") != std::string::npos;
            M24_EVAL_CHECK(summary.ReplacementAndFallbackPass, "Fallback status accurate");
        }

        // Shutdown validation-enabled Phase A cleanly, verify 0 validation errors, then run un-instrumented Phase B timing.
        device.WaitIdle();
        visColor.Shutdown();
        visDepth.Shutdown();
        renderer.Shutdown();
        const uint64_t valErrs = Kite::RHI::GetRHIValidationErrorCount();
        summary.ValidationErrorDelta = static_cast<uint32_t>(valErrs - errStart);
        device.WaitIdle();
        device.Shutdown();
        cleanup.Dismissed = true;
        M24_EVAL_CHECK(summary.ValidationErrorDelta == 0u,
                       "Validation errors delta=" + std::to_string(summary.ValidationErrorDelta));

        // ---------------------------------------------------------------------
        // Phase B: Un-instrumented Hardware Timing (EnableValidation = false)
        // ---------------------------------------------------------------------
        {
            RHIDeviceDesc benchDesc{};
            benchDesc.PreferredBackend = backend;
            benchDesc.AllowFallback = false;
            benchDesc.Headless = true;
            benchDesc.EnableValidation = false;
            benchDesc.EnableNRIValidation = false;
            M24_EVAL_CHECK(device.Init(benchDesc), "RHIDevice::Init (bench) failed");
            RHISceneRenderer benchRenderer;
            EvalCleanupGuard benchCleanup{ &device, &benchRenderer };
            M24_EVAL_CHECK(benchRenderer.Init(device, false), "RHISceneRenderer::Init (bench) failed");

            const auto bCube = RHIMesh::CreateCube(1.0f);
            const auto bSphere = RHIMesh::CreateSphere(1.05f, 48u, 64u);
            M24_EVAL_CHECK(bCube && bCube->IsValid() && bSphere && bSphere->IsValid(), "Bench meshes valid");
            const auto bCubeView = bCube->CaptureView();
            const auto bSphereView = bSphere->CaptureView();

            RHITexture convColor, convDepth;
            benchCleanup.Textures.push_back(&convColor);
            benchCleanup.Textures.push_back(&convDepth);
            M24_EVAL_CHECK(convColor.Init(RHITextureDesc::RenderTarget2D(kVisualW, kVisualH, RHITextureFormat::RGBA16_FLOAT)) &&
                           convDepth.Init(RHITextureDesc::DepthStencil2D(kVisualW, kVisualH)),
                           "Bench conv targets init");

            // Section 3: Interleaved GPU Prefilter Conversion Cost (Cube 128 vs Oct 256)
            {
                constexpr uint32_t kConvWarmup = 3u;
                constexpr uint32_t kConvMeasured = 15u;
                std::vector<double> convCubeMs, convOctMs;
                PerspectiveCamera cam(50.0f, 1.0f, 0.1f, 60.0f);
                cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 2.75f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                  glm::vec3(0.0f, 0.0f, 2.75f));

                for (uint32_t iter = 0u; iter < kConvWarmup + kConvMeasured; ++iter) {
                    for (uint32_t kind = 0u; kind < 2u; ++kind) {
                        const auto mode = ((iter + kind) % 2u == 0u)
                            ? ReflectionProbeStorageMode::Cubemap
                            : ReflectionProbeStorageMode::Octahedral;
                        benchRenderer.ClearDynamicReflectionProbes();
                        RenderWorld cw = BuildStudioEnvironmentBase(++revCounter, bCube, bCubeView);
                        cw.Meshes.push_back(MakeMeshInstance(2201u, bSphere, bSphereView, MakeChromeMaterial(0.15f), { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f }));
                        RenderReflectionProbe cp{};
                        cp.EntityID = 8301u;
                        cp.StableUUID = UUID(8301u);
                        cp.Position = { 0.0f, 1.8f, 0.0f };
                        cp.BoxExtents = { 8.0f, 8.0f, 8.0f };
                        cp.DynamicCapture = true;
                        cp.CaptureResolution = 128u;
                        cp.StorageMode = mode;
                        cw.ReflectionProbes.push_back(cp);

                        benchRenderer.RenderWorldView(cw, cam, &convColor, &convDepth,
                                                      MakeEvalSettings(mode, GeometryVisibilityMode::CPUForward));
                        M24_EVAL_CHECK(benchRenderer.WasLastRenderSuccessful() && device.WaitIdle(), "Bench conv render");
                        if (iter >= kConvWarmup) {
                            const auto st = benchRenderer.GetOctahedralPrefilterStats();
                            const double t = (mode == ReflectionProbeStorageMode::Cubemap)
                                ? st.LastCubemapPrefilterMs
                                : st.LastOctahedralPrefilterMs;
                            if (t > 0.0) {
                                (mode == ReflectionProbeStorageMode::Cubemap ? convCubeMs : convOctMs).push_back(t);
                            }
                        }
                    }
                }
                M24_EVAL_CHECK(convCubeMs.size() == kConvMeasured && convOctMs.size() == kConvMeasured,
                               "Eval GPU conversion timestamps captured");
                summary.ConvCubeMedianMs = ComputeMedian(convCubeMs);
                summary.ConvCubeP95Ms = ComputePercentile(convCubeMs, 0.95);
                summary.ConvOctMedianMs = ComputeMedian(convOctMs);
                summary.ConvOctP95Ms = ComputePercentile(convOctMs, 0.95);
                summary.ConvDeltaPct = (summary.ConvCubeMedianMs > 1e-6)
                    ? ((summary.ConvOctMedianMs - summary.ConvCubeMedianMs) / summary.ConvCubeMedianMs) * 100.0
                    : 0.0;
                std::cout << "  [Conv] Cube128 med=" << summary.ConvCubeMedianMs << "ms (p95=" << summary.ConvCubeP95Ms
                          << "), Oct256 med=" << summary.ConvOctMedianMs << "ms (p95=" << summary.ConvOctP95Ms
                          << "), delta=" << summary.ConvDeltaPct << "%\n";
            }

            // Section 4: 1920x1080 ABBA Scene Benchmark + Interleaved Microbenchmark
            {
                constexpr uint32_t kBW = 1920u;
                constexpr uint32_t kBH = 1080u;
                constexpr uint32_t kBlockWarmup = 6u;
                constexpr uint32_t kBlockMeasured = 16u; // ABBA => 32 samples per mode

                RHITexture color1080, depth1080;
                benchCleanup.Textures.push_back(&color1080);
                benchCleanup.Textures.push_back(&depth1080);
                M24_EVAL_CHECK(color1080.Init(RHITextureDesc::RenderTarget2D(kBW, kBH, RHITextureFormat::RGBA16_FLOAT)) &&
                               depth1080.Init(RHITextureDesc::DepthStencil2D(kBW, kBH)),
                               "Bench 1080p render targets init");

                RenderWorld benchWorld = BuildStudioEnvironmentBase(++revCounter, bCube, bCubeView);
                uint32_t nextMeshId = 3000u;
                for (int row = 0; row < 4; ++row) {
                    for (int col = 0; col < 4; ++col) {
                        const float rx = (float(col) - 1.5f) * 2.1f;
                        const float ry = (float(row) - 1.5f) * 1.4f;
                        const float rough = 0.04f + 0.24f * float(row);
                        benchWorld.Meshes.push_back(MakeMeshInstance(
                            nextMeshId++, bSphere, bSphereView, MakeChromeMaterial(rough),
                            { rx, ry, 0.0f }, { 0.85f, 0.85f, 0.85f }));
                    }
                }
                std::array<RenderReflectionProbe, 4> benchProbes{};
                for (uint32_t pi = 0u; pi < 4u; ++pi) {
                    auto& pr = benchProbes[pi];
                    pr.EntityID = 8500u + pi;
                    pr.StableUUID = UUID(8500u + pi);
                    pr.Position = { -2.4f + float(pi) * 1.6f, 2.0f, 0.0f };
                    pr.BoxExtents = { 6.0f, 6.0f, 6.0f };
                    pr.BlendDistance = 3.0f;
                    pr.DynamicCapture = true;
                    pr.ParallaxCorrected = true;
                    pr.CaptureResolution = 128u;
                    pr.StorageMode = ReflectionProbeStorageMode::Auto;
                    benchWorld.ReflectionProbes.push_back(pr);
                }

                PerspectiveCamera cam1080(52.0f, float(kBW) / float(kBH), 0.1f, 80.0f);
                cam1080.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 6.5f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                      glm::vec3(0.0f, 0.0f, 6.5f));

                std::array<std::shared_ptr<RHITexture>, 4> retainedCubeTextures{};
                std::array<std::shared_ptr<RHITexture>, 4> retainedOctTextures{};

                auto captureProbesForMode = [&](ReflectionProbeStorageMode mode) -> bool {
                    benchRenderer.ClearDynamicReflectionProbes();
                    if (!device.WaitIdle()) return false;
                    benchRenderer.RenderWorldView(benchWorld, cam1080, &color1080, &depth1080,
                                                  MakeEvalSettings(mode, GeometryVisibilityMode::CPUForward));
                    if (!benchRenderer.WasLastRenderSuccessful() || !device.WaitIdle()) return false;
                    for (uint32_t pi = 0u; pi < 4u; ++pi) {
                        const auto gen = benchRenderer.GetDynamicReflectionProbe(benchProbes[pi]);
                        if (!gen || gen->EffectiveStorageMode != mode) return false;
                        if (mode == ReflectionProbeStorageMode::Cubemap) {
                            if (!gen->Cubemap || !gen->Cubemap->IsValid()) return false;
                            retainedCubeTextures[pi] = gen->Cubemap;
                        } else {
                            if (!gen->Octahedral || !gen->Octahedral->IsValid()) return false;
                            retainedOctTextures[pi] = gen->Octahedral;
                        }
                    }
                    return true;
                };

                auto runBlock1080 = [&](ReflectionProbeStorageMode mode,
                                        GeometryVisibilityMode geoMode,
                                        const char* targetPassName,
                                        std::vector<double>& frameSamples,
                                        std::vector<double>& passSamples) -> bool {
                    const auto settings = MakeEvalSettings(mode, geoMode);
                    RHICompletionToken prevToken{};
                    const size_t startCount = frameSamples.size();
                    auto harvest = [&](RHICompletionToken expected) {
                        const auto& gf = benchRenderer.GetLastGPUTimingFrame();
                        if (gf.Completion != expected || gf.Validity != DiagnosticValidity::Valid) return;
                        frameSamples.push_back(gf.Milliseconds);
                        for (const auto& p : gf.Passes) {
                            if (p.Name == targetPassName && p.Validity == DiagnosticValidity::Valid) {
                                passSamples.push_back(p.Milliseconds);
                                break;
                            }
                        }
                    };
                    for (uint32_t f = 0u; f < kBlockWarmup + kBlockMeasured; ++f) {
                        if (prevToken && !device.WaitForCompletion(prevToken)) return false;
                        benchRenderer.RenderWorldView(benchWorld, cam1080, &color1080, &depth1080, settings);
                        if (!benchRenderer.WasLastRenderSuccessful()) return false;
                        if (f > kBlockWarmup) {
                            harvest(prevToken);
                        }
                        prevToken = benchRenderer.GetLastCompletion();
                    }
                    if (prevToken && !device.WaitForCompletion(prevToken)) return false;
                    benchRenderer.RenderWorldView(benchWorld, cam1080, &color1080, &depth1080, settings);
                    if (!benchRenderer.WasLastRenderSuccessful()) return false;
                    harvest(prevToken);
                    if (!device.WaitIdle()) return false;
                    return (frameSamples.size() - startCount == kBlockMeasured) &&
                           (passSamples.size() - startCount == kBlockMeasured);
                };

                std::vector<double> fwdCubeF, fwdCubeP, fwdOctF, fwdOctP;
                std::vector<double> visCubeF, visCubeP, visOctF, visOctP;

                // ABBA sequence: Cube -> Oct -> Oct -> Cube
                M24_EVAL_CHECK(captureProbesForMode(ReflectionProbeStorageMode::Cubemap) &&
                               runBlock1080(ReflectionProbeStorageMode::Cubemap, GeometryVisibilityMode::CPUForward, "OpaqueAndSky", fwdCubeF, fwdCubeP) &&
                               runBlock1080(ReflectionProbeStorageMode::Cubemap, GeometryVisibilityMode::VisibilityIndexed, "VisBufferResolve", visCubeF, visCubeP),
                               "1080p ABBA Block A1");
                M24_EVAL_CHECK(captureProbesForMode(ReflectionProbeStorageMode::Octahedral) &&
                               runBlock1080(ReflectionProbeStorageMode::Octahedral, GeometryVisibilityMode::CPUForward, "OpaqueAndSky", fwdOctF, fwdOctP) &&
                               runBlock1080(ReflectionProbeStorageMode::Octahedral, GeometryVisibilityMode::VisibilityIndexed, "VisBufferResolve", visOctF, visOctP) &&
                               runBlock1080(ReflectionProbeStorageMode::Octahedral, GeometryVisibilityMode::CPUForward, "OpaqueAndSky", fwdOctF, fwdOctP) &&
                               runBlock1080(ReflectionProbeStorageMode::Octahedral, GeometryVisibilityMode::VisibilityIndexed, "VisBufferResolve", visOctF, visOctP),
                               "1080p ABBA Block B1+B2");
                M24_EVAL_CHECK(captureProbesForMode(ReflectionProbeStorageMode::Cubemap) &&
                               runBlock1080(ReflectionProbeStorageMode::Cubemap, GeometryVisibilityMode::CPUForward, "OpaqueAndSky", fwdCubeF, fwdCubeP) &&
                               runBlock1080(ReflectionProbeStorageMode::Cubemap, GeometryVisibilityMode::VisibilityIndexed, "VisBufferResolve", visCubeF, visCubeP),
                               "1080p ABBA Block A2");

                summary.Fwd1080FrameCubeMedMs = ComputeMedian(fwdCubeF);
                summary.Fwd1080FrameOctMedMs = ComputeMedian(fwdOctF);
                summary.Fwd1080PassCubeMedMs = ComputeMedian(fwdCubeP);
                summary.Fwd1080PassOctMedMs = ComputeMedian(fwdOctP);
                summary.Fwd1080PassDeltaMs = summary.Fwd1080PassOctMedMs - summary.Fwd1080PassCubeMedMs;

                summary.Vis1080FrameCubeMedMs = ComputeMedian(visCubeF);
                summary.Vis1080FrameOctMedMs = ComputeMedian(visOctF);
                summary.Vis1080PassCubeMedMs = ComputeMedian(visCubeP);
                summary.Vis1080PassOctMedMs = ComputeMedian(visOctP);
                summary.Vis1080PassDeltaMs = summary.Vis1080PassOctMedMs - summary.Vis1080PassCubeMedMs;

                std::cout << "  [1080p Fwd] OpaqueAndSky Cube=" << summary.Fwd1080PassCubeMedMs
                          << "ms Oct=" << summary.Fwd1080PassOctMedMs << "ms delta=" << summary.Fwd1080PassDeltaMs << "ms\n";
                std::cout << "  [1080p Vis] VisBufferResolve Cube=" << summary.Vis1080PassCubeMedMs
                          << "ms Oct=" << summary.Vis1080PassOctMedMs << "ms delta=" << summary.Vis1080PassDeltaMs << "ms\n";

                M24_EVAL_CHECK(RunIsolatedMicrobenchmark1080p(device, retainedCubeTextures, retainedOctTextures, benchProbes, summary),
                               "1080p isolated probe-sampling microbenchmark");
                std::cout << "  [Microbench 1080p] Cube med=" << summary.Micro1080CubeMedMs << "ms (p95=" << summary.Micro1080CubeP95Ms
                          << "), Oct med=" << summary.Micro1080OctMedMs << "ms (p95=" << summary.Micro1080OctP95Ms
                          << "), delta=" << summary.Micro1080DeltaMs << "ms\n";
                device.WaitIdle();
                color1080.Shutdown();
                depth1080.Shutdown();
            }

            device.WaitIdle();
            benchCleanup.Textures.clear();
            convColor.Shutdown();
            convDepth.Shutdown();
            benchRenderer.Shutdown();
            device.WaitIdle();
            device.Shutdown();
            benchCleanup.Dismissed = true;
        }

        summary.Gate1VisualSeamPass =
            (summary.MinPSNRFgLDR >= kGateMinPSNRdB) &&
            (summary.SmoothMaxSeamRel <= kGateMaxSeamDiscontinuity) &&
            (summary.MaxGutterErr <= 1e-3);
        summary.Gate2VRAMSavingPass =
            (summary.DynVRAMSavingPct >= kGateMinVRAMSavingPct) &&
            (summary.StaticVRAMSavingPct >= kGateMinVRAMSavingPct);
        summary.Gate3ConversionPass = (summary.ConvDeltaPct <= kGateMaxConversionDeltaPct);
        summary.Gate3SamplingPass =
            (summary.Fwd1080PassDeltaMs <= kGateMax1080pSamplingDeltaMs) &&
            (summary.Vis1080PassDeltaMs <= kGateMax1080pSamplingDeltaMs) &&
            (summary.Micro1080DeltaMs <= kGateMax1080pSamplingDeltaMs);
        summary.Gate4FallbackPass = summary.ReplacementAndFallbackPass && (summary.ValidationErrorDelta == 0u);
        summary.PromoteRecommended =
            summary.Gate1VisualSeamPass &&
            summary.Gate2VRAMSavingPass &&
            summary.Gate3ConversionPass &&
            summary.Gate3SamplingPass &&
            summary.Gate4FallbackPass;

        const std::filesystem::path jsonPath =
            outputDir / (std::string("m24_octahedral_eval_") + configName + "_" + backendName + ".json");
        M24_EVAL_CHECK(WriteSummaryJson(jsonPath, summary), "Write evaluation JSON report");

        std::cout << "  [Verdict] Gate1(Visual/Seam)=" << (summary.Gate1VisualSeamPass ? "PASS" : "FAIL")
                  << " [smoothMinPSNR=" << summary.SmoothMinPSNRFgLDR
                  << "dB, smoothSeam=" << summary.SmoothMaxSeamRel
                  << ", archMinPSNR=" << summary.ArchMinPSNRFgLDR
                  << "dB, maxGutterErr=" << summary.MaxGutterErr << "]"
                  << " Gate2(VRAM)=" << (summary.Gate2VRAMSavingPass ? "PASS" : "FAIL")
                  << " Gate3(Conv)=" << (summary.Gate3ConversionPass ? "PASS" : "FAIL")
                  << " Gate3(Sample1080p)=" << (summary.Gate3SamplingPass ? "PASS" : "FAIL")
                  << " Gate4(Fallback)=" << (summary.Gate4FallbackPass ? "PASS" : "FAIL")
                  << " => " << (summary.PromoteRecommended ? "PROMOTE" : "HOLD (CUBEMAP DEFAULT)") << "\n";
        std::cout << "PASS M24OctahedralEval_" << backendName << "\n";
        return true;
    }
} // namespace

int main(int argc, char** argv) {
    const std::string mode = (argc > 1) ? argv[1] : "dx12";
    const std::filesystem::path outDir = (argc > 2)
        ? std::filesystem::path(argv[2])
        : (std::filesystem::current_path() / "M24OctahedralEval_out");
    if (mode == "dx12") {
        return RunOctahedralEvaluation(Kite::RHI::RHIType::Direct3D12, outDir) ? 0 : 1;
    }
    if (mode == "vulkan") {
        return RunOctahedralEvaluation(Kite::RHI::RHIType::Vulkan, outDir) ? 0 : 1;
    }
    std::cerr << "Usage: KiteM24OctahedralEvalTests [dx12|vulkan] [outDir]\n";
    return 1;
}
