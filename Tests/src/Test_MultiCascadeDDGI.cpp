#include <Kite/DDGIShaderConstants.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/GIService.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderQualityPreset.hpp>
#include <Kite/RenderWorld.hpp>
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
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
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

    uint64_t QueryDDGICascadeAtlasBytes() {
        const auto snapshot = MemoryTelemetryRegistry::Get().GetSnapshot();
        for (const auto& domain : snapshot.Domains) {
            if (domain.Name == "DDGICascadeAtlas") {
                return domain.CurrentBytes;
            }
        }
        return 0ull;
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

    bool ReadbackRGBA8Texture(RHI::RHIDevice& device,
                              RHI::RHITexture& tex,
                              std::vector<uint32_t>& outPixels) {
        if (!tex.IsValid()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t rowAlign = std::max(
            1u,
            device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 4u) + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = bufSize;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M37W1ReadbackRGBA8";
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
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        srcBytes + static_cast<size_t>(y) * rowPitch,
                        static_cast<size_t>(w) * 4u);
        }
        rb.Unmap();
        return true;
    }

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
        rbDesc.DebugName = "M37W1ReadbackRGBA16F";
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

    struct RGBStats {
        double MeanR = 0.0;
        double MeanG = 0.0;
        double MeanB = 0.0;
        double MeanLuma = 0.0;
    };

    RGBStats ComputeRegionStats(const std::vector<uint32_t>& pixels,
                                uint32_t w,
                                uint32_t x0, uint32_t y0,
                                uint32_t x1, uint32_t y1) {
        RGBStats stats{};
        uint64_t count = 0u;
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x < x1; ++x) {
                const uint32_t rgba = pixels[static_cast<size_t>(y) * w + x];
                const double r = static_cast<double>(rgba & 0xFFu);
                const double g = static_cast<double>((rgba >> 8u) & 0xFFu);
                const double b = static_cast<double>((rgba >> 16u) & 0xFFu);
                stats.MeanR += r;
                stats.MeanG += g;
                stats.MeanB += b;
                stats.MeanLuma += 0.2126 * r + 0.7152 * g + 0.0722 * b;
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

    std::shared_ptr<RHI::RHIMesh> CreateTwoLODBoxMesh() {
        auto buildBoxLOD = [](float halfExtent, uint32_t subdiv) {
            RHI::RHIMeshLODLevelInput out{};
            const uint32_t steps = std::max(1u, subdiv);
            struct FaceBasis {
                glm::vec3 n, right, up;
                glm::vec4 tangent;
            };
            const std::array<FaceBasis, 6> faces = {{
                { { 0, 0, 1}, { 1, 0, 0}, {0, 1, 0}, { 1, 0, 0, 1} },
                { { 0, 0,-1}, {-1, 0, 0}, {0, 1, 0}, {-1, 0, 0, 1} },
                { { 0, 1, 0}, { 1, 0, 0}, {0, 0,-1}, { 1, 0, 0, 1} },
                { { 0,-1, 0}, { 1, 0, 0}, {0, 0, 1}, { 1, 0, 0, 1} },
                { { 1, 0, 0}, { 0, 0,-1}, {0, 1, 0}, { 0, 0,-1, 1} },
                { {-1, 0, 0}, { 0, 0, 1}, {0, 1, 0}, { 0, 0, 1, 1} }
            }};
            for (const auto& f : faces) {
                const uint32_t base = static_cast<uint32_t>(out.Vertices.size());
                for (uint32_t iy = 0u; iy <= steps; ++iy) {
                    const float v = static_cast<float>(iy) / static_cast<float>(steps);
                    for (uint32_t ix = 0u; ix <= steps; ++ix) {
                        const float u = static_cast<float>(ix) / static_cast<float>(steps);
                        RHI::RHIVertex3D vert{};
                        vert.Position = (f.n + f.right * (u * 2.0f - 1.0f) + f.up * (v * 2.0f - 1.0f)) * halfExtent;
                        vert.Normal = f.n;
                        vert.Tangent = f.tangent;
                        vert.TexCoord = { u, v };
                        vert.Color = glm::vec4(1.0f);
                        out.Vertices.push_back(vert);
                    }
                }
                for (uint32_t iy = 0u; iy < steps; ++iy) {
                    for (uint32_t ix = 0u; ix < steps; ++ix) {
                        const uint32_t r0 = base + iy * (steps + 1u) + ix;
                        const uint32_t r1 = base + (iy + 1u) * (steps + 1u) + ix;
                        out.Indices.push_back(r0);
                        out.Indices.push_back(r0 + 1u);
                        out.Indices.push_back(r1 + 1u);
                        out.Indices.push_back(r1 + 1u);
                        out.Indices.push_back(r1);
                        out.Indices.push_back(r0);
                    }
                }
            }
            return out;
        };

        auto lod0 = buildBoxLOD(1.0f, 3u);
        lod0.RelativeError = 0.0f;
        lod0.ObjectSpaceError = 0.0f;

        auto lod1 = buildBoxLOD(1.0f, 1u);
        lod1.RelativeError = 0.05f;
        lod1.ObjectSpaceError = 0.10f;

        auto mesh = std::make_shared<RHI::RHIMesh>();
        if (!mesh->InitWithLODs({ std::move(lod0), std::move(lod1) }, "M37DDGITwoLODBox")) {
            return nullptr;
        }
        return mesh;
    }

    bool RunCPUContractTests() {
        bool ok = true;

        static_assert(sizeof(DDGIContract::DDGIShaderConstants) == 512,
                      "DDGIShaderConstants must remain 512 bytes aligned");

        // 1. Toroidal wraparound determinism across [-2000m, +2000m]
        {
            const glm::ivec3 dims{ 8, 4, 8 };
            ok &= Check(DDGIContract::PositiveMod(-1, 8) == 7, "PositiveMod(-1, 8) == 7");
            ok &= Check(DDGIContract::PositiveMod(-9, 8) == 7, "PositiveMod(-9, 8) == 7");
            ok &= Check(DDGIContract::PositiveMod(17, 8) == 1, "PositiveMod(17, 8) == 1");

            RenderDDGIProbeGrid grid{};
            grid.Enabled = true;
            grid.GridDimensions = dims;
            grid.GridSpacing = { 2.0f, 2.0f, 2.0f };
            grid.GridOrigin = { 0.0f, 0.0f, 0.0f };
            grid.CascadeCount = 3;
            grid.CascadeSpacingScale = 3.0f;
            grid.FollowCamera = true;
            grid.MaxProbesPerFrame = 24;

            for (float coord : { -2000.0f, -513.5f, 0.0f, 513.5f, 2000.0f }) {
                const glm::vec3 camPos{ coord, 4.0f, -coord * 0.5f };
                const auto seedStep = DDGIContract::EvaluateCascadeScrollStep(grid, 3u, camPos, {});
                ok &= Check(seedStep.AnyInvalidation && seedStep.FullReset[0] && seedStep.FullReset[1] && seedStep.FullReset[2],
                            "Initial EvaluateCascadeScrollStep must set FullReset on all 3 cascades");
                for (uint32_t c = 0u; c < 3u; ++c) {
                    ok &= Check(seedStep.ScrollOffset[c].x >= 0 && seedStep.ScrollOffset[c].x < dims.x &&
                                seedStep.ScrollOffset[c].y >= 0 && seedStep.ScrollOffset[c].y < dims.y &&
                                seedStep.ScrollOffset[c].z >= 0 && seedStep.ScrollOffset[c].z < dims.z,
                                "Toroidal ScrollOffset must remain in [0, dims-1]");
                }

                DDGIHistoryFrame hist{};
                hist.Valid = true;
                hist.CascadeCount = 3u;
                hist.ProbesPerCascade = 256u;
                for (uint32_t c = 0u; c < 3u; ++c) {
                    hist.Cascades[c].Initialized = true;
                    hist.Cascades[c].OriginCell = seedStep.OriginCell[c];
                    hist.Cascades[c].ScrollOffset = seedStep.ScrollOffset[c];
                }

                // Zero motion -> no invalidation
                const auto idleStep = DDGIContract::EvaluateCascadeScrollStep(grid, 3u, camPos, hist);
                ok &= Check(!idleStep.AnyInvalidation && !idleStep.FullReset[0] && !idleStep.FullReset[1] && !idleStep.FullReset[2],
                            "Zero camera motion must produce AnyInvalidation == false");

                // 1-cell shift (+2.0m along +X shifts Cascade 0 by +1 cell, no FullReset)
                const auto shiftStep = DDGIContract::EvaluateCascadeScrollStep(
                    grid, 3u, camPos + glm::vec3(2.0f, 0.0f, 0.0f), hist);
                ok &= Check(shiftStep.AnyInvalidation && !shiftStep.FullReset[0] &&
                            shiftStep.DeltaCell[0] == glm::ivec3(1, 0, 0),
                            "1-cell shift (+2m on 2m grid) must shift Cascade 0 by +1 cell without FullReset");
                ok &= Check(shiftStep.ScrollOffset[0] == DDGIContract::PositiveMod3(hist.Cascades[0].ScrollOffset + glm::ivec3(1, 0, 0), dims),
                            "Toroidal ScrollOffset must wrap deterministically modulo GridDimensions");

                // 1000m teleport -> FullReset on all cascades (exceeds 8 * 18m = 144m span)
                const auto teleportStep = DDGIContract::EvaluateCascadeScrollStep(
                    grid, 3u, camPos + glm::vec3(1000.0f, 0.0f, 0.0f), hist);
                ok &= Check(teleportStep.AnyInvalidation &&
                            teleportStep.FullReset[0] && teleportStep.FullReset[1] && teleportStep.FullReset[2],
                            "1000m teleport must flag FullReset on all 3 cascades");
            }
        }

        // 2. Bounded cascade clamping & RTDDGI fallback & Quality-tier caps
        {
            RenderDDGIProbeGrid hugeGrid{};
            hugeGrid.Enabled = true;
            hugeGrid.GridDimensions = { 24, 16, 24 }; // 9216 probes/cascade -> 3 cascades > 64 MiB & > 16384 probes
            hugeGrid.GridSpacing = { 2.0f, 2.0f, 2.0f };
            hugeGrid.CascadeCount = 3;
            hugeGrid.MaxProbesPerFrame = 24;
            std::string clampReason;
            const uint32_t eff = DDGIContract::ResolveEffectiveCascadeCount(hugeGrid, &clampReason);
            const auto clampedBudget = DDGIContract::EstimateMemoryBudget(hugeGrid.GridDimensions, 24u, false, eff);
            ok &= Check(eff < 3u && eff >= 1u && !clampReason.empty(),
                        "ResolveEffectiveCascadeCount must clamp oversized grid within 64 MiB budget");
            ok &= Check(clampedBudget.Extent.Valid && clampedBudget.TotalLogicalBytes <= DDGIContract::MaxAtlasBudgetBytes,
                        "Clamped multi-cascade DDGI budget must remain <= 64 MiB");

            RenderWorld rtWorld{};
            RenderDDGIProbeGrid rtGrid{};
            rtGrid.Enabled = true;
            rtGrid.GridDimensions = { 6, 3, 6 };
            rtGrid.CascadeCount = 3;
            rtGrid.MaxProbesPerFrame = 32;
            rtGrid.BackendMode = DDGIBackendMode::RTDDGI;
            rtWorld.DDGIProbeGrid = rtGrid;

            SceneRenderSettings sUltra{};
            ApplyRenderQualityPreset(sUltra, RenderQualityPreset::Ultra, true);
            GIService giService;
            const GIFrame giRT = giService.Prepare(rtWorld, sUltra, true, 1ull);
            ok &= Check(rtWorld.DDGIProbeGrid->BackendMode == DDGIBackendMode::RTDDGI,
                        "GIService::Prepare must not mutate authored RTDDGI backend mode");
            ok &= Check(giRT.RequestedBackend == DDGIBackendMode::RTDDGI &&
                        giRT.EffectiveBackend == DDGIBackendMode::RasterCapture &&
                        giRT.UpdateScheduled && giRT.CascadeCount == 3u && giRT.MaxProbesPerFrame == 24u,
                        "RTDDGI request must cleanly fall back to RasterCapture under Ultra (3 cascades, 24 probes)");

            // Verify quality-tier caps agree between GIService and ResolveViewTargetOptions
            for (const auto& tc : {
                     std::pair{ RenderQualityPreset::Low, 0u },
                     std::pair{ RenderQualityPreset::Medium, 1u },
                     std::pair{ RenderQualityPreset::High, 2u },
                     std::pair{ RenderQualityPreset::Ultra, 3u } }) {
                SceneRenderSettings tierSettings{};
                ApplyRenderQualityPreset(tierSettings, tc.first, true);
                if (tc.first != RenderQualityPreset::Low) {
                    tierSettings.EnableDDGI = true; // Simulate forced DDGI opt-in under Medium/High/Ultra
                }
                const GIFrame tierGI = giService.Prepare(rtWorld, tierSettings, true, 1ull);
                bool viewEnable = false;
                std::array<uint32_t, 3> viewDims{};
                uint32_t viewCascades = 0u;
                DDGIContract::ResolveViewTargetOptions(
                    tierSettings, false, &rtGrid, viewEnable, viewDims, &viewCascades);
                if (tc.second == 0u) {
                    ok &= Check(!tierGI.UpdateScheduled && !viewEnable,
                                "Low tier must disable DDGI in both GIService and ResolveViewTargetOptions");
                } else {
                    ok &= Check(tierGI.UpdateScheduled && viewEnable &&
                                tierGI.CascadeCount == tc.second && viewCascades == tc.second,
                                "Quality tier cascade cap must agree between GIService and ResolveViewTargetOptions");
                }
            }
        }

        // 3. Default-off ViewportDebugDrawSettings & DDGI wireframe extraction
        {
            ViewportDebugDrawSettings defaultDbg{};
            ok &= Check(!defaultDbg.IsNavChannelEnabled("DDGICascades") &&
                        !defaultDbg.IsNavChannelEnabled("DDGIProbeStates"),
                        "DDGICascades and DDGIProbeStates must default to false");

            Scene scene;
            auto ent = scene.CreateEntity("DDGIDebugGrid");
            auto& comp = ent.AddComponent<DDGIProbeGridComponent>();
            comp.Enabled = true;
            comp.CascadeCount = 3;
            comp.GridDimensions = { 4, 2, 4 };

            SceneExtractionOptions offOpts{};
            offOpts.DebugDraw.Enabled = true;
            const RenderWorld offWorld = ExtractRenderWorld(scene, offOpts);
            ok &= Check(offWorld.DebugLines.empty(),
                        "Default-off DDGI debug channels must emit 0 lines");

            SceneExtractionOptions onOpts{};
            onOpts.DebugDraw.Enabled = true;
            onOpts.DebugDraw.SetChannelEnabled("DDGICascades", true);
            onOpts.DebugDraw.SetChannelEnabled("DDGIProbeStates", true);
            const RenderWorld onWorld = ExtractRenderWorld(scene, onOpts);
            ok &= Check(onWorld.DebugLines.size() > 36u,
                        "Enabled DDGICascades + DDGIProbeStates channels must emit wireframe debug lines");
        }

        if (ok) {
            std::cout << "[PASS] CPU Contracts: 512B constant buffer, toroidal wrap/teleport, 64 MiB cap, tier parity, RTDDGI fallback, and debug channels passed.\n";
        }
        return ok;
    }

    SceneRenderSettings MakeDDGIBaseSettings() {
        SceneRenderSettings s{};
        s.ClearColor = { 0.0f, 0.0f, 0.0f, 1.0f };
        s.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        s.EnableBindlessMaterials = true;
        s.EnableShadows = false;
        s.EnableSkybox = true;
        s.EnablePhysicalAtmosphere = false;
        s.EnableDynamicSkyIBL = false;
        s.EnableVolumetricClouds = false;
        s.EnableVolumetricFog = false;
        s.EnableGTAO = false;
        s.EnableContactShadows = false;
        s.EnableSSR = false;
        s.EnablePlanarReflections = false;
        s.EnableBloom = false;
        s.EnableTAA = false;
        s.EnableFXAA = false;
        s.EnableAutoExposure = false;
        s.EnableToneMapping = true;
        s.ToneMappingMode = 0;
        s.Exposure = 1.0f;
        s.EnableDDGI = true;
        s.DDGIMultiplier = 1.0f;
        s.DDGIMaxCascades = 3u;
        s.DDGIMaxProbesPerFrame = 32u;
        return s;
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
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping M37 Wave 1 GPU check.\n";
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
        RHI::RHITexture col8, colHDR, dep;
        auto col8Desc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M37W1Col8");
        col8Desc.Usage = col8Desc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        auto colHDRDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA16_FLOAT, "M37W1ColHDR");
        colHDRDesc.Usage = colHDRDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!Check(col8.Init(col8Desc) &&
                   colHDR.Init(colHDRDesc) &&
                   dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M37W1Dep")),
                   std::string(tag) + ": failed creating 128x128 render targets")) {
            return false;
        }

        auto cubeMesh = RHI::RHIMesh::CreateCube(2.0f);
        auto planeMesh = RHI::RHIMesh::CreatePlane(6000.0f, 6000.0f, 1u, 1u);
        auto lodBoxMesh = CreateTwoLODBoxMesh();
        if (!Check(cubeMesh && cubeMesh->IsValid() && planeMesh && planeMesh->IsValid() && lodBoxMesh && lodBoxMesh->IsValid(),
                   std::string(tag) + ": failed creating primitive/LOD test meshes")) {
            return false;
        }
        auto cubeView = cubeMesh->CaptureView();
        auto planeView = planeMesh->CaptureView();
        auto lodBoxView = lodBoxMesh->CaptureView();

        auto makeSolidMat = [](const char* name, const glm::vec4& color, float rough = 0.85f) {
            RHI::RHIMaterialDesc md{};
            md.Name = name;
            md.ShadingModel = RHI::RHIShadingModel::SolidColor;
            md.BaseColor = color;
            md.Roughness = rough;
            md.Metallic = 0.0f;
            return std::make_shared<RHI::RHIMaterial>(md);
        };
        auto greyMat = makeSolidMat("M37W1NeutralGrey", { 0.72f, 0.72f, 0.72f, 1.0f });
        auto warmMat = makeSolidMat("M37W1WarmOrange", { 0.92f, 0.42f, 0.16f, 1.0f });
        auto emissiveMat = makeSolidMat("M37W1EmissiveLight", { 1.0f, 0.92f, 0.75f, 1.0f });

        auto addMesh = [](RenderWorld& world,
                          uint32_t id,
                          const std::shared_ptr<RHI::RHIMesh>& mesh,
                          const std::shared_ptr<const RHI::RHIMeshView>& view,
                          const std::shared_ptr<RHI::RHIMaterial>& mat,
                          uint64_t matUUID,
                          const glm::mat4& xform,
                          float emission = 0.0f) {
            RenderMeshInstance inst{};
            inst.EntityID = id;
            inst.StableUUID = static_cast<uint64_t>(id);
            inst.WorldTransform = xform;
            inst.PrevWorldTransform = xform;
            inst.CastsShadows = false;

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
        };

        // B1. 3-Cascade Toroidal Open-World Motion (>500m), 1000m Teleport, Coarse LOD & DDGICascadeAtlas Telemetry
        {
            SceneRenderSettings ddgiSettings = MakeDDGIBaseSettings();

            RenderWorld openWorld{};
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.3f, 0.9f, 0.3f));
            sun.Color = { 1.0f, 0.96f, 0.90f };
            sun.Intensity = 2.0f;
            sun.AmbientIntensity = 0.20f;
            sun.CastsShadows = false;
            openWorld.DirectionalLight = sun;

            openWorld.Skybox.Authored = true;
            openWorld.Skybox.Enabled = true;
            openWorld.Skybox.EnvironmentLighting = true;
            openWorld.Skybox.Type = 0; // Procedural

            addMesh(openWorld, 1u, planeMesh, planeView, greyMat, 4001ull, glm::mat4(1.0f));
            addMesh(openWorld, 2u, lodBoxMesh, lodBoxView, warmMat, 4002ull,
                    glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(560.0f, 1.5f, -8.0f)), glm::vec3(2.0f, 1.5f, 2.0f)));
            addMesh(openWorld, 3u, lodBoxMesh, lodBoxView, warmMat, 4002ull,
                    glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(1560.0f, 1.5f, -8.0f)), glm::vec3(2.0f, 1.5f, 2.0f)));

            RenderDDGIProbeGrid grid{};
            grid.Enabled = true;
            grid.GridDimensions = { 6, 3, 6 };
            grid.GridSpacing = { 2.0f, 2.0f, 2.0f };
            grid.GridOrigin = { 0.0f, 1.0f, 0.0f };
            grid.CascadeCount = 3;
            grid.CascadeSpacingScale = 3.0f;
            grid.FollowCamera = true;
            grid.CascadeBlendFraction = 0.15f;
            grid.EnableProbeRelocation = true;
            grid.EnableProbeClassification = true;
            grid.UseCoarseLODCapture = true;
            grid.MaxProbesPerFrame = 24;
            grid.UpdateFraction = 1.0f;
            openWorld.DDGIProbeGrid = grid;

            const std::array<std::pair<float, bool>, 8> motionSteps = {{
                { 0.0f, true },
                { 10.0f, false },
                { 35.0f, false },
                { 110.0f, false },
                { 290.0f, false },
                { 560.0f, false },   // >500m continuous open-world traversal
                { 1560.0f, false },  // +1000m silent teleport (scrollStep FullReset)
                { 2600.0f, true }    // Explicit CameraCut teleport
            }};

            for (size_t stepIdx = 0u; stepIdx < motionSteps.size(); ++stepIdx) {
                const float camX = motionSteps[stepIdx].first;
                const bool cut = motionSteps[stepIdx].second;

                PerspectiveCamera cam;
                cam.SetPerspective(60.0f, 1.0f, 0.1f, 5000.0f);
                cam.SetViewMatrix(
                    glm::lookAt(glm::vec3(camX, 2.5f, 0.0f), glm::vec3(camX, 2.0f, -10.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                    glm::vec3(camX, 2.5f, 0.0f));

                renderer.RenderWorldView(openWorld, cam, &col8, &dep, ddgiSettings, nullptr, {}, cut);
                device.WaitIdle();
                ok &= Check(renderer.WasLastRenderSuccessful(),
                            std::string(tag) + " [OpenWorld step " + std::to_string(stepIdx) + "]: RenderWorldView failed");

                const auto& gi = renderer.GetGIFrame();
                const auto& diag = renderer.GetDiagnostics().GetFrame().DDGITelemetry;
                ok &= Check(gi.SamplingEnabled && gi.CascadeCount == 3u &&
                            gi.EffectiveBackend == DDGIBackendMode::RasterCapture,
                            std::string(tag) + " [OpenWorld step " + std::to_string(stepIdx) + "]: 3-cascade GIFrame invalid");
                ok &= Check(diag.Active && diag.CascadeCount == 3u && diag.CoarseLODCaptureEnabled,
                            std::string(tag) + " [OpenWorld step " + std::to_string(stepIdx) + "]: DDGITelemetry mismatch");

                const uint64_t atlasBytes = QueryDDGICascadeAtlasBytes();
                ok &= Check(atlasBytes > 0ull && atlasBytes <= DDGIContract::MaxAtlasBudgetBytes,
                            std::string(tag) + " [OpenWorld step " + std::to_string(stepIdx) +
                            "]: DDGICascadeAtlas gauge out of range (" + std::to_string(atlasBytes) + ")");

                if (camX == 560.0f) {
                    SceneRenderSettings hdrSettings = ddgiSettings;
                    hdrSettings.EnableToneMapping = false;
                    renderer.RenderWorldView(openWorld, cam, &colHDR, &dep, hdrSettings, nullptr, {}, false);
                    device.WaitIdle();
                    std::vector<glm::vec4> hdrPx;
                    ok &= Check(renderer.WasLastRenderSuccessful() && ReadbackRGBA16FTexture(device, colHDR, hdrPx),
                                std::string(tag) + " [OpenWorld 560m HDR]: render/readback failed");
                    ok &= VerifyHDRFiniteNonNegative(hdrPx, std::string(tag) + " [OpenWorld 560m HDR]");
                }
            }

            // RTDDGI request on live GPU falls back cleanly to RasterCapture
            openWorld.DDGIProbeGrid->BackendMode = DDGIBackendMode::RTDDGI;
            PerspectiveCamera rtCam;
            rtCam.SetPerspective(60.0f, 1.0f, 0.1f, 5000.0f);
            rtCam.SetViewMatrix(
                glm::lookAt(glm::vec3(560.0f, 2.5f, 0.0f), glm::vec3(560.0f, 2.0f, -10.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(560.0f, 2.5f, 0.0f));
            renderer.RenderWorldView(openWorld, rtCam, &col8, &dep, ddgiSettings, nullptr, {}, false);
            device.WaitIdle();
            ok &= Check(renderer.WasLastRenderSuccessful() &&
                        renderer.GetGIFrame().RequestedBackend == DDGIBackendMode::RTDDGI &&
                        renderer.GetGIFrame().EffectiveBackend == DDGIBackendMode::RasterCapture &&
                        renderer.GetDiagnostics().GetFrame().DDGITelemetry.RTRequestedFallbackActive,
                        std::string(tag) + " [RTDDGI live fallback]: expected RasterCapture fallback telemetry");

            // Disabling DDGI clears DDGICascadeAtlas gauge back to 0
            SceneRenderSettings offSettings = ddgiSettings;
            offSettings.EnableDDGI = false;
            renderer.RenderWorldView(openWorld, rtCam, &col8, &dep, offSettings, nullptr, {}, true);
            device.WaitIdle();
            ok &= Check(QueryDDGICascadeAtlasBytes() == 0ull,
                        std::string(tag) + " [DDGI disable]: DDGICascadeAtlas gauge must reset to 0");
        }

        // B2. Two-Room Opaque-Wall Probe Relocation, Classification & Anti-Leak Verification
        {
            SceneRenderSettings roomSettings = MakeDDGIBaseSettings();
            roomSettings.EnableSkybox = false;

            RenderWorld roomWorld{};
            roomWorld.DirectionalLight = std::nullopt;
            roomWorld.Skybox.Authored = false;
            roomWorld.Skybox.Enabled = false;
            roomWorld.Skybox.EnvironmentLighting = false;

            auto makeTransform = [](const glm::vec3& pos, const glm::vec3& scale) {
                return glm::scale(glm::translate(glm::mat4(1.0f), pos), scale);
            };
            // Sealed outer box (floor, ceiling, west/east/north/south walls) + thick solid divider at x in [-0.6, +0.6]
            addMesh(roomWorld, 100u, cubeMesh, cubeView, greyMat, 5001ull, makeTransform({ 0.0f, -0.5f, 0.0f }, { 8.0f, 0.5f, 8.0f }));
            addMesh(roomWorld, 101u, cubeMesh, cubeView, greyMat, 5001ull, makeTransform({ 0.0f, 5.5f, 0.0f }, { 8.0f, 0.5f, 8.0f }));
            addMesh(roomWorld, 102u, cubeMesh, cubeView, greyMat, 5001ull, makeTransform({ 0.0f, 2.5f, 0.0f }, { 0.6f, 3.0f, 7.0f }));
            addMesh(roomWorld, 103u, cubeMesh, cubeView, greyMat, 5001ull, makeTransform({ -6.5f, 2.5f, 0.0f }, { 0.5f, 3.0f, 7.0f }));
            addMesh(roomWorld, 104u, cubeMesh, cubeView, greyMat, 5001ull, makeTransform({ 6.5f, 2.5f, 0.0f }, { 0.5f, 3.0f, 7.0f }));
            addMesh(roomWorld, 105u, cubeMesh, cubeView, greyMat, 5001ull, makeTransform({ 0.0f, 2.5f, -6.5f }, { 7.0f, 3.0f, 0.5f }));
            addMesh(roomWorld, 106u, cubeMesh, cubeView, greyMat, 5001ull, makeTransform({ 0.0f, 2.5f, 6.5f }, { 7.0f, 3.0f, 0.5f }));
            // Emissive panel inside +X lit room
            addMesh(roomWorld, 107u, cubeMesh, cubeView, emissiveMat, 5002ull, makeTransform({ 4.0f, 2.5f, -5.6f }, { 1.2f, 1.2f, 0.2f }), 12.0f);

            // Bright point light strictly inside +X room (Radius 4.2m from x=+4.2 stops at x=0.0, before dark room x<=-0.6)
            RenderPointLight pt{};
            pt.EntityID = 200u;
            pt.Position = { 4.2f, 2.5f, -3.0f };
            pt.Color = { 1.0f, 0.94f, 0.82f };
            pt.Intensity = 42.0f;
            pt.Radius = 4.2f;
            pt.Falloff = 1.0f;
            roomWorld.PointLights.push_back(pt);

            // Fixed 1-cascade DDGI grid where column ix = 2 sits at x = 0.0 directly inside the divider wall [-0.6, +0.6]
            RenderDDGIProbeGrid roomGrid{};
            roomGrid.Enabled = true;
            roomGrid.FollowCamera = false;
            roomGrid.GridOrigin = { -3.0f, 0.75f, -3.0f };
            roomGrid.GridDimensions = { 5, 3, 4 };
            roomGrid.GridSpacing = { 1.5f, 1.5f, 2.0f };
            roomGrid.CascadeCount = 1;
            roomGrid.EnableProbeRelocation = true;
            roomGrid.EnableProbeClassification = true;
            roomGrid.UseCoarseLODCapture = false;
            roomGrid.MaxProbesPerFrame = 32;
            roomGrid.UpdateFraction = 1.0f;
            roomGrid.EnergyMultiplier = 1.5f;
            roomWorld.DDGIProbeGrid = roomGrid;

            PerspectiveCamera litCam;
            litCam.SetPerspective(60.0f, 1.0f, 0.1f, 100.0f);
            litCam.SetViewMatrix(
                glm::lookAt(glm::vec3(3.3f, 2.5f, 1.5f), glm::vec3(3.3f, 2.5f, -5.8f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(3.3f, 2.5f, 1.5f));

            for (uint32_t f = 0u; f < 8u; ++f) {
                renderer.RenderWorldView(roomWorld, litCam, &col8, &dep, roomSettings, nullptr, {}, f == 0u);
                device.WaitIdle();
                ok &= Check(renderer.WasLastRenderSuccessful(),
                            std::string(tag) + " [TwoRoom warmup " + std::to_string(f) + "]: render failed");
            }

            const auto& roomGI = renderer.GetGIFrame();
            const auto& roomDiag = renderer.GetDiagnostics().GetFrame().DDGITelemetry;
            ok &= Check(roomGI.RelocatedProbeCount > 0u || roomGI.InactiveProbeCount > 0u,
                        std::string(tag) + " [TwoRoom]: expected RelocatedProbeCount or InactiveProbeCount > 0 for wall-embedded probes");
            ok &= Check(roomDiag.RelocatedProbeCount == roomGI.RelocatedProbeCount &&
                        roomDiag.InactiveProbeCount == roomGI.InactiveProbeCount,
                        std::string(tag) + " [TwoRoom]: DDGITelemetry counts must match GIFrame");

            std::vector<uint32_t> litPx, darkPx;
            ok &= Check(ReadbackRGBA8Texture(device, col8, litPx), std::string(tag) + " [TwoRoom lit]: readback failed");

            // Render dark room using the SAME roomSettings and cameraCut=false so fixed DDGI atlas persists
            PerspectiveCamera darkCam;
            darkCam.SetPerspective(60.0f, 1.0f, 0.1f, 100.0f);
            darkCam.SetViewMatrix(
                glm::lookAt(glm::vec3(-3.3f, 2.5f, 1.5f), glm::vec3(-3.3f, 2.5f, -5.8f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(-3.3f, 2.5f, 1.5f));
            renderer.RenderWorldView(roomWorld, darkCam, &col8, &dep, roomSettings, nullptr, {}, false);
            device.WaitIdle();
            ok &= Check(renderer.WasLastRenderSuccessful() && ReadbackRGBA8Texture(device, col8, darkPx),
                        std::string(tag) + " [TwoRoom dark]: render/readback failed");

            if (litPx.size() == static_cast<size_t>(kW) * kH && darkPx.size() == static_cast<size_t>(kW) * kH) {
                const auto litStats = ComputeRegionStats(litPx, kW, 16u, 16u, kW - 16u, kH - 16u);
                const auto darkStats = ComputeRegionStats(darkPx, kW, 16u, 16u, kW - 16u, kH - 16u);
                ok &= Check(litStats.MeanLuma > 10.0,
                            std::string(tag) + " [TwoRoom lit]: expected lit room MeanLuma > 10, got " +
                            std::to_string(litStats.MeanLuma));
                ok &= Check(darkStats.MeanLuma < litStats.MeanLuma * 0.25,
                            std::string(tag) + " [TwoRoom anti-leak]: dark room MeanLuma (" +
                            std::to_string(darkStats.MeanLuma) + ") exceeded 25% of lit room MeanLuma (" +
                            std::to_string(litStats.MeanLuma) + ")");
            }

            SceneRenderSettings darkHdrSettings = roomSettings;
            darkHdrSettings.EnableToneMapping = false;
            renderer.RenderWorldView(roomWorld, darkCam, &colHDR, &dep, darkHdrSettings, nullptr, {}, false);
            device.WaitIdle();
            std::vector<glm::vec4> darkHdrPx;
            ok &= Check(renderer.WasLastRenderSuccessful() && ReadbackRGBA16FTexture(device, colHDR, darkHdrPx),
                        std::string(tag) + " [TwoRoom dark HDR]: render/readback failed");
            ok &= VerifyHDRFiniteNonNegative(darkHdrPx, std::string(tag) + " [TwoRoom dark HDR]");
        }

        device.WaitIdle();
        renderer.Shutdown();
        ok &= Check(QueryDDGICascadeAtlasBytes() == 0ull,
                    std::string(tag) + ": DDGICascadeAtlas gauge must be 0 after RHISceneRenderer::Shutdown()");

        const uint64_t valEnd = RHI::GetRHIValidationErrorCount();
        ok &= Check(valEnd == valStart,
                    std::string(tag) + ": validation errors detected (" + std::to_string(valEnd - valStart) + ")");
        if (ok) {
            std::cout << "[PASS] " << tag << ": 3-cascade toroidal DDGI (>500m motion + 1000m teleport + coarse LOD + RTDDGI fallback + DDGICascadeAtlas telemetry + two-room anti-leak) passed with 0 validation errors.\n";
        }
        return ok;
    }

} // namespace

int main() {
    if (!RunCPUContractTests()) {
        std::cerr << "KiteMultiCascadeDDGITests FAILED (CPU contracts)\n";
        return 1;
    }

    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string subErr;
    if (!subsystems.InitAll(&subErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << subErr << "\n";
        return 1;
    }

    bool ok = true;
    ok &= RunBackendSuite(RHI::RHIType::Direct3D12);
    ok &= RunBackendSuite(RHI::RHIType::Vulkan);

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteMultiCascadeDDGITests FAILED\n";
        return 1;
    }
    std::cout << "KiteMultiCascadeDDGITests PASSED\n";
    return 0;
}
