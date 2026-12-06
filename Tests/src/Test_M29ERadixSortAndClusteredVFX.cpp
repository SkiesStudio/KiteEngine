#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include "Test_MinimalRenderSettings.hpp"
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    Kite::RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        using namespace Kite::RHI;
        switch (layout) {
            case nri::Layout::COLOR_ATTACHMENT:                  return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT:          return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY:            return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE:                   return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE:           return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE:                       return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION:                  return RHIResourceLayout::CopyDest;
            case nri::Layout::RESOLVE_SOURCE:                    return RHIResourceLayout::ResolveSource;
            case nri::Layout::RESOLVE_DESTINATION:               return RHIResourceLayout::ResolveDest;
            case nri::Layout::PRESENT:                           return RHIResourceLayout::Present;
            case nri::Layout::UNDEFINED:
            default:                                             return RHIResourceLayout::Undefined;
        }
    }

    bool ReadbackRGBA8Pixels(Kite::RHI::RHIDevice& device,
                             const Kite::RHI::RHITexture& tex,
                             Kite::RHI::RHIResourceLayout currentLayout,
                             std::vector<uint32_t>& outPixels) {
        using namespace Kite::RHI;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint64_t rowPitch = static_cast<uint64_t>(w) * sizeof(uint32_t);
        const uint64_t byteSize = rowPitch * h;

        RHIBuffer rb;
        RHIBufferDesc rbDesc{};
        rbDesc.Size = byteSize;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M29E_ColorRB";
        if (!rb.Init(rbDesc)) {
            return false;
        }

        RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) {
            return false;
        }
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        if (currentLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), currentLayout, RHIResourceLayout::CopySource);
        }
        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = static_cast<uint32_t>(rowPitch);
        dl.slicePitch = static_cast<uint32_t>(byteSize);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
        if (currentLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, currentLayout);
        }
        cmd.End();
        if (!cmd.Submit() || !device.WaitIdle()) {
            return false;
        }

        const auto* mapped = static_cast<const uint32_t*>(rb.Map());
        if (!mapped) return false;
        outPixels.assign(mapped, mapped + (static_cast<size_t>(w) * h));
        rb.Unmap();
        return true;
    }

    double ComputeImagePSNR(const std::vector<uint32_t>& refRGBA,
                            const std::vector<uint32_t>& testRGBA) {
        if (refRGBA.empty() || refRGBA.size() != testRGBA.size()) {
            return 0.0;
        }
        double sumSq = 0.0;
        for (size_t i = 0u; i < refRGBA.size(); ++i) {
            const glm::vec4 a = glm::unpackUnorm4x8(refRGBA[i]);
            const glm::vec4 b = glm::unpackUnorm4x8(testRGBA[i]);
            const double dr = static_cast<double>(a.r) - static_cast<double>(b.r);
            const double dg = static_cast<double>(a.g) - static_cast<double>(b.g);
            const double db = static_cast<double>(a.b) - static_cast<double>(b.b);
            sumSq += dr * dr + dg * dg + db * db;
        }
        const double mse = sumSq / (3.0 * static_cast<double>(refRGBA.size()));
        if (mse <= 1e-12) {
            return 100.0;
        }
        return 10.0 * std::log10(1.0 / mse);
    }

    void ComputeImageStats(const std::vector<uint32_t>& pixels,
                           uint32_t& outLitPixels,
                           double& outMeanLuma) {
        outLitPixels = 0u;
        double sumLuma = 0.0;
        for (uint32_t px : pixels) {
            const glm::vec4 c = glm::unpackUnorm4x8(px);
            const double luma = 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
            sumLuma += luma;
            if (luma > 0.01) {
                ++outLitPixels;
            }
        }
        outMeanLuma = pixels.empty() ? 0.0 : (sumLuma / static_cast<double>(pixels.size()));
    }

    bool VerifySortPermutationAndDepth(const Kite::VFXGpuViewSortReadback& sortRB,
                                       const std::vector<Kite::VFXRenderParticle>& particles,
                                       const glm::vec3& camPos,
                                       uint32_t poolCap,
                                       const std::string& label,
                                       bool& ok) {
        ok &= Check(sortRB.Valid, label + ": sort readback must be valid");
        ok &= Check(sortRB.IndirectInstanceNum == sortRB.VisibleCount,
                    label + ": IndirectInstanceNum must equal VisibleCount");
        if (!sortRB.Valid || sortRB.VisibleCount == 0u) {
            return false;
        }

        std::vector<uint8_t> seen(poolCap, 0u);
        uint32_t keyOrderErrors = 0u;
        uint32_t depthOrderErrors = 0u;
        uint32_t dupErrors = 0u;
        uint32_t rangeErrors = 0u;

        float prevDistSq = 1e38f;
        for (uint32_t i = 0u; i < sortRB.VisibleCount; ++i) {
            if (i + 1u < sortRB.VisibleCount && sortRB.SortKeys[i] > sortRB.SortKeys[i + 1u]) {
                ++keyOrderErrors;
            }
            const uint32_t pIdx = sortRB.SortedIndices[i];
            if (pIdx >= particles.size() || pIdx >= poolCap) {
                ++rangeErrors;
                continue;
            }
            if (seen[pIdx] != 0u) {
                ++dupErrors;
            }
            seen[pIdx] = 1u;

            const glm::vec3 diff = particles[pIdx].Position - camPos;
            const float distSq = glm::dot(diff, diff);
            if (i > 0u && distSq > prevDistSq + 1e-2f) {
                ++depthOrderErrors;
            }
            prevDistSq = distSq;
        }

        ok &= Check(keyOrderErrors == 0u,
                    label + ": Radix sort key monotonic violation count=" + std::to_string(keyOrderErrors));
        ok &= Check(depthOrderErrors == 0u,
                    label + ": World-space back-to-front depth order violation count=" + std::to_string(depthOrderErrors));
        ok &= Check(dupErrors == 0u,
                    label + ": Duplicate sorted index count=" + std::to_string(dupErrors));
        ok &= Check(rangeErrors == 0u,
                    label + ": Out-of-range sorted index count=" + std::to_string(rangeErrors));
        return keyOrderErrors == 0u && depthOrderErrors == 0u && dupErrors == 0u && rangeErrors == 0u;
    }

    bool RunBackendTests(Kite::RHI::RHIType backend) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        std::cout << "[Backend] Testing " << tag << "...\n";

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
        } dGuard;

        bool ok = true;
        RHISceneRenderer renderer;
        if (!renderer.Init(device, false)) {
            return Check(false, std::string(tag) + ": RHISceneRenderer::Init failed");
        }
        struct RendererGuard {
            RHI::RHIDevice* Dev;
            RHISceneRenderer* R;
            ~RendererGuard() {
                if (Dev) Dev->WaitIdle();
                if (R) R->Shutdown();
            }
        } rGuard{ &device, &renderer };

        // 0. Root Signature Reflection Audit (17 <= 64 DWORDs, Set 4 -> space3, 0 push constants)
        {
            uint32_t rc = 99u, rd = 0u, ds = 0u, dwords = 999u;
            const bool auditValid = renderer.GetVFXRootSignatureAuditForTest(rc, rd, ds, dwords);
            ok &= Check(auditValid, std::string(tag) + ": VFXTranslucentPass reflection audit must be valid");
            ok &= Check(rc == 0u, std::string(tag) + ": Expected 0 push constants, got " + std::to_string(rc));
            ok &= Check(rd == 6u, std::string(tag) + ": Expected 6 root descriptors, got " + std::to_string(rd));
            ok &= Check(ds == 5u, std::string(tag) + ": Expected 5 descriptor sets (with space3), got " + std::to_string(ds));
            ok &= Check(dwords == 17u && dwords <= 64u,
                        std::string(tag) + ": Expected 17 root DWORDs <= 64, got " + std::to_string(dwords));
        }

        constexpr uint32_t kW = 256u;
        constexpr uint32_t kH = 256u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M29E_RadixCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!col.Init(colDesc) ||
            !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M29E_RadixDep"))) {
            return Check(false, std::string(tag) + ": Failed creating RT textures");
        }

        auto viewTargets = std::make_shared<RHI::RHIViewTargets>();
        RHI::RHIViewTargetDesc vtDesc{};
        vtDesc.Width = kW;
        vtDesc.Height = kH;
        vtDesc.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
        vtDesc.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
        vtDesc.Samples = 1u;
        vtDesc.HistoryCount = 2u;
        vtDesc.OwnPrimary = false;
        vtDesc.EnableNormal = true;
        vtDesc.EnableVelocity = true;
        if (!viewTargets->Configure(vtDesc, &col, &dep)) {
            return Check(false, std::string(tag) + ": RHIViewTargets::Configure failed");
        }

        SceneRenderSettings baseSettings = Kite::TestSupport::MakeMinimalRenderSettings();
        baseSettings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        baseSettings.EnableParticles = true;
        baseSettings.EnableClusteredLighting = false;
        baseSettings.EnableBindlessMaterials = true;
        baseSettings.EnableShadows = false;
        baseSettings.EnableSkybox = false;
        baseSettings.EnableDecals = false;
        baseSettings.EnableVolumetricFog = false;
        baseSettings.EnableGTAO = false;
        baseSettings.EnableContactShadows = false;
        baseSettings.EnableBloom = false;
        baseSettings.EnableTAA = false;
        baseSettings.EnableFXAA = false;
        baseSettings.EnableToneMapping = false;

        // ---------------------------------------------------------------------
        // Subtest A: 131,072-Particle Compact-Before-Sort 4-Pass GPU Radix Sort
        // ---------------------------------------------------------------------
        {
            constexpr uint32_t kCap = 131072u;
            constexpr uint64_t kPoolKey = 0x29E00128ull;

            auto makeRadixWorld = [&](uint64_t tickId, uint32_t spawnCount, bool resetPool) {
                RenderWorld w{};
                VFXEmitterHeader hdr{};
                hdr.LocalToWorld = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -60.0f));
                w.VFX.EmitterHeaders.push_back(hdr);

                RenderVFXEmitterBatch batch{};
                batch.IsGpuIndirect = true;
                batch.RequiresViewSort = true;
                batch.GpuPoolKey = kPoolKey;
                batch.GpuPoolCapacity = kCap;
                batch.GeometryMode = VFXGeometryMode::Billboard;
                batch.BlendMode = VFXBlendMode::AlphaBlend;
                batch.ShadingModel = VFXShadingModel::Unlit;
                batch.BoundsMin = glm::vec3(-50.0f, -50.0f, -120.0f);
                batch.BoundsMax = glm::vec3(50.0f, 50.0f, 0.0f);
                batch.HasValidBounds = true;
                w.VFX.Batches.push_back(batch);

                RenderVFXGpuEmitterStep step{};
                step.PersistentPoolKey = kPoolKey;
                step.LogicalTickID = tickId;
                step.PoolCapacity = kCap;
                step.BatchIndex = 0u;
                step.ResetPool = resetPool;
                step.SimulateStep = true;
                step.RequiresViewSort = true;

                auto& p = step.Params;
                p.LocalToWorld = hdr.LocalToWorld;
                p.TimeAndDrag = glm::vec4(1.0f / 60.0f, static_cast<float>(tickId) / 60.0f, 0.0f, 0.0f);
                p.Ranges0 = glm::vec4(5.0f, 6.0f, 0.0f, 0.0f); // zero initial speed for static depth distribution
                p.Ranges1 = glm::vec4(0.05f, 0.05f, 0.05f, 0.05f);
                p.StartColor = glm::vec4(1.0f);
                p.EndColor = glm::vec4(1.0f);
                p.ShapeParams = glm::vec4(20.0f, 20.0f, 40.0f, 0.0f); // Box x,y in [-10,10], z in [-80,-40]
                p.ShapeDirAndSurface = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
                p.CountsAndSeed = glm::uvec4(kCap, spawnCount, 777u, 91u);
                p.FlagsAndBridge = glm::uvec4(0u, 3u, 0u, resetPool ? 4u : 0u); // shapeType=3 (Box), World space
                p.IndirectAndFlipbook = glm::uvec4(6u, 1u, 1000u, (1u) | (1u << 8u));
                w.VFX.GpuEmitters.push_back(step);
                return w;
            };

            // A1: Full-visible 131,072 particles from camera at (0, 0, +10)
            PerspectiveCamera camFull;
            camFull.SetPosition(glm::vec3(0.0f, 0.0f, 10.0f));
            camFull.SetPerspective(60.0f, 1.0f, 0.1f, 500.0f);

            const RenderWorld wFull = makeRadixWorld(1ull, kCap, true);
            renderer.RenderWorldView(wFull, camFull, &col, &dep, baseSettings, nullptr, viewTargets, true);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": 128K radix sort full-visible frame failed");

            std::vector<VFXRenderParticle> particles;
            VFXGpuViewSortReadback sortFull{};
            ok &= Check(renderer.InspectVFXRenderParticlesForTest(kPoolKey, particles) && particles.size() == kCap,
                        std::string(tag) + ": Expected 131,072 GPU particle slots");
            ok &= Check(renderer.InspectVFXViewSortForTest(renderer.GetLastProductVFXViewKey(), kPoolKey, sortFull),
                        std::string(tag) + ": Full-visible view sort readback failed");
            ok &= Check(sortFull.VisibleCount == kCap,
                        std::string(tag) + ": Expected VisibleCount == 131072, got " + std::to_string(sortFull.VisibleCount));
            VerifySortPermutationAndDepth(sortFull, particles, camFull.GetPosition(), kCap, std::string(tag) + " Full128K", ok);

            const uint64_t liveVfxBytes = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VFXPools).CurrentBytes;
            ok &= Check(liveVfxBytes > 0ull, std::string(tag) + ": VFXPools telemetry CurrentBytes must be > 0");
            std::cout << "[Metric] " << tag << " 128K full visible=" << sortFull.VisibleCount
                      << " indirectInst=" << sortFull.IndirectInstanceNum
                      << " VFXPoolsCurrentBytes=" << liveVfxBytes << "\n";

            // A2: ~50% frustum-culled pass (camera moved to box center z = -60 looking -Z; compact-before-sort filters culled items)
            PerspectiveCamera camHalf;
            camHalf.SetPosition(glm::vec3(0.0f, 0.0f, -60.0f));
            camHalf.SetPerspective(60.0f, 1.0f, 0.1f, 500.0f);

            const RenderWorld wHalf = makeRadixWorld(2ull, 0u, false);
            renderer.RenderWorldView(wHalf, camHalf, &col, &dep, baseSettings, nullptr, viewTargets, true);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": 128K radix sort half-culled frame failed");

            VFXGpuViewSortReadback sortHalf{};
            ok &= Check(renderer.InspectVFXRenderParticlesForTest(kPoolKey, particles),
                        std::string(tag) + ": Half-culled particle readback failed");
            ok &= Check(renderer.InspectVFXViewSortForTest(renderer.GetLastProductVFXViewKey(), kPoolKey, sortHalf),
                        std::string(tag) + ": Half-culled view sort readback failed");
            ok &= Check(sortHalf.VisibleCount > 10000u && sortHalf.VisibleCount < 110000u,
                        std::string(tag) + ": Expected partial frustum cull count in (10000, 110000), got " +
                        std::to_string(sortHalf.VisibleCount));
            VerifySortPermutationAndDepth(sortHalf, particles, camHalf.GetPosition(), kCap, std::string(tag) + " HalfCulled128K", ok);
            std::cout << "[Metric] " << tag << " half-culled visible=" << sortHalf.VisibleCount
                      << " (compacted before sort)\n";
        }

        // ---------------------------------------------------------------------
        // Subtest B: 72-Light (>= 64) space3 Clustered VFX Parity (StandardPBR & VolumetricWrap)
        // ---------------------------------------------------------------------
        {
            PerspectiveCamera camLit;
            camLit.SetPosition(glm::vec3(0.0f, 0.0f, 5.0f));
            camLit.SetPerspective(60.0f, 1.0f, 0.1f, 200.0f);

            auto build72LightWorld = [&](VFXShadingModel model, float localIntensity) {
                RenderWorld w{};
                RenderDirectionalLight sun{};
                sun.Direction = glm::normalize(glm::vec3(0.3f, 0.8f, 0.4f));
                sun.Intensity = 0.0f;
                sun.AmbientIntensity = 0.0f;
                w.DirectionalLight = sun;

                // Place indices 0..15 far away so legacy 16-light b2 arrays illuminate 0 pixels.
                for (uint32_t i = 0u; i < 16u; ++i) {
                    RenderPointLight farP{};
                    farP.Position = glm::vec3(500.0f + static_cast<float>(i) * 5.0f, 0.0f, 0.0f);
                    farP.Radius = 2.0f;
                    farP.Intensity = localIntensity;
                    farP.Color = glm::vec3(1.0f, 0.2f, 0.2f);
                    w.PointLights.push_back(farP);
                }
                // Place 32 nearby point lights (indices 16..47 -> only evaluated via space3 clustered lists).
                for (uint32_t i = 0u; i < 32u; ++i) {
                    const uint32_t gx = i % 8u;
                    const uint32_t gy = i / 8u;
                    RenderPointLight p{};
                    p.Position = glm::vec3(
                        -4.9f + static_cast<float>(gx) * 1.4f,
                        -3.6f + static_cast<float>(gy) * 2.4f,
                        -8.5f);
                    p.Radius = 5.5f;
                    p.Intensity = localIntensity;
                    p.Color = glm::vec3(
                        0.4f + 0.6f * static_cast<float>(gx) / 7.0f,
                        0.3f + 0.7f * static_cast<float>(gy) / 3.0f,
                        0.9f - 0.5f * static_cast<float>(gx) / 7.0f);
                    w.PointLights.push_back(p);
                }

                // Spot indices 0..15 far away, spots 16..23 nearby -> total 48 + 24 = 72 lights (>= 64).
                for (uint32_t i = 0u; i < 16u; ++i) {
                    RenderSpotLight farS{};
                    farS.Position = glm::vec3(-500.0f - static_cast<float>(i) * 5.0f, 0.0f, 0.0f);
                    farS.Direction = glm::vec3(0.0f, 0.0f, -1.0f);
                    farS.Range = 2.0f;
                    farS.Intensity = localIntensity;
                    w.SpotLights.push_back(farS);
                }
                for (uint32_t i = 0u; i < 8u; ++i) {
                    const uint32_t gx = i % 4u;
                    const uint32_t gy = i / 4u;
                    RenderSpotLight s{};
                    s.Position = glm::vec3(
                        -3.6f + static_cast<float>(gx) * 2.4f,
                        -2.0f + static_cast<float>(gy) * 4.0f,
                        -6.5f);
                    s.Direction = glm::vec3(0.0f, 0.0f, -1.0f);
                    s.Range = 10.0f;
                    s.InnerAngle = 25.0f;
                    s.OuterAngle = 48.0f;
                    s.Intensity = localIntensity * 1.5f;
                    s.Color = glm::vec3(0.25f, 0.85f, 1.0f);
                    w.SpotLights.push_back(s);
                }

                // CPU billboard curtain covering viewport at z = -10
                VFXEmitterHeader hdr{};
                hdr.LocalToWorld = glm::mat4(1.0f);
                hdr.FadeParams = glm::vec4(0.0f, 0.0f, 100.0f, 200.0f);
                hdr.LightingAndStretch = glm::vec4(0.4f, 0.25f, 1.0f, 0.0f);
                w.VFX.EmitterHeaders.push_back(hdr);

                const uint32_t packedWhiteRG = glm::packHalf2x16(glm::vec2(1.0f, 1.0f));
                const uint32_t packedWhiteBA = glm::packHalf2x16(glm::vec2(1.0f, 1.0f));
                uint32_t uid = 0u;
                for (int gy = 0; gy < 4; ++gy) {
                    for (int gx = 0; gx < 4; ++gx) {
                        VFXRenderParticle p{};
                        p.Position = glm::vec3(
                            -3.75f + static_cast<float>(gx) * 2.5f,
                            -3.75f + static_cast<float>(gy) * 2.5f,
                            -10.0f);
                        p.ScaleX = 3.2f;
                        p.ScaleY = 3.2f;
                        p.ScaleZ = 3.2f;
                        VFXPackQuatFrom2DRotation(0.0f, p.QuatSnorm16_XY, p.QuatSnorm16_ZW);
                        p.ParticleUID = uid++;
                        p.ColorRG_Half = packedWhiteRG;
                        p.ColorBA_Half = packedWhiteBA;
                        w.VFX.Particles.push_back(p);
                    }
                }

                RenderVFXEmitterBatch batch{};
                batch.IsGpuIndirect = false;
                batch.ParticleOffset = 0u;
                batch.ParticleCount = uid;
                batch.HeaderIndex = 0u;
                batch.GeometryMode = VFXGeometryMode::Billboard;
                batch.BlendMode = VFXBlendMode::AlphaBlend;
                batch.ShadingModel = model;
                batch.LightingEnabled = true;
                batch.NearFadeEnabled = false;
                batch.FarFadeEnabled = false;
                batch.SoftnessDistance = 0.0f;
                batch.WrapLighting = 0.4f;
                batch.ScatteringFactor = 0.25f;
                batch.BoundsMin = glm::vec3(-12.0f, -12.0f, -12.0f);
                batch.BoundsMax = glm::vec3(12.0f, 12.0f, -8.0f);
                batch.HasValidBounds = true;
                batch.Material.BaseColor = glm::vec4(1.0f);
                batch.Material.BlendMode = VFXBlendMode::AlphaBlend;
                batch.Material.ShadingModel = model;
                batch.Material.LightingEnabled = true;
                batch.Material.Roughness = 0.45f;
                batch.Material.Metallic = 0.0f;
                batch.Material.AO = 1.0f;
                w.VFX.Batches.push_back(batch);

                return w;
            };

            auto renderColor = [&](const RenderWorld& world,
                                   bool clustered,
                                   std::optional<uint32_t> maxPerCluster,
                                   std::optional<uint32_t> maxTotal,
                                   std::vector<uint32_t>& outPixels) -> bool {
                renderer.SetClusterLimitsOverrideForTest(maxPerCluster, maxTotal);
                SceneRenderSettings s = baseSettings;
                s.EnableClusteredLighting = clustered;
                renderer.RenderWorldView(world, camLit, &col, &dep, s, nullptr, viewTargets, true);
                if (!device.WaitIdle() || !renderer.WasLastRenderSuccessful()) {
                    return false;
                }
                const auto lease = device.GetResources().AcquireNative(col.GetNative());
                const auto state = lease
                    ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
                    : std::nullopt;
                const RHI::RHIResourceLayout curLayout = state.has_value()
                    ? FromNRILayout(state->layout)
                    : RHI::RHIResourceLayout::ShaderResource;
                return ReadbackRGBA8Pixels(device, col, curLayout, outPixels);
            };

            struct ModelCase {
                VFXShadingModel Model;
                const char* Name;
                float Intensity;
            };
            const ModelCase cases[] = {
                { VFXShadingModel::StandardPBR, "StandardPBR", 0.03f },
                { VFXShadingModel::VolumetricWrap, "VolumetricWrap", 0.002f }
            };

            for (const auto& mc : cases) {
                const RenderWorld world72 = build72LightWorld(mc.Model, mc.Intensity);
                std::vector<uint32_t> legacyPixels, clusteredPixels, overflowRefPixels;

                ok &= Check(renderColor(world72, false, std::nullopt, std::nullopt, legacyPixels),
                            std::string(tag) + " " + mc.Name + ": legacy render failed");
                ok &= Check(renderColor(world72, true, 128u, std::nullopt, clusteredPixels),
                            std::string(tag) + " " + mc.Name + ": clustered render failed");
                ok &= Check(renderColor(world72, true, 1u, 1u, overflowRefPixels),
                            std::string(tag) + " " + mc.Name + ": overflow-fallback reference render failed");

                uint32_t legacyLit = 0u, clusteredLit = 0u, refLit = 0u;
                double legacyLuma = 0.0, clusteredLuma = 0.0, refLuma = 0.0;
                ComputeImageStats(legacyPixels, legacyLit, legacyLuma);
                ComputeImageStats(clusteredPixels, clusteredLit, clusteredLuma);
                ComputeImageStats(overflowRefPixels, refLit, refLuma);

                const double psnr = ComputeImagePSNR(overflowRefPixels, clusteredPixels);
                ok &= Check(legacyLit == 0u,
                            std::string(tag) + " " + mc.Name + ": legacy b2 should have 0 lit pixels from lights 16..71, got " +
                            std::to_string(legacyLit));
                ok &= Check(clusteredLit > 2000u && clusteredLuma > 0.02,
                            std::string(tag) + " " + mc.Name + ": clustered 72-light VFX must illuminate particles cleanly");
                ok &= Check(psnr >= 40.0,
                            std::string(tag) + " " + mc.Name + ": clustered vs overflow-fallback PSNR must be >= 40 dB, got " +
                            std::to_string(psnr));

                std::cout << "[Metric] " << tag << " " << mc.Name
                          << " 72-lights: legacyLit=" << legacyLit
                          << " clusteredLit=" << clusteredLit
                          << " meanLuma=" << clusteredLuma
                          << " PSNR=" << psnr << " dB\n";
            }

            renderer.SetClusterLimitsOverrideForTest(std::nullopt, std::nullopt);
        }

        return ok;
    }

} // namespace

int main() {
    bool ok = true;
    ok &= RunBackendTests(Kite::RHI::RHIType::Direct3D12);
    ok &= RunBackendTests(Kite::RHI::RHIType::Vulkan);
    std::cout << "[KiteM29ERadixSortAndClusteredVFXTests] " << (ok ? "PASSED" : "FAILED") << "\n";
    return ok ? 0 : 1;
}
