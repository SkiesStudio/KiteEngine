#include "OcclusionTestSupport.hpp"
#include "RHIReadback.hpp"
#include <Kite/Components.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/ScenePassConstants.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/VisBufferBinningData.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/VisibilityBufferPass.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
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
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#define M24_REFL_CHECK(cond, msg)                                                              \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";    \
            return false;                                                                      \
        }                                                                                      \
    } while (0)

namespace {
    using namespace Kite;
    using namespace Kite::RHI;

    void EncodeRGBEPixel(const glm::vec3& color, unsigned char outPixel[4]) {
        outPixel[0] = outPixel[1] = outPixel[2] = outPixel[3] = 0;
        const float maximum = std::max({ color.x, color.y, color.z });
        if (maximum > 1e-6f) {
            int exponent = 0;
            const float scale = std::frexp(maximum, &exponent) * 256.0f / maximum;
            outPixel[0] = static_cast<unsigned char>(std::clamp(color.x * scale, 0.0f, 255.0f));
            outPixel[1] = static_cast<unsigned char>(std::clamp(color.y * scale, 0.0f, 255.0f));
            outPixel[2] = static_cast<unsigned char>(std::clamp(color.z * scale, 0.0f, 255.0f));
            outPixel[3] = static_cast<unsigned char>(exponent + 128);
        }
    }

    template <typename Fn>
    bool WriteHDRImageFile(const std::filesystem::path& path, uint32_t width, uint32_t height, Fn&& colorAtUV) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream file(path, std::ios::binary);
        if (!file.is_open()) return false;
        file << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y " << height << " +X " << width << "\n";
        for (uint32_t y = 0u; y < height; ++y) {
            const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(height);
            for (uint32_t x = 0u; x < width; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(width);
                unsigned char pixel[4]{};
                EncodeRGBEPixel(colorAtUV(u, v), pixel);
                file.write(reinterpret_cast<const char*>(pixel), 4);
            }
        }
        return static_cast<bool>(file);
    }

    bool WriteSolidHDRFile(const std::filesystem::path& path, const glm::vec3& color) {
        return WriteHDRImageFile(path, 32u, 16u, [&](float, float) { return color; });
    }

    std::shared_ptr<RHIMaterial> MakeChromeMaterial(float roughness = 0.04f, float metallic = 1.0f) {
        RHIMaterialDesc desc{};
        desc.ShadingModel = RHIShadingModel::SolidColor;
        desc.SurfaceType = SurfaceType::Opaque;
        desc.CullMode = CullMode::None;
        desc.BaseColor = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f);
        desc.Metallic = metallic;
        desc.Roughness = roughness;
        return std::make_shared<RHIMaterial>(desc);
    }

    std::shared_ptr<RHIMaterial> MakeEmissiveMaterial(const glm::vec3& color, float intensity = 1.0f, CullMode cull = CullMode::None) {
        RHIMaterialDesc desc{};
        desc.ShadingModel = RHIShadingModel::SolidColor;
        desc.SurfaceType = SurfaceType::Opaque;
        desc.CullMode = cull;
        desc.BaseColor = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
        desc.Roughness = 1.0f;
        desc.Metallic = 0.0f;
        desc.EmissiveColor = color;
        desc.EmissiveIntensity = intensity;
        return std::make_shared<RHIMaterial>(desc);
    }

    RenderMeshInstance MakeBoxInstance(uint32_t entityID,
                                       const std::shared_ptr<RHIMesh>& mesh,
                                       const std::shared_ptr<const RHIMeshView>& meshView,
                                       const std::shared_ptr<RHIMaterial>& material,
                                       const glm::vec3& position,
                                       const glm::vec3& scale,
                                       bool castsShadows = false) {
        RenderMeshInstance inst{};
        inst.EntityID = entityID;
        inst.StableUUID = entityID;
        inst.NativeMesh = mesh;
        inst.NativeView = meshView;
        inst.Material.RHIMaterialAsset = material;
        inst.Material.AlbedoColor = material->GetDesc().BaseColor;
        inst.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), position), scale);
        inst.CastsShadows = castsShadows;
        return inst;
    }

    bool ReadTexture2DRGBA16(RHITexture& texture, std::vector<glm::vec4>& pixels) {
        if (!texture.IsValid() || texture.GetFormat() != RHITextureFormat::RGBA16_FLOAT) {
            return false;
        }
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
        if (!readback.Init(desc) || !cmd.Init() || !cmd.Begin()) {
            return false;
        }

        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        region.planes = nri::PlaneBits::COLOR;

        cmd.TransitionTexture(texture.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::CopySource);
        cmd.ReadbackTextureToBuffer(*readback.GetNative(), layout, *texture.GetNative(), region);
        cmd.TransitionTexture(texture.GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) {
            return false;
        }

        const auto* data = static_cast<const uint8_t*>(readback.Map());
        if (!data) return false;
        pixels.resize(size_t(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            for (uint32_t x = 0u; x < w; ++x) {
                uint32_t packed[2]{};
                std::memcpy(packed, data + size_t(y) * layout.rowPitch + size_t(x) * 8u, 8);
                pixels[size_t(y) * w + x] = glm::vec4(
                    glm::unpackHalf2x16(packed[0]),
                    glm::unpackHalf2x16(packed[1]));
            }
        }
        readback.Unmap();
        return true;
    }

    bool ProjectWorldToPixel(const PerspectiveCamera& camera,
                             uint32_t width,
                             uint32_t height,
                             const glm::vec3& worldPos,
                             uint32_t& outX,
                             uint32_t& outY) {
        const glm::vec4 clip = camera.GetViewProjectionMatrix() * glm::vec4(worldPos, 1.0f);
        if (clip.w <= 1e-4f) return false;
        const glm::vec3 ndc = glm::vec3(clip) / clip.w;
        const float u = ndc.x * 0.5f + 0.5f;
        const float v = 0.5f - ndc.y * 0.5f;
        if (u <= 0.02f || u >= 0.98f || v <= 0.02f || v >= 0.98f) return false;
        outX = static_cast<uint32_t>(std::clamp(u * static_cast<float>(width), 0.0f, static_cast<float>(width - 1u)));
        outY = static_cast<uint32_t>(std::clamp(v * static_cast<float>(height), 0.0f, static_cast<float>(height - 1u)));
        return true;
    }

    glm::vec3 AverageRegion(const std::vector<glm::vec4>& pixels,
                            uint32_t width,
                            uint32_t x0, uint32_t y0,
                            uint32_t x1, uint32_t y1) {
        glm::vec3 sum(0.0f);
        uint32_t count = 0u;
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x < x1; ++x) {
                sum += glm::vec3(pixels[size_t(y) * width + x]);
                ++count;
            }
        }
        return count > 0u ? (sum / static_cast<float>(count)) : glm::vec3(0.0f);
    }

    glm::vec3 SampleWindowAroundPixel(const std::vector<glm::vec4>& pixels,
                                      uint32_t width,
                                      uint32_t height,
                                      uint32_t cx,
                                      uint32_t cy,
                                      uint32_t halfExtent = 2u) {
        const uint32_t x0 = cx > halfExtent ? cx - halfExtent : 0u;
        const uint32_t y0 = cy > halfExtent ? cy - halfExtent : 0u;
        const uint32_t x1 = std::min(width, cx + halfExtent + 1u);
        const uint32_t y1 = std::min(height, cy + halfExtent + 1u);
        return AverageRegion(pixels, width, x0, y0, x1, y1);
    }

    float MeanRGBDiff(const std::vector<glm::vec4>& a, const std::vector<glm::vec4>& b) {
        if (a.size() != b.size() || a.empty()) return 1e9f;
        double sum = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            sum += (std::abs(a[i].r - b[i].r) + std::abs(a[i].g - b[i].g) + std::abs(a[i].b - b[i].b)) / 3.0;
        }
        return static_cast<float>(sum / static_cast<double>(a.size()));
    }

    float MaxRGBDiff(const std::vector<glm::vec4>& a, const std::vector<glm::vec4>& b) {
        if (a.size() != b.size() || a.empty()) return 1e9f;
        float mx = 0.0f;
        for (size_t i = 0u; i < a.size(); ++i) {
            mx = std::max(mx, std::abs(a[i].r - b[i].r));
            mx = std::max(mx, std::abs(a[i].g - b[i].g));
            mx = std::max(mx, std::abs(a[i].b - b[i].b));
        }
        return mx;
    }

    std::shared_ptr<RHIViewTargets> BuildTargetsForSettings(const RHIDevice& device,
                                                            const SceneRenderSettings& reqSettings,
                                                            uint32_t width,
                                                            uint32_t height,
                                                            RHITextureFormat colorFmt = RHITextureFormat::RGBA8_UNORM) {
        const auto backendPolicy = RenderBackendPolicy::FromDevice(device.GetCapabilities());
        const auto effective = ViewTargetContract::ResolveEffectiveSettings(
            backendPolicy.ResolveSettings(reqSettings), false, true, nullptr);
        ViewTargetContract::ViewTargetPolicyInput ti{};
        ti.Width = width;
        ti.Height = height;
        ti.ColorFormat = colorFmt;
        ti.DepthFormat = RHITextureFormat::D32_FLOAT;
        ti.EnableDepth = true;
        ti.OwnPrimary = true;
        ti.IsSubCapture = false;
        ti.WantsSubsurface = false;
        const RHIViewTargetDesc desc = ViewTargetContract::BuildViewTargetDesc(effective, ti);
        auto vt = std::make_shared<RHIViewTargets>();
        if (!vt->Configure(desc, nullptr, nullptr, FroxelHistoryPolicy::AllowStaticFog)) {
            return nullptr;
        }
        return vt;
    }

    bool TestCPU() {
        M24_REFL_CHECK(kVisResolveFlagWriteReflectionOutputs == (1u << 4),
                       "kVisResolveFlagWriteReflectionOutputs must equal (1u << 4)");
        M24_REFL_CHECK(kVisBinClassifyFlagWriteReflection == (1u << 4),
                       "kVisBinClassifyFlagWriteReflection must equal (1u << 4)");

        VisResolveDispatchInputs def{};
        M24_REFL_CHECK(def.OutReflectionEnvironment == nullptr &&
                       def.OutReflectionResponse == nullptr &&
                       def.ForwardOcclusionSRV == nullptr &&
                       def.ForwardOcclusionDepthSRV == nullptr &&
                       def.DDGIIrradianceSRV == nullptr &&
                       def.DDGIDistanceSRV == nullptr,
                       "VisResolveDispatchInputs reflection/occlusion/DDGI slots default to nullptr");
        for (const auto* s : def.ReflectionProbeCubeSRVs) {
            M24_REFL_CHECK(s == nullptr, "ReflectionProbeCubeSRVs entries default to nullptr");
        }

        // M24-B1.2: FilterCaptureWorld decal/particle/overlay/probe exclusions & CachedWorldMeshStamps decal hashing
        {
            RenderWorld srcWorld{};
            srcWorld.SceneInstanceID = 6401u;
            srcWorld.SceneLifetimeEpoch = 1u;
            srcWorld.SceneRevision = 10u;

            RenderMeshInstance opaqueMesh{};
            opaqueMesh.EntityID = 101u;
            opaqueMesh.DecalReceiverMask = 0x05u;
            srcWorld.Meshes.push_back(opaqueMesh);

            RenderDecalVolume runtimeDecal{};
            runtimeDecal.EntityID = 201u;
            runtimeDecal.StableUUID = UUID(201u);
            runtimeDecal.MaterialPath = "materials/decal_rt.kiteasset";
            runtimeDecal.Opacity = 0.8f;
            runtimeDecal.EditorOnly = false;
            srcWorld.Decals.push_back(runtimeDecal);

            RenderDecalVolume editorDecal{};
            editorDecal.EntityID = 202u;
            editorDecal.StableUUID = UUID(202u);
            editorDecal.MaterialPath = "materials/decal_ed.kiteasset";
            editorDecal.EditorOnly = true;
            srcWorld.Decals.push_back(editorDecal);

            RenderReflectionProbe extraProbe{};
            extraProbe.EntityID = 301u;
            extraProbe.DynamicCapture = true;
            srcWorld.ReflectionProbes.push_back(extraProbe);

            RenderPlanarReflector reflector{};
            reflector.EntityID = 401u;
            reflector.StableUUID = UUID(401u);
            srcWorld.PlanarReflectors.push_back(reflector);

            srcWorld.DebugLines.push_back(RenderDebugLine{});

            VFXEmitterHeader vfxHeader{};
            srcWorld.VFX.EmitterHeaders.push_back(vfxHeader);
            srcWorld.VFX.Particles.push_back(VFXRenderParticle{});
            RenderVFXEmitterBatch vfxBatch{};
            vfxBatch.ParticleOffset = 0u;
            vfxBatch.ParticleCount = 1u;
            vfxBatch.HeaderIndex = 0u;
            vfxBatch.IncludeInReflectionCaptures = false;
            srcWorld.VFX.Batches.push_back(vfxBatch);

            SceneRenderSettings baseSettings{};
            baseSettings.EnableParticles = true;

            ReflectionCaptureContract::ReflectionCapturePolicy probePolicy{};
            probePolicy.IncludeOpaqueAndCutout = true;
            probePolicy.IncludeParticles = false;
            probePolicy.IncludeEditorOverlays = false;
            probePolicy.AllowProbeSampling = false;

            const auto filteredProbe = ReflectionCaptureContract::FilterCaptureWorld(srcWorld, probePolicy);
            M24_REFL_CHECK(filteredProbe.Decals.size() == 1u &&
                           filteredProbe.Decals[0].EntityID == 201u,
                           "M24-B1.2: Reflection FilterCaptureWorld keeps runtime decals and strips EditorOnly decals");
            M24_REFL_CHECK(filteredProbe.VFX.Batches.empty() &&
                           filteredProbe.DebugLines.empty() &&
                           filteredProbe.ReflectionProbes.empty() &&
                           filteredProbe.PlanarReflectors.empty(),
                           "M24-B1.2: Reflection FilterCaptureWorld strips non-capture particles, debug lines, and probes");

            probePolicy.IncludeEditorOverlays = true;
            const auto overlayProbe = ReflectionCaptureContract::FilterCaptureWorld(srcWorld, probePolicy);
            M24_REFL_CHECK(overlayProbe.Decals.size() == 2u && !overlayProbe.DebugLines.empty(),
                           "M24-B1.2: IncludeEditorOverlays preserves EditorOnly decals and debug lines");

            PlanarReflectionContract::PlanarReflectionPolicy planarPolicy{};
            planarPolicy.IncludeOpaqueAndCutout = true;
            planarPolicy.IncludeParticles = false;
            planarPolicy.IncludeEditorOverlays = false;
            planarPolicy.AllowDynamicProbes = false;
            const auto filteredPlanar = PlanarReflectionContract::FilterCaptureWorld(srcWorld, reflector, planarPolicy);
            M24_REFL_CHECK(filteredPlanar.Decals.size() == 1u &&
                           filteredPlanar.Decals[0].EntityID == 201u &&
                           filteredPlanar.VFX.Batches.empty() &&
                           filteredPlanar.DebugLines.empty() &&
                           filteredPlanar.ReflectionProbes.empty() &&
                           filteredPlanar.PlanarReflectors.empty(),
                           "M24-B1.2: Planar FilterCaptureWorld preserves runtime decals and enforces particle/overlay/probe exclusions");

            RHISceneRenderer cpuRenderer;
            PerspectiveCamera cam(45.0f, 16.0f / 9.0f, 0.1f, 100.0f);
            const auto baseDynStamps = cpuRenderer.ComputeDynamicCaptureDomainStamps(srcWorld, extraProbe, baseSettings);
            const auto basePlanarStamps = cpuRenderer.ComputePlanarCaptureDomainStamps(srcWorld, cam, reflector, 128u, 128u, baseSettings);
            M24_REFL_CHECK(baseDynStamps.CombinedStamp ==
                           cpuRenderer.ComputeDynamicCaptureDomainStamps(srcWorld, extraProbe, baseSettings).CombinedStamp &&
                           basePlanarStamps.CombinedStamp ==
                           cpuRenderer.ComputePlanarCaptureDomainStamps(srcWorld, cam, reflector, 128u, 128u, baseSettings).CombinedStamp,
                           "M24-B1.2: Identical world yields deterministic dynamic & planar domain stamps");

            RenderWorld editedDecalWorld = srcWorld;
            editedDecalWorld.Decals[0].Opacity = 0.25f;
            editedDecalWorld.Decals[0].WorldTransform = glm::translate(glm::mat4(1.0f), {1.5f, 0.0f, 0.0f});
            const auto decalEditedDyn = cpuRenderer.ComputeDynamicCaptureDomainStamps(editedDecalWorld, extraProbe, baseSettings);
            const auto decalEditedPlanar = cpuRenderer.ComputePlanarCaptureDomainStamps(editedDecalWorld, cam, reflector, 128u, 128u, baseSettings);
            M24_REFL_CHECK(decalEditedDyn.GeometryStamp != baseDynStamps.GeometryStamp &&
                           decalEditedDyn.MaterialStamp != baseDynStamps.MaterialStamp &&
                           decalEditedDyn.CombinedStamp != baseDynStamps.CombinedStamp &&
                           decalEditedPlanar.GeometryStamp != basePlanarStamps.GeometryStamp &&
                           decalEditedPlanar.MaterialStamp != basePlanarStamps.MaterialStamp &&
                           decalEditedPlanar.CombinedStamp != basePlanarStamps.CombinedStamp,
                           "M24-B1.2: Editing RenderDecalVolume transform/opacity invalidates dynamic & planar capture stamps");

            RenderWorld receiverMaskWorld = srcWorld;
            receiverMaskWorld.Meshes[0].DecalReceiverMask = 0x02u;
            const auto maskDyn = cpuRenderer.ComputeDynamicCaptureDomainStamps(receiverMaskWorld, extraProbe, baseSettings);
            const auto maskPlanar = cpuRenderer.ComputePlanarCaptureDomainStamps(receiverMaskWorld, cam, reflector, 128u, 128u, baseSettings);
            M24_REFL_CHECK(maskDyn.GeometryStamp != baseDynStamps.GeometryStamp &&
                           maskPlanar.GeometryStamp != basePlanarStamps.GeometryStamp,
                           "M24-B1.2: Toggling RenderMeshInstance::DecalReceiverMask invalidates capture GeometryStamp");

            SceneRenderSettings octSettings = baseSettings;
            octSettings.ProbeStorageMode = ReflectionProbeStorageMode::Octahedral;
            const auto octDyn = cpuRenderer.ComputeDynamicCaptureDomainStamps(srcWorld, extraProbe, octSettings);
            M24_REFL_CHECK(octDyn.SettingsStamp != baseDynStamps.SettingsStamp &&
                           octDyn.CombinedStamp != baseDynStamps.CombinedStamp,
                           "M24-B2.1: Changing ProbeStorageMode invalidates dynamic capture SettingsStamp");

            DynamicReflectionProbeStatus defaultStatus{};
            M24_REFL_CHECK(defaultStatus.EffectiveStorageMode == ReflectionProbeStorageMode::Cubemap &&
                           defaultStatus.ResidentBytes == 0ull &&
                           defaultStatus.FallbackReason.empty() &&
                           ReflectionCaptureContract::ComputeOctahedralMipCount(256u, 5u) == 5u &&
                           ReflectionCaptureContract::ComputeOctahedralMipCount(32u, 5u) == 4u,
                           "M24-B2.1: DynamicReflectionProbeStatus telemetry defaults and coarsest >=4x4 mip rules match");
        }
        std::cout << "PASS M24ReflectionProbeCPU\n";
        return true;
    }

    bool RunSubtestA_BoxSphereOverlapParity(RHISceneRenderer& renderer, const std::filesystem::path& outputDir) {
        auto& device = RHIDevice::Get();
        renderer.ClearDynamicReflectionProbes();
        M24_REFL_CHECK(device.WaitIdle(), "SubA WaitIdle");

        M24_REFL_CHECK(
            WriteSolidHDRFile(outputDir / "m24_red.hdr",   { 2.0f, 0.04f, 0.04f }) &&
            WriteSolidHDRFile(outputDir / "m24_green.hdr", { 0.04f, 2.0f, 0.04f }) &&
            WriteSolidHDRFile(outputDir / "m24_blue.hdr",  { 0.04f, 0.04f, 2.0f }) &&
            WriteSolidHDRFile(outputDir / "m24_white.hdr", { 1.2f, 1.2f, 1.2f }),
            "SubA authored HDR probe assets");

        auto cube = RHIMesh::CreateCube(1.0f);
        M24_REFL_CHECK(cube && cube->IsValid(), "SubA cube mesh");
        auto cubeView = cube->CaptureView();
        auto chromeMat = MakeChromeMaterial(0.04f, 1.0f);

        constexpr uint32_t W = 256u;
        constexpr uint32_t H = 128u;
        RHITexture hdrColor, depthTex;
        M24_REFL_CHECK(hdrColor.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA16_FLOAT)) &&
                       depthTex.Init(RHITextureDesc::DepthStencil2D(W, H)),
                       "SubA targets init");

        PerspectiveCamera cam(45.0f, float(W) / float(H), 0.1f, 100.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 12.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 0.0f, 12.0f));

        RenderWorld world{};
        world.SceneRevision = 9201u;
        world.Skybox.Authored = true;
        world.Skybox.Enabled = false;
        world.Meshes.push_back(MakeBoxInstance(101u, cube, cubeView, chromeMat, { 0.0f, 0.0f, 0.0f }, { 16.0f, 2.5f, 0.5f }));

        RenderReflectionProbe leftProbe{};
        leftProbe.EntityID = 5201u;
        leftProbe.Shape = 0; // Box
        leftProbe.Position = { -6.0f, 0.0f, 0.0f };
        leftProbe.BoxExtents = { 4.0f, 12.0f, 12.0f };
        leftProbe.BlendDistance = 8.0f;
        leftProbe.Intensity = 1.0f;
        leftProbe.ParallaxCorrected = false;
        leftProbe.CubemapPath = "m24_red.hdr";

        RenderReflectionProbe rightProbe{};
        rightProbe.EntityID = 5202u;
        rightProbe.Shape = 0; // Box
        rightProbe.Position = { 6.0f, 0.0f, 0.0f };
        rightProbe.BoxExtents = { 4.0f, 12.0f, 12.0f };
        rightProbe.BlendDistance = 8.0f;
        rightProbe.Intensity = 1.0f;
        rightProbe.ParallaxCorrected = false;
        rightProbe.CubemapPath = "m24_green.hdr";

        world.ReflectionProbes = { leftProbe, rightProbe };

        auto renderAndReadLinear = [&](GeometryVisibilityMode mode, std::vector<glm::vec4>& outPixels) -> bool {
            SceneRenderSettings s{};
            s.GeometryRouteMode = mode;
            s.EnableBindlessMaterials = true;
            s.EnableClusteredLighting = false;
            s.EnableShadows = false;
            s.EnableSkybox = false;
            s.EnableGTAO = false;
            s.EnableSSR = false;
            s.EnablePlanarReflections = false;
            s.EnableToneMapping = true;
            s.EnableParticles = false;
            s.EnableStudioLightLobes = false;
            renderer.RenderWorldView(world, cam, &hdrColor, &depthTex, s);
            if (!renderer.WasLastRenderSuccessful() || renderer.GetDiagnostics().HasErrors() || !device.WaitIdle()) {
                return false;
            }
            auto* linear = renderer.GetIntermediateHDRTarget();
            return linear && ReadTexture2DRGBA16(*linear, outPixels);
        };

        // 1. Box probe overlap parity: CPUForward vs VisibilityIndexed
        std::vector<glm::vec4> fwdBoxPixels, visBoxPixels;
        M24_REFL_CHECK(renderAndReadLinear(GeometryVisibilityMode::CPUForward, fwdBoxPixels), "SubA Box CPUForward render");
        M24_REFL_CHECK(renderAndReadLinear(GeometryVisibilityMode::VisibilityIndexed, visBoxPixels), "SubA Box VisibilityIndexed render");
        M24_REFL_CHECK(renderer.GetLastEffectiveViewRoute().VisibilityBufferActive &&
                       renderer.GetLastReceiverSurfaceStats().EligibleVisDrawCount >= 1u &&
                       renderer.GetLastReflectionFrame().ActiveProbeCount == 2u &&
                       renderer.WasLastVisibilityBinnedResolveUsed(),
                       "SubA expected VisibilityIndexed binned resolve + 2 active box probes");

        const float boxDiff = MeanRGBDiff(visBoxPixels, fwdBoxPixels);
        uint32_t lx = 0, ly = 0, cx = 0, cy = 0, rx = 0, ry = 0;
        M24_REFL_CHECK(ProjectWorldToPixel(cam, W, H, { -6.0f, 0.0f, 0.25f }, lx, ly) &&
                       ProjectWorldToPixel(cam, W, H, {  0.0f, 0.0f, 0.25f }, cx, cy) &&
                       ProjectWorldToPixel(cam, W, H, {  6.0f, 0.0f, 0.25f }, rx, ry),
                       "SubA sample projections");
        const glm::vec3 visL = SampleWindowAroundPixel(visBoxPixels, W, H, lx, ly);
        const glm::vec3 visC = SampleWindowAroundPixel(visBoxPixels, W, H, cx, cy);
        const glm::vec3 visR = SampleWindowAroundPixel(visBoxPixels, W, H, rx, ry);
        std::cout << "  [M24-B1.1 SubA Box] meanDiff=" << boxDiff
                  << " L=(" << visL.r << "," << visL.g << ")"
                  << " C=(" << visC.r << "," << visC.g << ")"
                  << " R=(" << visR.r << "," << visR.g << ")\n";
        M24_REFL_CHECK(boxDiff < 0.025f &&
                       visL.r > visL.g * 4.0f &&
                       visC.r > 0.3f && visC.g > 0.3f &&
                       visR.g > visR.r * 4.0f,
                       "SubA Box probe VisibilityIndexed matches ForwardPBR closely");

        // 2. Sphere probe overlap parity: CPUForward vs VisibilityIndexed
        world.SceneRevision = 9202u;
        world.ReflectionProbes[0].Shape = 1; // Sphere
        world.ReflectionProbes[0].Radius = 4.0f;
        world.ReflectionProbes[1].Shape = 1; // Sphere
        world.ReflectionProbes[1].Radius = 4.0f;
        std::vector<glm::vec4> fwdSpherePixels, visSpherePixels;
        M24_REFL_CHECK(renderAndReadLinear(GeometryVisibilityMode::CPUForward, fwdSpherePixels), "SubA Sphere CPUForward render");
        M24_REFL_CHECK(renderAndReadLinear(GeometryVisibilityMode::VisibilityIndexed, visSpherePixels), "SubA Sphere VisibilityIndexed render");
        const float sphereDiff = MeanRGBDiff(visSpherePixels, fwdSpherePixels);
        std::cout << "  [M24-B1.1 SubA Sphere] meanDiff=" << sphereDiff << "\n";
        M24_REFL_CHECK(sphereDiff < 0.025f &&
                       renderer.GetLastEffectiveViewRoute().VisibilityBufferActive &&
                       renderer.GetLastReflectionFrame().ActiveProbeCount == 2u,
                       "SubA Sphere probe VisibilityIndexed matches ForwardPBR closely");
        return true;
    }

    bool RunSubtestB_ParallaxParity(RHISceneRenderer& renderer) {
        auto& device = RHIDevice::Get();
        renderer.ClearDynamicReflectionProbes();
        M24_REFL_CHECK(device.WaitIdle(), "SubB WaitIdle");

        auto cube = RHIMesh::CreateCube(1.0f);
        M24_REFL_CHECK(cube && cube->IsValid(), "SubB cube mesh");
        auto cubeView = cube->CaptureView();
        auto chromeMat = MakeChromeMaterial(0.04f, 1.0f);

        RenderWorld pWorld{};
        pWorld.SceneRevision = 9203u;
        pWorld.Skybox.Authored = true;
        pWorld.Skybox.Enabled = false;
        pWorld.Meshes.push_back(MakeBoxInstance(201u, cube, cubeView, chromeMat, { 3.5f, 0.0f, 0.0f }, { 2.0f, 2.0f, 0.2f }));
        pWorld.Meshes.push_back(MakeBoxInstance(202u, cube, cubeView, MakeEmissiveMaterial({ 0.0f, 1.0f, 0.0f }, 3.0f), { -2.0f, 0.0f, 8.0f }, { 4.0f, 8.0f, 0.5f }));
        pWorld.Meshes.push_back(MakeBoxInstance(203u, cube, cubeView, MakeEmissiveMaterial({ 1.0f, 0.0f, 0.0f }, 3.0f), {  3.5f, 0.0f, 8.0f }, { 4.5f, 8.0f, 0.5f }));

        RenderReflectionProbe dynProbe{};
        dynProbe.EntityID = 5231u;
        dynProbe.Shape = 0;
        dynProbe.Position = { -2.0f, 0.0f, 0.0f };
        dynProbe.BoxExtents = { 16.0f, 16.0f, 16.0f };
        dynProbe.BlendDistance = 4.0f;
        dynProbe.Intensity = 1.0f;
        dynProbe.DynamicCapture = true;
        dynProbe.CaptureResolution = 64u;
        dynProbe.CaptureShadows = false;
        dynProbe.CaptureMode = ReflectionProbeCaptureMode::Manual;
        dynProbe.ParallaxCorrected = false;

        const auto cap = renderer.CaptureDynamicReflectionProbe(pWorld, dynProbe);
        M24_REFL_CHECK(cap.Success && cap.CapturedFaces == 6u, "SubB dynamic reflection probe capture");

        constexpr uint32_t W = 256u;
        constexpr uint32_t H = 128u;
        RHITexture hdrColor, depthTex;
        M24_REFL_CHECK(hdrColor.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA16_FLOAT)) &&
                       depthTex.Init(RHITextureDesc::DepthStencil2D(W, H)),
                       "SubB targets init");

        PerspectiveCamera cam(45.0f, float(W) / float(H), 0.1f, 100.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(3.5f, 0.0f, 5.0f), glm::vec3(3.5f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(3.5f, 0.0f, 5.0f));

        auto renderMode = [&](GeometryVisibilityMode mode, std::vector<glm::vec4>& outPixels) -> bool {
            SceneRenderSettings s{};
            s.GeometryRouteMode = mode;
            s.EnableBindlessMaterials = true;
            s.EnableClusteredLighting = false;
            s.EnableShadows = false;
            s.EnableSkybox = false;
            s.EnableGTAO = false;
            s.EnableSSR = false;
            s.EnablePlanarReflections = false;
            s.EnableToneMapping = true;
            s.EnableParticles = false;
            s.EnableStudioLightLobes = false;
            renderer.RenderWorldView(pWorld, cam, &hdrColor, &depthTex, s);
            if (!renderer.WasLastRenderSuccessful() || renderer.GetDiagnostics().HasErrors() || !device.WaitIdle()) {
                return false;
            }
            auto* linear = renderer.GetIntermediateHDRTarget();
            return linear && ReadTexture2DRGBA16(*linear, outPixels);
        };

        uint32_t px = 0, py = 0;
        M24_REFL_CHECK(ProjectWorldToPixel(cam, W, H, { 3.5f, 0.0f, 0.1f }, px, py), "SubB plate projection");

        // Case A: ParallaxCorrected = false -> Green wall
        pWorld.ReflectionProbes = { dynProbe };
        std::vector<glm::vec4> rawFwd, rawVis;
        M24_REFL_CHECK(renderMode(GeometryVisibilityMode::CPUForward, rawFwd) &&
                       renderMode(GeometryVisibilityMode::VisibilityIndexed, rawVis),
                       "SubB uncorrected renders");
        const glm::vec3 visRawCol = SampleWindowAroundPixel(rawVis, W, H, px, py);
        const float rawDiff = MeanRGBDiff(rawVis, rawFwd);

        // Case B: ParallaxCorrected = true -> Red off-axis wall + overlapping second probe
        dynProbe.ParallaxCorrected = true;
        RenderReflectionProbe secondParallax = dynProbe;
        secondParallax.EntityID = 5232u;
        secondParallax.DynamicCapture = false;
        secondParallax.CubemapPath = "m24_red.hdr";
        secondParallax.Intensity = 0.25f;
        pWorld.ReflectionProbes = { dynProbe, secondParallax };
        std::vector<glm::vec4> corrFwd, corrVis;
        M24_REFL_CHECK(renderMode(GeometryVisibilityMode::CPUForward, corrFwd) &&
                       renderMode(GeometryVisibilityMode::VisibilityIndexed, corrVis),
                       "SubB parallax-corrected renders");
        const glm::vec3 visCorrCol = SampleWindowAroundPixel(corrVis, W, H, px, py);
        const float corrDiff = MeanRGBDiff(corrVis, corrFwd);

        std::cout << "  [M24-B1.1 SubB Parallax] rawDiff=" << rawDiff << " corrDiff=" << corrDiff
                  << " visRaw=(" << visRawCol.r << "," << visRawCol.g << ")"
                  << " visCorr=(" << visCorrCol.r << "," << visCorrCol.g << ")\n";
        M24_REFL_CHECK(rawDiff < 0.03f && corrDiff < 0.03f &&
                       visRawCol.g > visRawCol.r * 2.5f && visRawCol.g > 0.5f &&
                       visCorrCol.r > visCorrCol.g * 2.5f && visCorrCol.r > 0.5f,
                       "SubB Parallax correction on VisibilityIndexed matches ForwardPBR closely");

        renderer.ClearDynamicReflectionProbes();
        return true;
    }

    bool RunSubtestC_FourProbesAndGTAO(RHISceneRenderer& renderer) {
        auto& device = RHIDevice::Get();
        renderer.ClearDynamicReflectionProbes();
        M24_REFL_CHECK(device.WaitIdle(), "SubC WaitIdle");

        auto cube = RHIMesh::CreateCube(1.0f);
        M24_REFL_CHECK(cube && cube->IsValid(), "SubC cube mesh");
        auto cubeView = cube->CaptureView();
        auto chromeMat = MakeChromeMaterial(0.06f, 1.0f);

        constexpr uint32_t W = 256u;
        constexpr uint32_t H = 128u;
        PerspectiveCamera cam(45.0f, float(W) / float(H), 0.1f, 100.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 12.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 0.0f, 12.0f));

        RenderWorld world{};
        world.SceneRevision = 9204u;
        world.Skybox.Authored = true;
        world.Skybox.Enabled = false;
        world.Meshes.push_back(MakeBoxInstance(301u, cube, cubeView, chromeMat, { 0.0f, 0.0f, 0.0f }, { 18.0f, 2.5f, 0.5f }));

        const std::array<std::pair<float, const char*>, 4> probeSpecs = {
            std::make_pair(-6.5f, "m24_red.hdr"),
            std::make_pair(-2.2f, "m24_green.hdr"),
            std::make_pair( 2.2f, "m24_blue.hdr"),
            std::make_pair( 6.5f, "m24_white.hdr")
        };
        for (uint32_t i = 0u; i < 4u; ++i) {
            RenderReflectionProbe p{};
            p.EntityID = 5301u + i;
            p.Shape = 0;
            p.Position = { probeSpecs[i].first, 0.0f, 0.0f };
            p.BoxExtents = { 6.0f, 10.0f, 10.0f };
            p.BlendDistance = 3.0f;
            p.Intensity = 1.0f;
            p.CubemapPath = probeSpecs[i].second;
            world.ReflectionProbes.push_back(p);
        }

        SceneRenderSettings base{};
        base.EnableBindlessMaterials = true;
        base.EnableClusteredLighting = false;
        base.EnableShadows = false;
        base.EnableSkybox = false;
        base.EnableGTAO = true;
        base.EnableSSR = false;
        base.EnablePlanarReflections = false;
        base.EnableToneMapping = true;
        base.EnableParticles = false;
        base.EnableStudioLightLobes = false;

        auto vt = BuildTargetsForSettings(device, base, W, H, RHITextureFormat::RGBA8_UNORM);
        M24_REFL_CHECK(vt != nullptr, "SubC ViewTargets");
        auto* colorTex = vt->Get(RHIViewTarget::Color);
        auto* depthTex = vt->Get(RHIViewTarget::Depth);
        M24_REFL_CHECK(colorTex && depthTex, "SubC Color/Depth ViewTargets");

        auto runMode = [&](GeometryVisibilityMode mode, std::vector<glm::vec4>& outPixels) -> bool {
            SceneRenderSettings s = base;
            s.GeometryRouteMode = mode;
            renderer.RenderWorldView(world, cam, colorTex, depthTex, s, nullptr, vt);
            if (!renderer.WasLastRenderSuccessful() || renderer.GetDiagnostics().HasErrors() || !device.WaitIdle()) {
                return false;
            }
            auto* linear = renderer.GetIntermediateHDRTarget();
            return linear && ReadTexture2DRGBA16(*linear, outPixels);
        };

        std::vector<glm::vec4> fwdPixels, visPixels;
        M24_REFL_CHECK(runMode(GeometryVisibilityMode::CPUForward, fwdPixels) &&
                       runMode(GeometryVisibilityMode::VisibilityIndexed, visPixels),
                       "SubC 4-probe + GTAO renders");
        M24_REFL_CHECK(renderer.GetLastReflectionFrame().ActiveProbeCount == 4u &&
                       renderer.GetLastEffectiveViewRoute().VisibilityBufferActive,
                       "SubC expected 4 active reflection probes + VisibilityIndexed");
        const float diff = MeanRGBDiff(visPixels, fwdPixels);
        std::cout << "  [M24-B1.1 SubC 4-Probe + GTAO] meanDiff=" << diff << "\n";
        M24_REFL_CHECK(diff < 0.035f, "SubC 4-probe + GTAO VisibilityIndexed matches ForwardPBR closely");
        return true;
    }

    bool RunSubtestD_SSRPlanarSurfaceNormalUnification(RHISceneRenderer& renderer) {
        auto& device = RHIDevice::Get();
        renderer.ClearDynamicReflectionProbes();
        renderer.ClearPlanarReflectionCaptures();
        M24_REFL_CHECK(device.WaitIdle(), "SubD WaitIdle");

        auto cube = RHIMesh::CreateCube(1.0f);
        M24_REFL_CHECK(cube && cube->IsValid(), "SubD cube mesh");
        auto cubeView = cube->CaptureView();
        auto mirrorMat = MakeChromeMaterial(0.04f, 1.0f);
        auto greenMat = MakeEmissiveMaterial({ 0.0f, 8.0f, 0.0f }, 1.0f);

        RenderWorld world{};
        world.SceneRevision = 9205u;
        world.Skybox.Authored = true;
        world.Skybox.Enabled = false;
        // Smooth reflector floor with top at y = 0.0
        world.Meshes.push_back(MakeBoxInstance(401u, cube, cubeView, mirrorMat, { 0.0f, -0.05f, -4.0f }, { 7.0f, 0.1f, 7.0f }));
        // Bright green emissive beacon cube on the reflected ray from (0, 2, 0) through (0, 0, -4) -> (0, 1.5, -7)
        world.Meshes.push_back(MakeBoxInstance(402u, cube, cubeView, greenMat, { 0.0f, 1.5f, -7.0f }, { 3.0f, 3.0f, 1.5f }));
        // Extra background opaque VisBuffer cubes inside the camera frustum (DrawCallCount jumps if SurfaceNormal re-rasterized them)
        for (uint32_t k = 0u; k < 6u; ++k) {
            world.Meshes.push_back(MakeBoxInstance(
                410u + k, cube, cubeView, MakeEmissiveMaterial({ 0.1f, 0.1f, 0.4f }, 1.0f),
                { -2.5f + float(k) * 1.0f, 2.2f, -9.0f }, { 0.45f, 0.45f, 0.45f }));
        }

        RenderPlanarReflector reflector{};
        reflector.EntityID = 401u;
        reflector.StableUUID = 401u;
        reflector.Position = { 0.0f, 0.0f, -4.0f };
        reflector.Normal = { 0.0f, 1.0f, 0.0f };
        reflector.Tangent = { 1.0f, 0.0f, 0.0f };
        reflector.Bitangent = { 0.0f, 0.0f, 1.0f };
        reflector.HalfExtents = { 3.5f, 3.5f };
        reflector.EdgeFadeDistance = 0.25f;
        reflector.MaxRoughness = 0.45f;
        reflector.CaptureShadows = false;
        reflector.CaptureSkybox = false;
        reflector.ClipToExtents = true;
        reflector.Intensity = 1.0f;
        reflector.CaptureMode = PlanarReflectionCaptureMode::Automatic;
        reflector.ResolutionScale = 0.5f;
        world.PlanarReflectors = { reflector };

        constexpr uint32_t W = 256u;
        constexpr uint32_t H = 256u;
        PerspectiveCamera cam(50.0f, 1.0f, 0.1f, 100.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(0.0f, 0.2f, -4.5f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 2.0f, 0.0f));

        SceneRenderSettings base{};
        base.EnableBindlessMaterials = true;
        base.EnableClusteredLighting = false;
        base.EnableShadows = false;
        base.EnableSkybox = false;
        base.EnableGTAO = false;
        base.EnableSSR = true;
        base.SSRStrength = 1.0f;
        base.SSRMaxSteps = 64u;
        base.SSRLengthPixels = 160.0f;
        base.EnablePlanarReflections = true;
        base.EnableToneMapping = true;
        base.EnableParticles = false;
        base.EnableStudioLightLobes = false;

        auto vt = BuildTargetsForSettings(device, base, W, H, RHITextureFormat::RGBA8_UNORM);
        M24_REFL_CHECK(vt != nullptr, "SubD ViewTargets");
        auto* colorTex = vt->Get(RHIViewTarget::Color);
        auto* depthTex = vt->Get(RHIViewTarget::Depth);
        M24_REFL_CHECK(colorTex && depthTex, "SubD Color/Depth ViewTargets");

        uint32_t fx = 0u, fy = 0u;
        M24_REFL_CHECK(ProjectWorldToPixel(cam, W, H, { 0.0f, 0.0f, -4.0f }, fx, fy), "SubD floor projection");

        // 1. Measure VisibilityIndexed draw call count with SSR/Planar OFF vs ON -> must NOT re-rasterize VisBuffer items in SurfaceNormal
        SceneRenderSettings noRefl = base;
        noRefl.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        noRefl.EnableSSR = false;
        noRefl.EnablePlanarReflections = false;
        auto vtNoRefl = BuildTargetsForSettings(device, noRefl, W, H, RHITextureFormat::RGBA8_UNORM);
        M24_REFL_CHECK(vtNoRefl && vtNoRefl->Get(RHIViewTarget::Color) && vtNoRefl->Get(RHIViewTarget::Depth),
                       "SubD noRefl ViewTargets");
        renderer.RenderWorldView(world, cam,
                                 vtNoRefl->Get(RHIViewTarget::Color), vtNoRefl->Get(RHIViewTarget::Depth),
                                 noRefl, nullptr, vtNoRefl);
        M24_REFL_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubD VisBuffer no-refl frame failed");
        const uint32_t drawsWithoutNormalPass = renderer.GetDrawCallCount();
        M24_REFL_CHECK(renderer.GetLastReceiverSurfaceStats().EligibleVisDrawCount == 8u,
                       "SubD expected all 8 opaque meshes eligible for VisBuffer");

        auto readRGBA8AsVec4 = [](RHITexture& tex, std::vector<glm::vec4>& outPixels) -> bool {
            const auto bytes = Kite::RenderTests::ReadTexture(tex);
            const size_t n = static_cast<size_t>(tex.GetWidth()) * tex.GetHeight();
            if (bytes.size() != n * 4u) return false;
            outPixels.resize(n);
            for (size_t i = 0u; i < n; ++i) {
                outPixels[i] = glm::vec4(
                    static_cast<float>(bytes[i * 4u + 0u]) / 255.0f,
                    static_cast<float>(bytes[i * 4u + 1u]) / 255.0f,
                    static_cast<float>(bytes[i * 4u + 2u]) / 255.0f,
                    static_cast<float>(bytes[i * 4u + 3u]) / 255.0f);
            }
            return true;
        };

        // 2. Render CPUForward reference with SSR + Planar ON
        SceneRenderSettings fwdRefl = base;
        fwdRefl.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        renderer.ClearPlanarReflectionCaptures();
        renderer.RenderWorldView(world, cam, colorTex, depthTex, fwdRefl, nullptr, vt);
        M24_REFL_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubD CPUForward SSR+Planar failed");
        std::vector<glm::vec4> fwdImg;
        M24_REFL_CHECK(readRGBA8AsVec4(*colorTex, fwdImg), "SubD CPUForward Color readback");

        // 3. Render VisibilityIndexed with SSR + Planar ON
        SceneRenderSettings visRefl = base;
        visRefl.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        renderer.ClearPlanarReflectionCaptures();
        renderer.RenderWorldView(world, cam, colorTex, depthTex, visRefl, nullptr, vt);
        M24_REFL_CHECK(renderer.WasLastRenderSuccessful() && !renderer.GetDiagnostics().HasErrors() && device.WaitIdle(),
                       "SubD VisibilityIndexed SSR+Planar failed");
        const uint32_t drawsWithRefl = renderer.GetDrawCallCount();

        std::vector<glm::vec4> visImg, envPixels, respPixels, nrmPixels;
        auto* reflEnv = vt->Get(RHIViewTarget::ReflectionEnvironment);
        auto* reflResp = vt->Get(RHIViewTarget::ReflectionResponse);
        auto* screenNrm = vt->Get(RHIViewTarget::ScreenNormal);
        M24_REFL_CHECK(readRGBA8AsVec4(*colorTex, visImg) &&
                       reflEnv && ReadTexture2DRGBA16(*reflEnv, envPixels) &&
                       reflResp && ReadTexture2DRGBA16(*reflResp, respPixels) &&
                       screenNrm && ReadTexture2DRGBA16(*screenNrm, nrmPixels),
                       "SubD readback Color / ReflectionEnvironment / ReflectionResponse / ScreenNormal");

        const glm::vec3 fwdFloor = SampleWindowAroundPixel(fwdImg, W, H, fx, fy);
        const glm::vec3 visFloor = SampleWindowAroundPixel(visImg, W, H, fx, fy);
        const glm::vec4 envCenter = envPixels[size_t(fy) * W + fx];
        const glm::vec4 respCenter = respPixels[size_t(fy) * W + fx];
        const glm::vec4 nrmCenter = nrmPixels[size_t(fy) * W + fx];
        const float meanDiff = MeanRGBDiff(visImg, fwdImg);

        std::cout << "  [M24-B1.1 SubD SSR+Planar] meanDiff=" << meanDiff
                  << " drawsNoRefl=" << drawsWithoutNormalPass << " drawsWithRefl=" << drawsWithRefl
                  << " fwdFloorG=" << fwdFloor.g << " visFloorG=" << visFloor.g
                  << " envRough=" << envCenter.a << " respR=" << respCenter.r
                  << " screenNrm=(" << nrmCenter.x << "," << nrmCenter.y << "," << nrmCenter.z << "," << nrmCenter.w << ")\n";

        // PlanarReflection resolve adds +1 fullscreen draw call; SurfaceNormal adds 0 CPU draws for the 8 VisBuffer meshes.
        M24_REFL_CHECK(drawsWithRefl == drawsWithoutNormalPass + 1u,
                       "SubD SurfaceNormal must not CPU re-rasterize HandledByVisibilityBuffer meshes");
        M24_REFL_CHECK(meanDiff < 0.035f,
                       "SubD VisibilityIndexed + SSR + Planar must match CPUForward closely");
        M24_REFL_CHECK(visFloor.g > 0.35f && std::abs(visFloor.g - fwdFloor.g) < 0.15f,
                       "SubD VisBuffer floor shows green Planar/SSR reflection matching ForwardPBR");
        M24_REFL_CHECK(envCenter.a > 0.0f && respCenter.r > 0.2f &&
                       nrmCenter.w > 0.5f && nrmCenter.y > 0.9f,
                       "SubD VisBuffer populated ReflectionEnvironment, ReflectionResponse & GPU ScreenNormal");

        // 4. SSR-only pass check (Planar disabled) -> 0 extra draws compared to noRefl
        SceneRenderSettings visSSROnly = visRefl;
        visSSROnly.EnablePlanarReflections = false;
        auto vtSSROnly = BuildTargetsForSettings(device, visSSROnly, W, H, RHITextureFormat::RGBA8_UNORM);
        M24_REFL_CHECK(vtSSROnly && vtSSROnly->Get(RHIViewTarget::Color) && vtSSROnly->Get(RHIViewTarget::Depth),
                       "SubD visSSROnly ViewTargets");
        renderer.RenderWorldView(world, cam,
                                 vtSSROnly->Get(RHIViewTarget::Color), vtSSROnly->Get(RHIViewTarget::Depth),
                                 visSSROnly, nullptr, vtSSROnly);
        M24_REFL_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubD SSR-only VisBuffer failed");
        std::vector<glm::vec4> ssrOnlyVis;
        M24_REFL_CHECK(readRGBA8AsVec4(*vtSSROnly->Get(RHIViewTarget::Color), ssrOnlyVis), "SubD SSR-only readback");
        const glm::vec3 ssrFloor = SampleWindowAroundPixel(ssrOnlyVis, W, H, fx, fy);
        std::cout << "  [M24-B1.1 SubD SSR-only] ssrFloorG=" << ssrFloor.g
                  << " drawsSSROnly=" << renderer.GetDrawCallCount() << "\n";
        M24_REFL_CHECK(ssrFloor.g > 0.30f && renderer.GetDrawCallCount() == drawsWithoutNormalPass,
                       "SubD SSR-only reflects green beacon via VisBuffer ReflectionEnvironment/Response + GPU ScreenNormal");
        return true;
    }

    bool RunSubtestE_ResolveModesReflectionParity() {
        auto& device = RHIDevice::Get();
        auto& bindless = RHIBindlessRegistry::Get();
        if (!bindless.IsInitialized()) {
            M24_REFL_CHECK(bindless.InitWithDesc({}), "SubE bindless init");
        }

        // 1. Minimal cube mesh uploaded into UnifiedGeometryArena
        auto cube = RHIMesh::CreateCube(2.0f);
        M24_REFL_CHECK(cube && cube->IsValid(), "SubE cube mesh");
        auto cubeView = cube->CaptureView();
        M24_REFL_CHECK(cubeView && cubeView->IsValid(), "SubE cubeView invalid");
        UnifiedGeometryArena arena;
        UnifiedGeometryArenaDesc arenaDesc{};
        arenaDesc.InitialCapacityBytes = 2ull * 1024ull * 1024ull;
        arenaDesc.MaxCapacityBytes = 4ull * 1024ull * 1024ull;
        M24_REFL_CHECK(arena.Init(arenaDesc), "SubE arena init");
        const ArenaGeometryHandle arenaHandle = arena.AdmitAssetGeneration({ 9101ull, "SubE_Cube", cubeView });
        M24_REFL_CHECK(arenaHandle.Valid, "SubE AdmitAssetGeneration");

        // 2. Register reflective chrome material in bindless heap
        GPUBindlessMaterialRecord chromeRec{};
        chromeRec.BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
        chromeRec.SecondaryColor = { 0.0f, 0.0f, 0.0f, 0.0f };
        chromeRec.PBRParams = { 0.04f, 1.0f, 1.0f, 1.0f }; // rough=0.04, metallic=1.0
        chromeRec.UVAndCoat = { 1.0f, 1.0f, 0.0f, 0.0f };
        chromeRec.TextureIndices0 = {
            bindless.GetFallbackWhiteIndex(),
            bindless.GetFallbackFlatNormalIndex(),
            bindless.GetFallbackHalfRoughnessIndex(),
            bindless.GetFallbackBlackIndex()
        };
        chromeRec.TextureIndices1AndMeta = {
            bindless.GetFallbackWhiteIndex(),
            bindless.GetFallbackBlackIndex(),
            PackBindlessMaterialMeta(0u, 3u, kVisMaterialFlagBuiltInOpaque),
            0u
        };
        const auto matHandle = bindless.RegisterMaterialRecord(chromeRec);
        M24_REFL_CHECK(matHandle.IsValid() && bindless.FlushMaterialHeap(), "SubE RegisterMaterialRecord + FlushMaterialHeap");

        // 3. Instance buffer
        GPUInstanceData inst{};
        inst.WorldCol0 = { 1.0f, 0.0f, 0.0f, 0.0f };
        inst.WorldCol1 = { 0.0f, 1.0f, 0.0f, 0.0f };
        inst.WorldCol2 = { 0.0f, 0.0f, 1.0f, 0.0f };
        inst.WorldCol3 = { 0.0f, 0.0f, 0.0f, 1.0f };
        inst.PrevWorldCol0 = inst.WorldCol0;
        inst.PrevWorldCol1 = inst.WorldCol1;
        inst.PrevWorldCol2 = inst.WorldCol2;
        inst.PrevWorldCol3 = inst.WorldCol3;
        inst.IdentityAndGeneration = { 77u, 1u, 1u, 0u };
        RHIBuffer instBuf;
        M24_REFL_CHECK(instBuf.Init(RHIBufferDesc::Structured(1u, sizeof(GPUInstanceData), false, RHIMemoryLocation::HostUpload, "SubE_Inst"),
                                    &inst),
                       "SubE instance upload");

        // 4. Reflection Probe Constant Buffer + distinct solid probe cubemaps in slots 0..1
        RHIReflectionProbeBufferData probeCBData{};
        probeCBData.Header = { 2u, 0u, 0u, 0u }; // 2 active probes
        probeCBData.Params = { 0.0f, 1.0f, 0.0f, 0.0f };
        for (uint32_t i = 0u; i < 2u; ++i) {
            auto& gp = probeCBData.Probes[i];
            gp.PositionAndShape = { (i == 0u ? -0.35f : 0.35f), 0.0f, 0.0f, 0.0f };
            gp.HalfExtentsAndRadius = { 10.0f, 10.0f, 10.0f, 10.0f };
            gp.Params = { 1.0f, 0.0f, 4.0f, 0.0f }; // intensity=1, parallax=0, blendDist=4, stale=0
            gp.AxisX = { 1.0f, 0.0f, 0.0f, 0.0f };
            gp.AxisY = { 0.0f, 1.0f, 0.0f, 0.0f };
            gp.AxisZ = { 0.0f, 0.0f, 1.0f, 0.0f };
            gp.PrefilterInfo = { 0.0f, 1.0f, 1.0f, 0.0f }; // maxLod=0, ready=1, storageMode=1 (Cubemap)
        }
        RHIBuffer probeCB;
        M24_REFL_CHECK(probeCB.Init(RHIBufferDesc::Constant(sizeof(RHIReflectionProbeBufferData), RHIMemoryLocation::HostUpload, "SubE_ProbeCB"),
                                    &probeCBData),
                       "SubE probe CB upload");

        auto makeSolidCube = [&](const std::array<uint8_t, 4>& rgba, RHITexture& outTex) -> bool {
            RHITextureDesc td = RHITextureDesc::Cubemap(4u, 1u, RHITextureFormat::RGBA8_UNORM, "SubE_ProbeCube");
            td.Usage = RHITextureUsage::ShaderResource;
            if (!outTex.Init(td)) return false;
            std::vector<uint8_t> faceData(4u * 4u * 4u);
            for (size_t i = 0u; i < 16u; ++i) {
                faceData[i * 4u + 0u] = rgba[0];
                faceData[i * 4u + 1u] = rgba[1];
                faceData[i * 4u + 2u] = rgba[2];
                faceData[i * 4u + 3u] = rgba[3];
            }
            std::array<nri::TextureSubresourceUploadDesc, 6> subs{};
            for (uint32_t f = 0u; f < 6u; ++f) {
                subs[f] = { faceData.data(), 1u, 4u * 4u, 4u * 4u * 4u };
            }
            nri::TextureUploadDesc up{};
            up.texture = outTex.GetNative();
            up.subresources = subs.data();
            up.planes = nri::PlaneBits::COLOR;
            up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::COMPUTE_SHADER };
            return device.UploadData(&up, 1, nullptr, 0) == nri::Result::SUCCESS;
        };
        RHITexture cubeRed, cubeCyan;
        M24_REFL_CHECK(makeSolidCube({ 230u, 30u, 30u, 255u }, cubeRed) &&
                       makeSolidCube({ 20u, 220u, 230u, 255u }, cubeCyan),
                       "SubE solid probe cubemaps upload");

        constexpr uint32_t W = 64u;
        constexpr uint32_t H = 64u;
        RHITexture visBuf, sceneDepth, outHDR, outReflEnv, outReflResp;
        auto visD = RHITextureDesc::RenderTarget2D(W, H, kVisBufferFormat, "SubE_Vis");
        visD.Usage = RHITextureUsage::ColorAttachment | RHITextureUsage::ShaderResource;
        auto depD = RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubE_Depth");
        auto hdrD = RHITextureDesc::StorageTexture2D(W, H, RHITextureFormat::RGBA16_FLOAT, "SubE_HDR");
        hdrD.Usage = RHITextureUsage::Storage | RHITextureUsage::ShaderResource | RHITextureUsage::ColorAttachment;
        auto envD = RHITextureDesc::StorageTexture2D(W, H, RHITextureFormat::RGBA16_FLOAT, "SubE_Env");
        auto respD = RHITextureDesc::StorageTexture2D(W, H, RHITextureFormat::RGBA16_FLOAT, "SubE_Resp");
        M24_REFL_CHECK(visBuf.Init(visD) && sceneDepth.Init(depD) &&
                       outHDR.Init(hdrD) && outReflEnv.Init(envD) && outReflResp.Init(respD),
                       "SubE textures init");

        VisibilityBufferPass pass;
        VisibilityBufferPassDesc pDesc{};
        pDesc.FrameSlotCount = 1u;
        pDesc.EnableMaterialBinning = true;
        M24_REFL_CHECK(pass.Init(pDesc) && pass.EnsureBinnedResolveInitialized(), "SubE VisibilityBufferPass init");

        PerspectiveCamera cam(45.0f, 1.0f, 0.1f, 50.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 4.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 0.0f, 4.0f));
        const glm::mat4 vp = cam.GetViewProjectionMatrixZO();

        VisDrawRecord rec{};
        rec.InstanceIndex = 0u;
        rec.ClusterIndex = 0xFFFFFFFFu;
        rec.BaseIndex = arenaHandle.BaseIndex;
        rec.BaseVertex = arenaHandle.BaseVertex;
        rec.MaterialIndex = matHandle.Index;
        rec.MaterialFlags = kVisMaterialFlagBuiltInOpaque;

        RHIBuffer sceneCB;
        RHISceneConstants sceneConst{};
        sceneConst.ViewProjection = vp;
        sceneConst.View = cam.GetViewMatrix();
        sceneConst.Projection = cam.GetProjectionMatrixZO();
        sceneConst.CameraPosition = { 0.0f, 0.0f, 4.0f, 1.0f };
        M24_REFL_CHECK(sceneCB.Init(RHIBufferDesc::Constant(sizeof(RHISceneConstants), RHIMemoryLocation::HostUpload, "SubE_SceneCB"),
                                    &sceneConst),
                       "SubE SceneCB");

        std::array<std::vector<glm::vec4>, 3> envResults, respResults;
        for (uint32_t path = 0u; path < 3u; ++path) {
            M24_REFL_CHECK(pass.BeginFrame(), "SubE BeginFrame");
            M24_REFL_CHECK(pass.PrepareDrawData(vp, cam.GetPosition(), { &rec, 1u }, &instBuf), "SubE PrepareDrawData");

            VisResolveDispatchInputs in{};
            in.ResolveConstants.ViewProjection = vp;
            in.ResolveConstants.PrevViewProjection = vp;
            in.ResolveConstants.Projection = cam.GetProjectionMatrixZO();
            in.ResolveConstants.CameraPosAndHDR = { 0.0f, 0.0f, 4.0f, 1.0f };
            in.ResolveConstants.ViewportParams = { float(W), float(H), 1.0f / float(W), 1.0f / float(H) };
            in.ResolveConstants.ConfigParams = { 1u, kVisResolveFlagWriteReceiverOutputs | kVisResolveFlagWriteReflectionOutputs, 1u, 1u };
            in.VisBuffer = &visBuf;
            in.SceneDepth = &sceneDepth;
            in.GeometryArena = arena.GetBuffer();
            in.Instances = &instBuf;
            in.OutHDRColor = &outHDR;
            in.OutReflectionEnvironment = &outReflEnv;
            in.OutReflectionResponse = &outReflResp;
            in.SceneCBV = sceneCB.GetCBV();
            in.ReflectionProbeCBV = probeCB.GetCBV();
            in.ReflectionProbeCubeSRVs[0] = cubeRed.GetSRV();
            in.ReflectionProbeCubeSRVs[1] = cubeCyan.GetSRV();

            if (path == 0u) {
                in.HasBinModeFlagsOverride = true;
                in.BinModeFlagsOverride = 0u; // Generic scalar
            } else if (path == 1u) {
                in.HasBinModeFlagsOverride = true;
                in.BinModeFlagsOverride = kVisResolveBinFlagEnableWave; // Generic Wave Fast Path
            } else {
                M24_REFL_CHECK(pass.PrepareBinnedResolve(in, 0u, 0u,
                    kVisResolveBinFlagBinnedDispatch | kVisResolveBinFlagEnableWave | kVisResolveBinFlagRecordWaveStats),
                    "SubE PrepareBinnedResolve");
            }

            RenderGraph graph;
            M24_REFL_CHECK(pass.DeclareRasterPass(graph, "VisRaster", visBuf, sceneDepth, *arena.GetBuffer(), instBuf, true),
                           "SubE DeclareRasterPass");
            if (path == 2u) {
                M24_REFL_CHECK(pass.DeclareBinnedResolvePasses(graph, "VisBin", "VisResolve", in), "SubE DeclareBinned");
            } else {
                M24_REFL_CHECK(pass.DeclareResolvePass(graph, "VisResolve", in), "SubE DeclareResolve");
            }
            M24_REFL_CHECK(graph.Compile(true), "SubE graph compile: " + graph.GetError());

            RHICommandBuffer cmd;
            M24_REFL_CHECK(cmd.Init() && cmd.Begin(), "SubE cmd begin");
            {
                M24_REFL_CHECK(graph.BeginPass("VisRaster", cmd), "SubE BeginPass VisRaster: " + graph.GetError());
                // Transition vertex/index buffers outside the dynamic rendering scope before BeginRendering.
                M24_REFL_CHECK(arena.BindVertexAndIndexBuffers(cmd) && cmd.IsRecording(), "SubE BindVertexAndIndexBuffers");
                nri::AttachmentDesc ca{};
                ca.descriptor = visBuf.GetRTV();
                ca.loadOp = nri::LoadOp::CLEAR;
                ca.storeOp = nri::StoreOp::STORE;
                ca.clearValue.color.ui = { 0u, 0u, 0u, 0u };
                nri::AttachmentDesc da{};
                da.descriptor = sceneDepth.GetDSV();
                da.loadOp = nri::LoadOp::CLEAR;
                da.storeOp = nri::StoreOp::STORE;
                da.clearValue.depthStencil.depth = 1.0f;
                nri::RenderingDesc rd{};
                rd.colors = &ca;
                rd.colorNum = 1u;
                rd.depth = da;
                cmd.BeginRendering(rd);
                VisRasterDrawItem di{};
                di.IndexCount = arenaHandle.IndexCount;
                di.InstanceCount = 1u;
                di.FirstIndex = arenaHandle.BaseIndex;
                di.BaseVertex = arenaHandle.BaseVertex;
                di.DrawRecordIndex = 0u;
                di.Cull = CullMode::None;
                M24_REFL_CHECK(pass.RecordRasterDraws(cmd, nri::Format::D32_SFLOAT, { &di, 1u }, W, H),
                               "SubE RecordRasterDraws");
                cmd.EndRendering();
                M24_REFL_CHECK(cmd.IsRecording(), "SubE cmd invalidated during VisRaster path=" + std::to_string(path));
            }
            if (path == 2u) {
                M24_REFL_CHECK(graph.BeginPass("VisBin", cmd) && pass.RecordBinClassify(cmd, in, bindless),
                               "SubE VisBin: " + graph.GetError() + " diag=" + pass.GetDiagnostic());
                M24_REFL_CHECK(graph.BeginPass("VisResolve", cmd) && pass.RecordBinnedResolveDispatch(cmd, in, bindless),
                               "SubE BinnedResolve: " + graph.GetError() + " diag=" + pass.GetDiagnostic());
            } else {
                M24_REFL_CHECK(graph.BeginPass("VisResolve", cmd) && pass.RecordResolve(cmd, in, bindless),
                               "SubE Resolve: " + graph.GetError() + " diag=" + pass.GetDiagnostic());
            }
            M24_REFL_CHECK(cmd.IsRecording(), "SubE cmd invalidated before EndRecording path=" + std::to_string(path));
            graph.EndRecording();
            M24_REFL_CHECK(graph.GetError().empty(), "SubE EndRecording error: " + graph.GetError() + " path=" + std::to_string(path));
            M24_REFL_CHECK(cmd.IsRecording(), "SubE cmd invalidated by EndRecording path=" + std::to_string(path));
            M24_REFL_CHECK(cmd.End(), "SubE cmd.End failed path=" + std::to_string(path));
            M24_REFL_CHECK(cmd.Submit(), "SubE cmd.Submit failed path=" + std::to_string(path));
            M24_REFL_CHECK(device.WaitIdle(), "SubE waitIdle failed path=" + std::to_string(path));

            M24_REFL_CHECK(ReadTexture2DRGBA16(outReflEnv, envResults[path]) &&
                           ReadTexture2DRGBA16(outReflResp, respResults[path]),
                           "SubE readback ReflectionEnvironment/ReflectionResponse");
            pass.StampCompletion(device.GetLastSubmittedToken());
        }

        const float diffWaveEnv = MaxRGBDiff(envResults[1], envResults[0]);
        const float diffBinEnv = MaxRGBDiff(envResults[2], envResults[0]);
        const float diffWaveResp = MaxRGBDiff(respResults[1], respResults[0]);
        const float diffBinResp = MaxRGBDiff(respResults[2], respResults[0]);
        const glm::vec4 centerEnv = envResults[0][size_t(H / 2u) * W + (W / 2u)];
        const glm::vec4 cornerEnv = envResults[0][0];
        std::cout << "  [M24-B1.1 SubE Resolve Parity] waveEnvDiff=" << diffWaveEnv
                  << " binEnvDiff=" << diffBinEnv
                  << " waveRespDiff=" << diffWaveResp
                  << " binRespDiff=" << diffBinResp
                  << " centerEnv=(" << centerEnv.r << "," << centerEnv.g << "," << centerEnv.b << "," << centerEnv.a << ")\n";
        M24_REFL_CHECK(diffWaveEnv < 1e-3f && diffBinEnv < 1e-3f &&
                       diffWaveResp < 1e-3f && diffBinResp < 1e-3f &&
                       centerEnv.a > 0.0f && (centerEnv.r + centerEnv.g + centerEnv.b) > 0.2f &&
                       cornerEnv.a < -0.5f,
                       "SubE Generic, WaveFastPath & Binned resolve produce matching ReflectionEnvironment/Response and clean empty clear");

        bindless.UnregisterMaterialRecord(matHandle, {});
        pass.Shutdown();
        arena.Shutdown();
        return true;
    }

    bool ReadTextureSubresourceRGBA16(RHITexture& tex,
                                       uint32_t layer,
                                       uint32_t mip,
                                       std::vector<glm::vec4>& pixels,
                                       uint32_t& outW,
                                       uint32_t& outH) {
        if (!tex.IsValid() || mip >= tex.GetMipCount() ||
            layer >= tex.GetDesc().ArrayLayers || tex.GetFormat() != RHITextureFormat::RGBA16_FLOAT) {
            return false;
        }
        auto& device = RHIDevice::Get();
        const auto alignment = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment;
        const auto align = [](uint32_t value, uint32_t step) { return (value + step - 1u) / step * step; };
        const uint32_t w = std::max(1u, tex.GetWidth() >> mip);
        const uint32_t h = std::max(1u, tex.GetHeight() >> mip);
        outW = w;
        outH = h;
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = align(w * 8u, alignment.uploadBufferTextureRow);
        layout.slicePitch = align(layout.rowPitch * h, alignment.uploadBufferTextureSlice);

        RHIBufferDesc desc{};
        desc.Size = layout.slicePitch;
        desc.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHIBuffer readback;
        RHICommandBuffer commands;
        if (!readback.Init(desc) || !commands.Init() || !commands.Begin()) {
            return false;
        }

        RHITextureBarrier toCopy(tex.GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
        toCopy.MipOffset = static_cast<uint16_t>(mip);
        toCopy.MipNum = 1u;
        toCopy.LayerOffset = static_cast<uint16_t>(layer);
        toCopy.LayerNum = 1u;
        RHIBarrierGroup toCopyGroup{};
        toCopyGroup.AddTexture(toCopy);
        commands.PipelineBarrier(toCopyGroup);

        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        region.mipOffset = static_cast<nri::Dim_t>(mip);
        region.layerOffset = static_cast<nri::Dim_t>(layer);
        region.planes = nri::PlaneBits::COLOR;
        commands.ReadbackTextureToBuffer(*readback.GetNative(), layout, *tex.GetNative(), region);

        RHITextureBarrier toSRV(tex.GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
        toSRV.MipOffset = static_cast<uint16_t>(mip);
        toSRV.MipNum = 1u;
        toSRV.LayerOffset = static_cast<uint16_t>(layer);
        toSRV.LayerNum = 1u;
        RHIBarrierGroup toSRVGroup{};
        toSRVGroup.AddTexture(toSRV);
        commands.PipelineBarrier(toSRVGroup);

        if (!commands.End() || !commands.Submit() || !device.WaitIdle()) {
            return false;
        }
        const auto* src = static_cast<const uint8_t*>(readback.Map());
        if (!src) {
            return false;
        }
        pixels.resize(size_t(w) * size_t(h));
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t* row = src + size_t(y) * layout.rowPitch;
            for (uint32_t x = 0; x < w; ++x) {
                uint32_t rg = 0u;
                uint32_t ba = 0u;
                std::memcpy(&rg, row + size_t(x) * 8u, 4u);
                std::memcpy(&ba, row + size_t(x) * 8u + 4u, 4u);
                const glm::vec2 vrg = glm::unpackHalf2x16(rg);
                const glm::vec2 vba = glm::unpackHalf2x16(ba);
                pixels[size_t(y) * w + x] = glm::vec4(vrg.x, vrg.y, vba.x, vba.y);
            }
        }
        readback.Unmap();
        return true;
    }

    bool ReadCubeFaceRGBA16(RHITexture& cubemap, uint32_t face, std::vector<glm::vec4>& pixels, uint32_t mip = 0) {
        if (!cubemap.GetDesc().IsCubeMap) return false;
        uint32_t w = 0u, h = 0u;
        return ReadTextureSubresourceRGBA16(cubemap, face, mip, pixels, w, h);
    }

    bool ReadTexture2DMipRGBA16(RHITexture& tex, uint32_t mip, std::vector<glm::vec4>& pixels, uint32_t& outW, uint32_t& outH) {
        if (tex.GetDesc().IsCubeMap) return false;
        return ReadTextureSubresourceRGBA16(tex, 0u, mip, pixels, outW, outH);
    }

    bool RunSubtestF_DynamicCaptureGuardsBudgetFailureAndLRU(RHISceneRenderer& renderer, const std::filesystem::path& outputDir) {
        auto& device = RHIDevice::Get();
        renderer.ClearDynamicReflectionProbes();
        M24_REFL_CHECK(device.WaitIdle(), "SubF initial WaitIdle");

        const auto cube = RHIMesh::CreateCube(1.0f);
        M24_REFL_CHECK(cube != nullptr && cube->IsValid(), "SubF cube mesh");
        const auto cubeView = cube->CaptureView();
        M24_REFL_CHECK(cubeView != nullptr && cubeView->IsValid(), "SubF cube view");

        const auto manualHdrPath = outputDir / "m24_subf_manual_red.hdr";
        M24_REFL_CHECK(WriteSolidHDRFile(manualHdrPath, { 1.8f, 0.04f, 0.04f }), "SubF write manual probe HDR");

        const auto decalMatPath = outputDir / "M_SubFDecal.kiteasset";
        {
            std::ofstream out(decalMatPath, std::ios::binary | std::ios::trunc);
            out << "# KiteFileIdentity: 1 240320001\nName: M_SubFDecal\nAlbedoColor: [1, 0, 1, 1]\n";
            M24_REFL_CHECK(out.good(), "SubF write decal material");
        }

        auto renderView = [&](const RenderWorld& world,
                              const PerspectiveCamera& camera,
                              RHITexture& color,
                              RHITexture& depth,
                              const SceneRenderSettings& settings) {
            renderer.RenderWorldView(world, camera, &color, &depth, settings);
            return device.WaitIdle();
        };

        RHITexture color128, depth128;
        M24_REFL_CHECK(color128.Init(RHITextureDesc::RenderTarget2D(128u, 128u, RHITextureFormat::RGBA16_FLOAT)) &&
                       depth128.Init(RHITextureDesc::DepthStencil2D(128u, 128u)),
                       "SubF 128x128 targets");

        PerspectiveCamera cam(45.0f, 1.0f, 0.1f, 200.0f);
        cam.SetViewMatrix(
            glm::lookAtRH(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
            { 0.0f, 0.0f, 5.0f });

        SceneRenderSettings settings{};
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        settings.EnableShadows = false;
        settings.EnableSkybox = false;
        settings.EnableSSR = false;
        settings.EnableGTAO = false;
        settings.EnableToneMapping = false;
        settings.EnableFXAA = false;
        settings.EnableTAA = false;
        settings.EnableParticles = true;
        settings.ReflectionCaptureMaxProbesPerFrame = 4u;
        settings.ReflectionCaptureMaxFacesPerFrame = 6u;

        // 1. Overlapping dynamic + manual probes with VFX particle + DebugLines + decals
        RenderWorld world{};
        world.SceneInstanceID = 6402u;
        world.SceneLifetimeEpoch = 1u;
        world.SceneRevision = 1u;
        world.Skybox.Authored = true;
        world.Skybox.Enabled = false;
        world.DirectionalLight = RenderDirectionalLight{};
        world.DirectionalLight->Intensity = 0.0f;
        world.DirectionalLight->AmbientIntensity = 0.0f;

        auto wallMat = MakeEmissiveMaterial({ 0.04f, 2.0f, 0.04f }, 1.0f);
        auto mirrorMat = MakeChromeMaterial(0.03f, 1.0f);
        world.Meshes.push_back(MakeBoxInstance(6100u, cube, cubeView, wallMat, { 0.0f, 0.0f, -5.0f }, { 12.0f, 12.0f, 0.5f }));
        auto receiver = MakeBoxInstance(6101u, cube, cubeView, mirrorMat, { 0.0f, -2.5f, 0.0f }, { 1.6f, 0.4f, 1.6f });
        receiver.DecalReceiverMask = 0x05u;
        world.Meshes.push_back(receiver);

        RenderDecalVolume rtDecal{};
        rtDecal.EntityID = 6110u;
        rtDecal.StableUUID = UUID(6110u);
        rtDecal.MaterialPath = "M_SubFDecal.kiteasset";
        rtDecal.Opacity = 0.75f;
        rtDecal.EditorOnly = false;
        world.Decals.push_back(rtDecal);

        RenderDecalVolume edDecal = rtDecal;
        edDecal.EntityID = 6111u;
        edDecal.StableUUID = UUID(6111u);
        edDecal.EditorOnly = true;
        world.Decals.push_back(edDecal);

        // Bright red particle and debug lines along -Z in front of Probe A must be stripped by FilterCaptureWorld
        RenderDebugLine dbg{};
        dbg.From = { -2.0f, -2.0f, -2.5f };
        dbg.To = { 2.0f, 2.0f, -2.5f };
        dbg.Color = { 2.5f, 0.0f, 2.5f, 1.0f };
        world.DebugLines.push_back(dbg);

        world.VFX.EmitterHeaders.push_back(VFXEmitterHeader{});
        VFXRenderParticle p{};
        p.Position = { 0.0f, 0.0f, -2.0f };
        p.ScaleX = 6.0f;
        p.ScaleY = 6.0f;
        p.ScaleZ = 6.0f;
        p.ColorRG_Half = glm::packHalf2x16(glm::vec2(5.0f, 0.0f));
        p.ColorBA_Half = glm::packHalf2x16(glm::vec2(0.0f, 1.0f));
        world.VFX.Particles.push_back(p);
        RenderVFXEmitterBatch batch{};
        batch.ParticleOffset = 0u;
        batch.ParticleCount = 1u;
        batch.HeaderIndex = 0u;
        batch.IncludeInReflectionCaptures = false;
        world.VFX.Batches.push_back(batch);

        RenderReflectionProbe dynProbe{};
        dynProbe.EntityID = 6102u;
        dynProbe.StableUUID = UUID(6102u);
        dynProbe.Position = { 0.0f, 0.0f, 0.0f };
        dynProbe.BoxExtents = { 10.0f, 10.0f, 10.0f };
        dynProbe.DynamicCapture = true;
        dynProbe.CaptureMode = ReflectionProbeCaptureMode::Automatic;
        dynProbe.CaptureResolution = 32u;
        dynProbe.CaptureShadows = false;
        dynProbe.BlendDistance = 1.5f;

        RenderReflectionProbe manualProbe{};
        manualProbe.EntityID = 6103u;
        manualProbe.StableUUID = UUID(6103u);
        manualProbe.Position = { 3.0f, 0.0f, 0.0f };
        manualProbe.BoxExtents = { 8.0f, 8.0f, 8.0f };
        manualProbe.DynamicCapture = false;
        manualProbe.CubemapPath = manualHdrPath.generic_string();
        manualProbe.BlendDistance = 1.5f;

        world.ReflectionProbes = { dynProbe, manualProbe };
        M24_REFL_CHECK(renderView(world, cam, color128, depth128, settings),
                       "SubF frame with overlapping dynamic + manual probes + particles/overlays");

        const auto greenGen = renderer.GetDynamicReflectionProbe(dynProbe);
        M24_REFL_CHECK(greenGen != nullptr && greenGen->Cubemap != nullptr && greenGen->Cubemap->IsValid(),
                       "SubF dynamic probe captured valid cubemap generation");
        std::vector<glm::vec4> faceNegZ;
        M24_REFL_CHECK(ReadCubeFaceRGBA16(*greenGen->Cubemap, 5u, faceNegZ), "SubF read -Z face");
        const glm::vec3 negZCenter = AverageRegion(faceNegZ, 32u, 12u, 12u, 20u, 20u);
        M24_REFL_CHECK(negZCenter.g > 1.0f && negZCenter.r < 0.25f && negZCenter.b < 0.25f,
                       "SubF dynamic capture captured green wall and excluded red particle / magenta debug lines");

        // 2. Self-sampling feedback guard via retained generation alias in SetIBLMaps
        {
            RenderWorld fbWorld{};
            fbWorld.SceneInstanceID = 6403u;
            fbWorld.SceneLifetimeEpoch = 1u;
            fbWorld.SceneRevision = 1u;
            fbWorld.Skybox.Authored = true;
            fbWorld.Skybox.Enabled = true;
            fbWorld.Skybox.EnvironmentLighting = true;
            fbWorld.Skybox.Type = 1;
            fbWorld.DirectionalLight = RenderDirectionalLight{};
            fbWorld.DirectionalLight->Intensity = 0.0f;
            fbWorld.DirectionalLight->AmbientIntensity = 1.0f;
            fbWorld.Meshes.push_back(MakeBoxInstance(6120u, cube, cubeView, std::make_shared<RHIMaterial>(), { -4.0f, 0.0f, 0.0f }, { 0.5f, 8.0f, 8.0f }));

            RenderReflectionProbe fbProbe = dynProbe;
            fbProbe.EntityID = 6121u;
            fbProbe.StableUUID = UUID(6121u);

            auto retainedAlias = std::make_shared<RHITexture>(greenGen->Cubemap->RetainGeneration());
            renderer.SetIBLMaps(retainedAlias, retainedAlias, RHIMaterial::GetDefaultBRDFLUT());
            const auto fbRes = renderer.CaptureDynamicReflectionProbe(fbWorld, fbProbe);
            renderer.SetIBLMaps(
                RHIMaterial::GetDefaultIrradianceCubemap(),
                RHIMaterial::GetDefaultPrefilterCubemap(),
                RHIMaterial::GetDefaultBRDFLUT());
            M24_REFL_CHECK(fbRes.Success, "SubF self-feedback probe capture succeeds cleanly");
            const auto fbGen = renderer.GetDynamicReflectionProbe(fbProbe);
            std::vector<glm::vec4> fbFaceNegX;
            M24_REFL_CHECK(fbGen != nullptr && fbGen->Cubemap != nullptr &&
                           ReadCubeFaceRGBA16(*fbGen->Cubemap, 1u, fbFaceNegX),
                           "SubF read feedback-guarded probe -X face");
            const glm::vec3 fbAvg = AverageRegion(fbFaceNegX, 32u, 10u, 10u, 22u, 22u);
            M24_REFL_CHECK(fbAvg.g <= fbAvg.b + 0.15f && fbAvg.g < 1.0f,
                           "SubF IsCaptureFeedbackTexture/FillCaptureFeedbackHandles suppressed green cubemap self-feedback");
        }

        // 3. CachedWorldMeshStamps decal hashing with active WorldMeshStampCache (same SceneRevision)
        {
            const auto s0 = renderer.ComputeDynamicCaptureDomainStamps(world, dynProbe, settings);
            const auto s0Hit = renderer.ComputeDynamicCaptureDomainStamps(world, dynProbe, settings);
            M24_REFL_CHECK(s0.CombinedStamp == s0Hit.CombinedStamp,
                           "SubF CachedWorldMeshStamps hits identically when world unchanged");

            RenderWorld editedDecalWorld = world;
            editedDecalWorld.Decals[0].Opacity = 0.25f;
            editedDecalWorld.Decals[0].TintColor = { 0.2f, 0.9f, 0.4f, 1.0f };
            const auto sEdited = renderer.ComputeDynamicCaptureDomainStamps(editedDecalWorld, dynProbe, settings);
            M24_REFL_CHECK(sEdited.CombinedStamp != s0.CombinedStamp &&
                           sEdited.MaterialStamp != s0.MaterialStamp,
                           "SubF decal property edit invalidates active CachedWorldMeshStamps despite identical SceneRevision");

            // Touch decal material file on disk -> AssetStamp changes
            {
                std::ofstream out(decalMatPath, std::ios::binary | std::ios::trunc);
                out << "# KiteFileIdentity: 1 240320001\nName: M_SubFDecal\nAlbedoColor: [0, 1, 1, 1]\nExtra: 123456789\n";
                M24_REFL_CHECK(out.good(), "SubF rewrite decal material asset");
            }
            const auto sAssetChanged = renderer.ComputeDynamicCaptureDomainStamps(world, dynProbe, settings);
            M24_REFL_CHECK(sAssetChanged.AssetStamp != s0.AssetStamp &&
                           sAssetChanged.CombinedStamp != s0.CombinedStamp,
                           "SubF decal MaterialPath file update invalidates AssetStamp");
        }

        // 4. CaptureViewStateGuard main-target isolation + Mid-flight replacement + Forced failure retaining HasGeneration=true
        M24_REFL_CHECK(renderView(world, cam, color128, depth128, settings), "SubF settle decal asset invalidation at 128x128");
        const auto preResizeGen = renderer.GetDynamicReflectionProbe(dynProbe);
        M24_REFL_CHECK(preResizeGen != nullptr && preResizeGen->GenerationID > greenGen->GenerationID,
                       "SubF decal material file change triggered live dynamic probe recapture");

        RHITexture color96, depth96;
        M24_REFL_CHECK(color96.Init(RHITextureDesc::RenderTarget2D(96u, 64u, RHITextureFormat::RGBA16_FLOAT)) &&
                       depth96.Init(RHITextureDesc::DepthStencil2D(96u, 64u)),
                       "SubF resized 96x64 targets");
        M24_REFL_CHECK(renderView(world, cam, color96, depth96, settings), "SubF render into resized main target");
        const auto afterResizeGen = renderer.GetDynamicReflectionProbe(dynProbe);
        M24_REFL_CHECK(afterResizeGen != nullptr && afterResizeGen->GenerationID == preResizeGen->GenerationID,
                       "SubF CaptureViewStateGuard: main target resize preserves dynamic probe generation");

        // Mid-flight replacement: change wall to RED, start 2-face slice, then replace mid-flight with BLUE
        RenderWorld redWorld = world;
        redWorld.SceneRevision = 2u;
        redWorld.Meshes[0] = MakeBoxInstance(6100u, cube, cubeView, MakeEmissiveMaterial({ 2.0f, 0.04f, 0.04f }, 1.0f), { 0.0f, 0.0f, -5.0f }, { 12.0f, 12.0f, 0.5f });
        SceneRenderSettings sliceSettings = settings;
        sliceSettings.ReflectionCaptureMaxFacesPerFrame = 2u;
        M24_REFL_CHECK(renderView(redWorld, cam, color128, depth128, sliceSettings), "SubF red mid-flight slice 1");
        auto statusMid = renderer.GetDynamicReflectionProbeStatus(dynProbe);
        M24_REFL_CHECK(statusMid.has_value() &&
                       statusMid->HasGeneration &&
                       statusMid->ActiveGenerationID == preResizeGen->GenerationID &&
                       statusMid->Pending &&
                       statusMid->CompletedFaces == 2u,
                       "SubF mid-flight capture preserves green generation while 2/6 red faces pending");

        RenderWorld blueWorld = world;
        blueWorld.SceneRevision = 3u;
        blueWorld.Meshes[0] = MakeBoxInstance(6100u, cube, cubeView, MakeEmissiveMaterial({ 0.04f, 0.04f, 2.0f }, 1.0f), { 0.0f, 0.0f, -5.0f }, { 12.0f, 12.0f, 0.5f });
        blueWorld.Decals[0].Opacity = 0.55f;
        for (int step = 0; step < 3; ++step) {
            M24_REFL_CHECK(renderView(blueWorld, cam, color128, depth128, sliceSettings),
                           "SubF blue mid-flight replacement slice");
        }
        const auto blueGen = renderer.GetDynamicReflectionProbe(dynProbe);
        auto statusBlue = renderer.GetDynamicReflectionProbeStatus(dynProbe);
        M24_REFL_CHECK(blueGen != nullptr && blueGen->GenerationID > greenGen->GenerationID &&
                       statusBlue.has_value() && statusBlue->HasGeneration &&
                       !statusBlue->Pending && !statusBlue->Stale && !statusBlue->Failed,
                       "SubF mid-flight replacement completed cleanly without publishing partial red faces");
        M24_REFL_CHECK(ReadCubeFaceRGBA16(*blueGen->Cubemap, 5u, faceNegZ), "SubF read blue -Z face");
        const glm::vec3 blueCenter = AverageRegion(faceNegZ, 32u, 12u, 12u, 20u, 20u);
        M24_REFL_CHECK(blueCenter.b > 1.0f && blueCenter.r < 0.25f && blueCenter.g < 0.25f,
                       "SubF replaced capture reflects updated blue radiance cleanly");

        // Forced mid-flight failure: invalidate with YELLOW, let 2 faces capture, injectBeginCommandBuffer OOM on next slice
        RenderWorld yellowWorld = world;
        yellowWorld.SceneRevision = 4u;
        yellowWorld.Meshes[0] = MakeBoxInstance(6100u, cube, cubeView, MakeEmissiveMaterial({ 2.0f, 2.0f, 0.04f }, 1.0f), { 0.0f, 0.0f, -5.0f }, { 12.0f, 12.0f, 0.5f });
        M24_REFL_CHECK(renderView(yellowWorld, cam, color128, depth128, sliceSettings), "SubF yellow pre-fault slice 1");
        {
            bool injected = false;
            Kite::RHI::ScopedRHIFault fault([&](std::string_view op) -> std::optional<nri::Result> {
                if (op == "BeginCommandBuffer" && !injected) {
                    injected = true;
                    return nri::Result::OUT_OF_MEMORY;
                }
                return {};
            });
            renderer.RenderWorldView(yellowWorld, cam, &color128, &depth128, sliceSettings);
            device.WaitIdle();
            M24_REFL_CHECK(injected, "SubF forced capture failure hook fired during mid-flight slice");
        }
        const auto retainedAfterFail = renderer.GetDynamicReflectionProbe(dynProbe);
        const auto statusAfterFail = renderer.GetDynamicReflectionProbeStatus(dynProbe);
        M24_REFL_CHECK(retainedAfterFail != nullptr &&
                       retainedAfterFail->GenerationID == blueGen->GenerationID &&
                       retainedAfterFail->Cubemap->GetHandle() == blueGen->Cubemap->GetHandle() &&
                       statusAfterFail.has_value() &&
                       statusAfterFail->HasGeneration &&
                       statusAfterFail->ActiveGenerationID == blueGen->GenerationID &&
                       statusAfterFail->Failed &&
                       statusAfterFail->FailureCount > 0u &&
                       statusAfterFail->Stale &&
                       !statusAfterFail->LastDiagnostic.empty(),
                       "SubF forced mid-flight capture failure retains HasGeneration=true and accurate failed/stale status");
        M24_REFL_CHECK(ReadCubeFaceRGBA16(*retainedAfterFail->Cubemap, 5u, faceNegZ), "SubF read retained blue face after failure");
        M24_REFL_CHECK(AverageRegion(faceNegZ, 32u, 12u, 12u, 20u, 20u).b > 1.0f,
                       "SubF retained blue cubemap remains intact and uncorrupted after forced capture failure");

        // Recover after fault clears
        for (int step = 0; step < 3; ++step) {
            M24_REFL_CHECK(renderView(yellowWorld, cam, color128, depth128, sliceSettings), "SubF yellow recovery slice");
        }
        const auto recoveredGen = renderer.GetDynamicReflectionProbe(dynProbe);
        const auto recoveredStatus = renderer.GetDynamicReflectionProbeStatus(dynProbe);
        M24_REFL_CHECK(recoveredGen != nullptr && recoveredGen->GenerationID > blueGen->GenerationID &&
                       recoveredStatus.has_value() && recoveredStatus->HasGeneration &&
                       !recoveredStatus->Failed && !recoveredStatus->Stale && !recoveredStatus->Pending,
                       "SubF capture recovers cleanly after mid-flight fault clears");

        // 5. ReflectionCaptureCacheBudgetBytes LRU eviction and bounded bytes
        {
            renderer.ClearDynamicReflectionProbes();
            M24_REFL_CHECK(device.WaitIdle(), "SubF LRU WaitIdle");

            const uint64_t perProbeBytes = ReflectionCaptureContract::EstimateDynamicProbeCacheBytes(32u, 5u);
            RenderWorld lruWorld{};
            lruWorld.SceneInstanceID = 6404u;
            lruWorld.SceneLifetimeEpoch = 1u;
            lruWorld.SceneRevision = 1u;
            lruWorld.Skybox.Authored = true;
            lruWorld.Skybox.Enabled = false;
            lruWorld.Meshes.push_back(MakeBoxInstance(6200u, cube, cubeView, wallMat, { 500.0f, 500.0f, 500.0f }, { 1.0f, 1.0f, 1.0f }));

            auto makeLruProbe = [](uint32_t id, float zPos) {
                RenderReflectionProbe p{};
                p.EntityID = id;
                p.StableUUID = UUID(id);
                p.Position = { 0.0f, 0.0f, zPos };
                p.BoxExtents = { 6.0f, 6.0f, 6.0f };
                p.DynamicCapture = true;
                p.CaptureMode = ReflectionProbeCaptureMode::Automatic;
                p.CaptureResolution = 32u;
                p.CaptureShadows = false;
                return p;
            };
            const RenderReflectionProbe p1 = makeLruProbe(6201u, 0.0f);
            const RenderReflectionProbe p2 = makeLruProbe(6202u, 40.0f);
            const RenderReflectionProbe p3 = makeLruProbe(6203u, 80.0f);

            SceneRenderSettings lruSettings = settings;
            lruSettings.ReflectionCaptureMaxProbesPerFrame = 1u;
            lruSettings.ReflectionCaptureMaxFacesPerFrame = 6u;
            lruSettings.ReflectionCaptureCacheBudgetBytes = 2ull * perProbeBytes;

            lruWorld.ReflectionProbes = { p1, p2 };
            cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), { 0.0f, 0.0f, 1.0f });
            M24_REFL_CHECK(renderView(lruWorld, cam, color128, depth128, lruSettings), "SubF LRU warm p1");
            M24_REFL_CHECK(renderView(lruWorld, cam, color128, depth128, lruSettings), "SubF LRU warm p2");

            // Touch p2 so p1 is oldest LRU, then introduce p3
            cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 41.0f), glm::vec3(0.0f, 0.0f, 40.0f), glm::vec3(0.0f, 1.0f, 0.0f)), { 0.0f, 0.0f, 41.0f });
            M24_REFL_CHECK(renderView(lruWorld, cam, color128, depth128, lruSettings), "SubF LRU touch p2");

            lruWorld.ReflectionProbes.push_back(p3);
            cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 81.0f), glm::vec3(0.0f, 0.0f, 80.0f), glm::vec3(0.0f, 1.0f, 0.0f)), { 0.0f, 0.0f, 81.0f });
            M24_REFL_CHECK(renderView(lruWorld, cam, color128, depth128, lruSettings), "SubF LRU evict p1 for p3");

            const auto stats = renderer.GetDynamicReflectionCaptureCacheStats();
            M24_REFL_CHECK(stats.UsedBytes <= stats.BudgetBytes &&
                           stats.CachedProbeCount == 2u &&
                           stats.EvictionCount >= 1u &&
                           renderer.GetDynamicReflectionProbe(p1) == nullptr &&
                           renderer.GetDynamicReflectionProbe(p2) != nullptr &&
                           renderer.GetDynamicReflectionProbe(p3) != nullptr,
                           "SubF ReflectionCaptureCacheBudgetBytes enforces LRU eviction and bounded cache bytes");
        }

        std::cout << "  [SubtestF] Dynamic capture guards, decal stamp cache, mid-flight failure/replacement, and LRU eviction PASS\n";
        return true;
    }

    bool VerifyOctahedralBorderGutters(RHITexture& octTex, uint32_t mip, float& outMaxErr) {
        std::vector<glm::vec4> px;
        uint32_t w = 0u, h = 0u;
        if (!ReadTexture2DMipRGBA16(octTex, mip, px, w, h) || w < 4u || w != h) {
            return false;
        }
        outMaxErr = 0.0f;
        const auto checkPair = [&](uint32_t bx, uint32_t by, uint32_t sx, uint32_t sy) {
            const glm::vec3 b(px[size_t(by) * w + bx]);
            const glm::vec3 s(px[size_t(sy) * w + sx]);
            const float d = std::max({ std::abs(b.r - s.r), std::abs(b.g - s.g), std::abs(b.b - s.b) });
            outMaxErr = std::max(outMaxErr, d);
        };
        // 4 corners -> diagonally opposite inner corner
        checkPair(0u,     0u,     w - 2u, w - 2u);
        checkPair(w - 1u, 0u,     1u,     w - 2u);
        checkPair(0u,     w - 1u, w - 2u, 1u);
        checkPair(w - 1u, w - 1u, 1u,     1u);
        // Horizontal borders -> mirrored x, adjacent inner row
        for (uint32_t x = 1u; x < w - 1u; ++x) {
            checkPair(x, 0u,     w - 1u - x, 1u);
            checkPair(x, w - 1u, w - 1u - x, w - 2u);
        }
        // Vertical borders -> adjacent inner column, mirrored y
        for (uint32_t y = 1u; y < w - 1u; ++y) {
            checkPair(0u,     y, 1u,     w - 1u - y);
            checkPair(w - 1u, y, w - 2u, w - 1u - y);
        }
        return outMaxErr < 1e-3f;
    }

    bool RunSubtestG_OctahedralPrefilterGuttersAndFallback(RHISceneRenderer& renderer, const std::filesystem::path& outputDir) {
        auto& device = RHIDevice::Get();
        renderer.ClearDynamicReflectionProbes();
        M24_REFL_CHECK(device.WaitIdle(), "SubG initial WaitIdle");

        const auto cube = RHIMesh::CreateCube(1.0f);
        const auto sphere = RHIMesh::CreateSphere(0.85f, 32u, 48u);
        M24_REFL_CHECK(cube && cube->IsValid() && sphere && sphere->IsValid(), "SubG meshes valid");
        const auto cubeView = cube->CaptureView();
        const auto sphereView = sphere->CaptureView();

        M24_REFL_CHECK(
            WriteHDRImageFile(outputDir / "m24_oct_pattern.hdr", 64u, 32u, [](float u, float v) {
                const bool left = u < 0.5f;
                const bool top = v < 0.5f;
                if (left && top) return glm::vec3(2.2f, 0.25f, 0.15f);
                if (!left && top) return glm::vec3(0.20f, 2.1f, 0.25f);
                if (left && !top) return glm::vec3(0.20f, 0.35f, 2.3f);
                return glm::vec3(1.9f, 1.5f, 0.20f);
            }),
            "SubG write pattern HDR");

        // Surround origin with 6 bright distinct emissive walls covering all directions & octahedral borders/corners.
        auto makeSurroundedWorld = [&](const glm::vec3& negZWallColor, float sphereRoughness, uint32_t res = 128u) {
            RenderWorld w{};
            w.SceneInstanceID = 7401u;
            w.SceneLifetimeEpoch = 1u;
            w.SceneRevision = 1u;
            w.Skybox.Authored = true;
            w.Skybox.Enabled = false;
            w.Meshes.push_back(MakeBoxInstance(7001u, cube, cubeView, MakeEmissiveMaterial({ 2.4f, 0.2f, 0.1f }, 1.0f), {  8.0f,  0.0f,  0.0f }, { 0.5f, 16.0f, 16.0f }));
            w.Meshes.push_back(MakeBoxInstance(7002u, cube, cubeView, MakeEmissiveMaterial({ 0.1f, 1.8f, 2.2f }, 1.0f), { -8.0f,  0.0f,  0.0f }, { 0.5f, 16.0f, 16.0f }));
            w.Meshes.push_back(MakeBoxInstance(7003u, cube, cubeView, MakeEmissiveMaterial({ 0.2f, 2.2f, 0.3f }, 1.0f), {  0.0f,  8.0f,  0.0f }, { 16.0f, 0.5f, 16.0f }));
            w.Meshes.push_back(MakeBoxInstance(7004u, cube, cubeView, MakeEmissiveMaterial({ 2.0f, 1.4f, 0.1f }, 1.0f), {  0.0f, -8.0f,  0.0f }, { 16.0f, 0.5f, 16.0f }));
            w.Meshes.push_back(MakeBoxInstance(7005u, cube, cubeView, MakeEmissiveMaterial({ 0.05f, 0.05f, 0.05f }, 1.0f), { 0.0f,  0.0f,  8.0f }, { 16.0f, 16.0f, 0.5f }));
            w.Meshes.push_back(MakeBoxInstance(7007u, cube, cubeView, MakeEmissiveMaterial({ 0.2f, 1.6f, 6.0f }, 1.0f), { 0.0f, 1.5f, 6.8f }, { 2.8f, 2.8f, 0.2f }));
            w.Meshes.push_back(MakeBoxInstance(7006u, cube, cubeView, MakeEmissiveMaterial(negZWallColor, 1.0f), {  0.0f,  0.0f, -8.0f }, { 16.0f, 16.0f, 0.5f }));

            RenderMeshInstance sph = MakeBoxInstance(7010u, sphere, sphereView, MakeChromeMaterial(sphereRoughness, 1.0f), { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f });
            w.Meshes.push_back(sph);

            RenderReflectionProbe probe{};
            probe.EntityID = 7101u;
            probe.StableUUID = UUID(7101u);
            probe.Position = { 0.0f, 1.5f, 0.0f };
            probe.BoxExtents = { 7.5f, 7.5f, 7.5f };
            probe.DynamicCapture = true;
            probe.ParallaxCorrected = false;
            probe.CaptureResolution = res;
            probe.CaptureShadows = false;
            probe.StorageMode = ReflectionProbeStorageMode::Octahedral;
            w.ReflectionProbes.push_back(probe);
            return w;
        };

        constexpr uint32_t W = 128u;
        constexpr uint32_t H = 128u;
        RHITexture colorTex, depthTex;
        M24_REFL_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA16_FLOAT)) &&
                       depthTex.Init(RHITextureDesc::DepthStencil2D(W, H)),
                       "SubG render targets init");

        PerspectiveCamera cam(50.0f, 1.0f, 0.1f, 50.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 3.2f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 0.0f, 3.2f));

        auto makeSettings = [](ReflectionProbeStorageMode mode, GeometryVisibilityMode geoMode) {
            SceneRenderSettings s{};
            s.GeometryRouteMode = geoMode;
            s.ProbeStorageMode = mode;
            s.EnableBindlessMaterials = true;
            s.EnableClusteredLighting = false;
            s.EnableShadows = false;
            s.EnableSkybox = false;
            s.EnableGTAO = false;
            s.EnableSSR = false;
            s.EnablePlanarReflections = false;
            s.EnableToneMapping = true;
            s.EnableParticles = false;
            s.EnableStudioLightLobes = false;
            s.EnableTAA = false;
            return s;
        };

        // 1. Dynamic capture Cube 128 -> Oct 256 (5 mips) & Cube 16 -> Oct 32 (4 mips >=4x4) + border gutters
        RenderWorld w128 = makeSurroundedWorld({ 2.2f, 0.15f, 2.0f }, 0.04f, 128u);
        SceneRenderSettings sOctFwd = makeSettings(ReflectionProbeStorageMode::Octahedral, GeometryVisibilityMode::CPUForward);
        renderer.RenderWorldView(w128, cam, &colorTex, &depthTex, sOctFwd);
        M24_REFL_CHECK(renderer.WasLastRenderSuccessful() && !renderer.GetDiagnostics().HasErrors() && device.WaitIdle(),
                       "SubG 128->256 dynamic Octahedral capture render");

        const auto gen128 = renderer.GetDynamicReflectionProbe(w128.ReflectionProbes[0]);
        const auto st128 = renderer.GetDynamicReflectionProbeStatus(w128.ReflectionProbes[0]);
        const uint64_t expectedOct128 = ReflectionCaptureContract::EstimateOctahedralTextureBytes(256u, 5u, nri::Format::RGBA16_SFLOAT);
        const uint64_t expectedCube128 = ReflectionCaptureContract::EstimateCubemapTextureBytes(128u, 5u, nri::Format::RGBA16_SFLOAT);
        M24_REFL_CHECK(gen128 != nullptr &&
                       gen128->EffectiveStorageMode == ReflectionProbeStorageMode::Octahedral &&
                       gen128->Octahedral != nullptr && gen128->Octahedral->IsValid() &&
                       gen128->Cubemap == nullptr && gen128->RawCubemap == nullptr &&
                       gen128->Octahedral->GetWidth() == 256u && gen128->Octahedral->GetHeight() == 256u &&
                       gen128->Octahedral->GetMipCount() == 5u &&
                       st128.has_value() &&
                       st128->EffectiveStorageMode == ReflectionProbeStorageMode::Octahedral &&
                       st128->ResidentBytes == expectedOct128 &&
                       st128->FallbackReason.empty(),
                       "SubG Cube 128 -> Oct 256 (5 mips) active with ~33.3% VRAM footprint");

        float errMip0 = 0.0f, errMip4 = 0.0f;
        M24_REFL_CHECK(VerifyOctahedralBorderGutters(*gen128->Octahedral, 0u, errMip0) &&
                       VerifyOctahedralBorderGutters(*gen128->Octahedral, 4u, errMip4),
                       "SubG 1-texel mirrored octahedral border gutters match on mip 0 (256x256) and mip 4 (16x16)");

        // Dynamic Cube 16 -> Oct 32 (4 mips, coarsest mip = 4x4) alongside live Cube 128 probe
        RenderWorld w16 = w128;
        RenderReflectionProbe probe16 = w128.ReflectionProbes[0];
        probe16.EntityID = 7102u;
        probe16.StableUUID = UUID(7102u);
        probe16.CaptureResolution = 16u;
        w16.ReflectionProbes.push_back(probe16);
        renderer.RenderWorldView(w16, cam, &colorTex, &depthTex, sOctFwd);
        M24_REFL_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubG 16->32 Oct render");
        const auto gen16 = renderer.GetDynamicReflectionProbe(probe16);
        M24_REFL_CHECK(gen16 != nullptr &&
                       gen16->Octahedral != nullptr &&
                       gen16->Octahedral->GetWidth() == 32u &&
                       gen16->Octahedral->GetMipCount() == 4u,
                       "SubG Cube 16 -> Oct 32 stops at 4 mips so coarsest mip stays >= 4x4");

        const auto octStats2 = renderer.GetOctahedralPrefilterStats();
        const uint64_t expectedCube16Mip4 = ReflectionCaptureContract::EstimateCubemapTextureBytes(16u, 4u, nri::Format::RGBA16_SFLOAT);
        const uint64_t expectedOct16 = ReflectionCaptureContract::EstimateOctahedralTextureBytes(32u, 4u, nri::Format::RGBA16_SFLOAT);
        M24_REFL_CHECK(octStats2.OctahedralProbeCount == 2u &&
                       octStats2.TotalOctahedralBytes == expectedOct128 + expectedOct16 &&
                       octStats2.SavedVsCubemapBytes == (expectedCube128 - expectedOct128) + (expectedCube16Mip4 - expectedOct16),
                       "SubG OctahedralPrefilterStats reports exact probe counts, byte usage, and savings");

        // 2. Two-tap trilinear roughness sweep & Cubemap parity across CPUForward + VisibilityIndexed
        renderer.ClearDynamicReflectionProbes();
        M24_REFL_CHECK(device.WaitIdle(), "SubG resetWait");
        float maxSweepDiff = 0.0f;
        float prevPeakBlue = 1e9f;
        for (float r : { 0.04f, 0.25f, 0.55f, 0.85f }) {
            RenderWorld rw = makeSurroundedWorld({ 2.2f, 0.15f, 2.0f }, r, 64u);
            rw.SceneRevision = static_cast<uint64_t>(r * 100.0f) + 10u;

            std::vector<glm::vec4> pxCubeFwd, pxOctFwd, pxOctVis;
            renderer.RenderWorldView(rw, cam, &colorTex, &depthTex,
                                     makeSettings(ReflectionProbeStorageMode::Cubemap, GeometryVisibilityMode::CPUForward));
            M24_REFL_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle() &&
                           renderer.GetIntermediateHDRTarget() &&
                           ReadTexture2DRGBA16(*renderer.GetIntermediateHDRTarget(), pxCubeFwd),
                           "SubG Cubemap ref sweep");

            renderer.RenderWorldView(rw, cam, &colorTex, &depthTex,
                                     makeSettings(ReflectionProbeStorageMode::Octahedral, GeometryVisibilityMode::CPUForward));
            M24_REFL_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle() &&
                           renderer.GetIntermediateHDRTarget() &&
                           ReadTexture2DRGBA16(*renderer.GetIntermediateHDRTarget(), pxOctFwd),
                           "SubG Octahedral Forward sweep");

            renderer.RenderWorldView(rw, cam, &colorTex, &depthTex,
                                     makeSettings(ReflectionProbeStorageMode::Octahedral, GeometryVisibilityMode::VisibilityIndexed));
            M24_REFL_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle() &&
                           renderer.GetLastEffectiveViewRoute().VisibilityBufferActive &&
                           renderer.GetIntermediateHDRTarget() &&
                           ReadTexture2DRGBA16(*renderer.GetIntermediateHDRTarget(), pxOctVis),
                           "SubG Octahedral VisBuffer sweep");

            uint32_t sphX = W / 2u, sphY = H / 2u;
            (void)ProjectWorldToPixel(cam, W, H, { 0.0f, 0.0f, 0.85f }, sphX, sphY);
            const float diffFwd = MeanRGBDiff(pxOctFwd, pxCubeFwd);
            const float diffVis = MeanRGBDiff(pxOctVis, pxOctFwd);
            maxSweepDiff = std::max({ maxSweepDiff, diffFwd, diffVis });
            const float peakBlue = SampleWindowAroundPixel(pxOctVis, W, H, sphX, sphY, 1u).b;
            std::cout << "  [SubG Sweep] r=" << r << " peakB=" << peakBlue
                      << " diffFwd=" << diffFwd << " diffVis=" << diffVis << "\n";
            M24_REFL_CHECK(diffFwd < 0.08f && diffVis < 0.025f,
                           "SubG Octahedral matches Cubemap reference and Forward/VisBuffer across roughness transitions");

            M24_REFL_CHECK(peakBlue < prevPeakBlue - 0.02f,
                           "SubG manual two-tap trilinear prefilter softens specular highlight monotonically with roughness");
            prevPeakBlue = peakBlue;
        }

        // 3. Static CubemapPath Octahedral probe bound at t9..t12 across ForwardPBR & VisibilityBuffer
        {
            RenderWorld staticWorld{};
            staticWorld.SceneInstanceID = 7402u;
            staticWorld.SceneLifetimeEpoch = 1u;
            staticWorld.SceneRevision = 1u;
            staticWorld.Skybox.Authored = true;
            staticWorld.Skybox.Enabled = false;
            staticWorld.Meshes.push_back(MakeBoxInstance(7020u, sphere, sphereView, MakeChromeMaterial(0.28f, 1.0f),
                                                         { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f }));
            RenderReflectionProbe stProbe{};
            stProbe.EntityID = 7201u;
            stProbe.StableUUID = UUID(7201u);
            stProbe.BoxExtents = { 8.0f, 8.0f, 8.0f };
            stProbe.DynamicCapture = false;
            stProbe.CubemapPath = "m24_oct_pattern.hdr";
            stProbe.StorageMode = ReflectionProbeStorageMode::Octahedral;
            staticWorld.ReflectionProbes.push_back(stProbe);

            std::vector<glm::vec4> stCubeFwd, stOctFwd, stOctVis;
            renderer.ClearDynamicReflectionProbes();
            renderer.RenderWorldView(staticWorld, cam, &colorTex, &depthTex,
                                     makeSettings(ReflectionProbeStorageMode::Cubemap, GeometryVisibilityMode::CPUForward));
            M24_REFL_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle() &&
                           ReadTexture2DRGBA16(*renderer.GetIntermediateHDRTarget(), stCubeFwd),
                           "SubG Static Cubemap render");

            renderer.RenderWorldView(staticWorld, cam, &colorTex, &depthTex,
                                     makeSettings(ReflectionProbeStorageMode::Octahedral, GeometryVisibilityMode::CPUForward));
            M24_REFL_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle() &&
                           ReadTexture2DRGBA16(*renderer.GetIntermediateHDRTarget(), stOctFwd) &&
                           renderer.GetOctahedralPrefilterStats().OctahedralProbeCount >= 1u,
                           "SubG Static Octahedral Forward render & telemetry");

            renderer.RenderWorldView(staticWorld, cam, &colorTex, &depthTex,
                                     makeSettings(ReflectionProbeStorageMode::Octahedral, GeometryVisibilityMode::VisibilityIndexed));
            M24_REFL_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle() &&
                           ReadTexture2DRGBA16(*renderer.GetIntermediateHDRTarget(), stOctVis),
                           "SubG Static Octahedral VisibilityBuffer render");

            M24_REFL_CHECK(MeanRGBDiff(stOctFwd, stCubeFwd) < 0.045f &&
                           MeanRGBDiff(stOctVis, stOctFwd) < 0.025f,
                           "SubG Static CubemapPath Octahedral probe matches Cubemap reference cleanly");
        }

        // 4. Atomic sliced replacement + Forced Octahedral allocation & prefilter failures -> Cubemap fallback
        {
            renderer.ClearDynamicReflectionProbes();
            M24_REFL_CHECK(device.WaitIdle(), "SubG fallback resetWait");
            RenderWorld baseW = makeSurroundedWorld({ 0.2f, 2.2f, 0.2f }, 0.04f, 64u);
            SceneRenderSettings sOct6 = makeSettings(ReflectionProbeStorageMode::Octahedral, GeometryVisibilityMode::CPUForward);
            renderer.RenderWorldView(baseW, cam, &colorTex, &depthTex, sOct6);
            const auto genA = renderer.GetDynamicReflectionProbe(baseW.ReflectionProbes[0]);
            M24_REFL_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle() &&
                           genA && genA->EffectiveStorageMode == ReflectionProbeStorageMode::Octahedral,
                           "SubG base Octahedral generation before replacement");

            RenderWorld replW = makeSurroundedWorld({ 2.2f, 0.2f, 0.2f }, 0.04f, 64u);
            replW.SceneRevision = 2u;
            SceneRenderSettings sSlice = sOct6;
            sSlice.ReflectionCaptureMaxFacesPerFrame = 2u;
            renderer.RenderWorldView(replW, cam, &colorTex, &depthTex, sSlice);
            const auto stMid = renderer.GetDynamicReflectionProbeStatus(replW.ReflectionProbes[0]);
            M24_REFL_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle() &&
                           stMid.has_value() && stMid->HasGeneration && stMid->Pending &&
                           stMid->ActiveGenerationID == genA->GenerationID &&
                           stMid->EffectiveStorageMode == ReflectionProbeStorageMode::Octahedral,
                           "SubG sliced Octahedral replacement retains previous complete generation until final mip succeeds");

            // Fault 1: forced Octahedral texture allocation failure -> Cubemap fallback
            {
                bool injectedAlloc = false;
                Kite::RHI::ScopedRHIFault allocFault([&](std::string_view op) -> std::optional<nri::Result> {
                    if (op == "CreateTexture" && !injectedAlloc &&
                        Kite::RHI::ScopedRHIOperation::Resource().starts_with("DynamicReflectionProbeOctahedral_")) {
                        injectedAlloc = true;
                        return nri::Result::OUT_OF_MEMORY;
                    }
                    return {};
                });
                for (int step = 0; step < 3; ++step) {
                    renderer.RenderWorldView(replW, cam, &colorTex, &depthTex, sSlice);
                }
                M24_REFL_CHECK(injectedAlloc && device.WaitIdle(), "SubG forced Octahedral allocation fault fired");
            }
            const uint64_t expectedCube64 = ReflectionCaptureContract::EstimateCubemapTextureBytes(64u, 5u, nri::Format::RGBA16_SFLOAT);
            const auto genAllocFallback = renderer.GetDynamicReflectionProbe(replW.ReflectionProbes[0]);
            const auto stAllocFallback = renderer.GetDynamicReflectionProbeStatus(replW.ReflectionProbes[0]);
            M24_REFL_CHECK(genAllocFallback != nullptr &&
                           genAllocFallback->GenerationID > genA->GenerationID &&
                           genAllocFallback->EffectiveStorageMode == ReflectionProbeStorageMode::Cubemap &&
                           genAllocFallback->Cubemap != nullptr && genAllocFallback->Cubemap->IsValid() &&
                           stAllocFallback.has_value() &&
                           stAllocFallback->EffectiveStorageMode == ReflectionProbeStorageMode::Cubemap &&
                           stAllocFallback->ResidentBytes == expectedCube64 &&
                           stAllocFallback->FallbackReason.find("OCTAHEDRAL_ALLOCATION_FAILED") != std::string::npos &&
                           renderer.GetOctahedralPrefilterStats().CubemapFallbackCount >= 1u,
                           "SubG forced Octahedral allocation failure activates Cubemap fallback with explicit FallbackReason");

            // Fault 2: forced PrefilterOctahedral failure -> Cubemap fallback
            RenderWorld replW2 = makeSurroundedWorld({ 0.2f, 0.2f, 2.2f }, 0.04f, 64u);
            replW2.SceneRevision = 3u;
            {
                bool injectedPref = false;
                Kite::RHI::ScopedRHIFault prefFault([&](std::string_view op) -> std::optional<nri::Result> {
                    if (op == "PrefilterOctahedral" && !injectedPref) {
                        injectedPref = true;
                        return nri::Result::FAILURE;
                    }
                    return {};
                });
                renderer.RenderWorldView(replW2, cam, &colorTex, &depthTex, sOct6);
                M24_REFL_CHECK(injectedPref && device.WaitIdle(), "SubG forced PrefilterOctahedral fault fired");
            }
            const auto genPrefFallback = renderer.GetDynamicReflectionProbe(replW2.ReflectionProbes[0]);
            const auto stPrefFallback = renderer.GetDynamicReflectionProbeStatus(replW2.ReflectionProbes[0]);
            M24_REFL_CHECK(genPrefFallback != nullptr &&
                           genPrefFallback->EffectiveStorageMode == ReflectionProbeStorageMode::Cubemap &&
                           genPrefFallback->Cubemap != nullptr &&
                           stPrefFallback.has_value() &&
                           stPrefFallback->EffectiveStorageMode == ReflectionProbeStorageMode::Cubemap &&
                           stPrefFallback->ResidentBytes == expectedCube64 &&
                           stPrefFallback->FallbackReason.find("OCTAHEDRAL_PREFILTER_FAILED") != std::string::npos,
                           "SubG forced Octahedral prefilter failure activates Cubemap fallback cleanly");
        }

        std::cout << "  [SubtestG] Octahedral prefilter (Cube N->2*N), border gutters (mip0Err=" << errMip0
                  << ", mip4Err=" << errMip4 << "), trilinear sweep (maxDiff=" << maxSweepDiff
                  << "), static CubemapPath & forced Cubemap fallback PASS\n";
        return true;
    }

    bool TestGPU(RHIType backend, const std::filesystem::path& outputDir) {
        const char* backendName = (backend == RHIType::Vulkan) ? "vulkan" : "dx12";
        std::cout << "=== M24ReflectionProbe_" << backendName << " ===\n";

        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        M24_REFL_CHECK(device.Init(devDesc), "RHIDevice::Init failed");
        const uint32_t errStart = Kite::RHI::GetRHIValidationErrorCount();

        FileSystem::SetAssetDirectory(outputDir);
        bool ok = true;
        RHISceneRenderer renderer;
        if (!renderer.Init(device, false)) {
            std::cerr << "FAIL: RHISceneRenderer::Init failed\n";
            ok = false;
        }
        ok = ok && RunSubtestA_BoxSphereOverlapParity(renderer, outputDir);
        ok = ok && RunSubtestB_ParallaxParity(renderer);
        ok = ok && RunSubtestC_FourProbesAndGTAO(renderer);
        ok = ok && RunSubtestD_SSRPlanarSurfaceNormalUnification(renderer);
        ok = ok && RunSubtestF_DynamicCaptureGuardsBudgetFailureAndLRU(renderer, outputDir);
        ok = ok && RunSubtestG_OctahedralPrefilterGuttersAndFallback(renderer, outputDir);
        renderer.Shutdown();
        ok = ok && RunSubtestE_ResolveModesReflectionParity();

        const uint32_t valErrs = Kite::RHI::GetRHIValidationErrorCount();
        device.WaitIdle();
        device.Shutdown();
        M24_REFL_CHECK(ok && valErrs == errStart,
                       std::string("Validation errors delta=") + std::to_string(valErrs - errStart));
        std::cout << "PASS M24ReflectionProbe_" << backendName << "\n";
        return true;
    }
} // namespace

int main(int argc, char** argv) {
    const std::string mode = (argc > 1) ? argv[1] : "cpu";
    if (mode == "cpu") {
        return TestCPU() ? 0 : 1;
    }
    const std::filesystem::path outDir = (argc > 2)
        ? std::filesystem::path(argv[2])
        : (std::filesystem::current_path() / "M24ReflectionProbe_out");
    if (mode == "dx12") {
        return TestGPU(Kite::RHI::RHIType::Direct3D12, outDir) ? 0 : 1;
    }
    if (mode == "vulkan") {
        return TestGPU(Kite::RHI::RHIType::Vulkan, outDir) ? 0 : 1;
    }
    std::cerr << "Usage: KiteM24ReflectionProbeTests [cpu|dx12|vulkan] [outDir]\n";
    return 1;
}
