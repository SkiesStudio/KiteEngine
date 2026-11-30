#include <Axle/ClusteredLightData.hpp>
#include <Axle/ClusterLightCuller.hpp>
#include <Axle/MaterialGraph.hpp>
#include <Axle/PerspectiveCamera.hpp>
#include <Axle/RenderContracts.hpp>
#include <Axle/RHISceneRenderer.hpp>
#include <Axle/RenderWorld.hpp>
#include <Axle/RHI/RHIBuffer.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIDiagnostics.hpp>
#include <Axle/RHI/RHIMaterial.hpp>
#include <Axle/RHI/RHIMesh.hpp>
#include <Axle/RHI/RHISkinnedMesh.hpp>
#include <Axle/RHI/RHITexture.hpp>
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
#include <numeric>
#include <random>
#include <string>
#include <vector>

#define CF_CHECK(cond, msg)                                                                    \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";    \
            return false;                                                                      \
        }                                                                                      \
    } while (0)

namespace {
    using namespace Axle;
    using namespace Axle::RHI;

    float HalfToFloat(uint16_t h) {
        const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16u;
        uint32_t exp = (h >> 10u) & 0x1Fu;
        uint32_t mant = h & 0x3FFu;
        uint32_t bits = 0u;
        if (exp == 0u) {
            if (mant == 0u) {
                bits = sign;
            } else {
                exp = 1u;
                while ((mant & 0x400u) == 0u) {
                    mant <<= 1u;
                    --exp;
                }
                mant &= 0x3FFu;
                bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
            }
        } else if (exp == 31u) {
            bits = sign | 0x7F800000u | (mant << 13u);
        } else {
            bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
        }
        float out = 0.0f;
        std::memcpy(&out, &bits, sizeof(float));
        return out;
    }

    template <typename T>
    bool ReadbackBuffer(const RHIBuffer& src, std::vector<T>& out) {
        auto& device = RHIDevice::Get();
        const uint64_t bytes = src.GetSize();
        if (bytes == 0u || (bytes % sizeof(T)) != 0u) return false;
        RHIBufferDesc rbDesc{};
        rbDesc.Size = bytes;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "ClusterTestReadback";
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;
        cmd.CopyBuffer(*rb.GetNative(), 0ull, *src.GetNative(), 0ull, bytes);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
        const void* ptr = rb.Map();
        if (!ptr) return false;
        out.resize(static_cast<size_t>(bytes / sizeof(T)));
        std::memcpy(out.data(), ptr, static_cast<size_t>(bytes));
        rb.Unmap();
        return true;
    }

    std::vector<glm::vec4> ReadbackRGBA16F(RHITexture& tex) {
        auto& device = RHIDevice::Get();
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        if (!w || !h) return {};
        const uint32_t rawRow = w * 8u;
        const uint32_t align = std::max<uint32_t>(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = (rawRow + align - 1u) & ~(align - 1u);
        RHIBufferDesc desc{};
        desc.Size = static_cast<uint64_t>(rowPitch) * h;
        desc.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(desc) || !cmd.Init() || !cmd.Begin()) return {};
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = rowPitch;
        layout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return {};
        std::vector<glm::vec4> pixels(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            const auto* row = reinterpret_cast<const uint16_t*>(mapped + static_cast<size_t>(y) * rowPitch);
            for (uint32_t x = 0u; x < w; ++x) {
                pixels[static_cast<size_t>(y) * w + x] = glm::vec4(
                    HalfToFloat(row[x * 4u + 0u]),
                    HalfToFloat(row[x * 4u + 1u]),
                    HalfToFloat(row[x * 4u + 2u]),
                    HalfToFloat(row[x * 4u + 3u]));
            }
        }
        rb.Unmap();
        return pixels;
    }

    std::shared_ptr<RHISkinnedMesh> MakeSkinnedBoxMesh(float hx, float hy, float hz, const glm::vec4& color) {
        std::vector<RHISkinnedVertex3D> verts;
        std::vector<uint32_t> indices;
        auto addFace = [&](glm::vec3 p0, glm::vec3 p1, glm::vec3 p2, glm::vec3 p3, glm::vec3 n) {
            const uint32_t base = static_cast<uint32_t>(verts.size());
            auto mk = [&](glm::vec3 p, glm::vec2 uv) {
                RHISkinnedVertex3D v{};
                v.Position = p;
                v.Normal = n;
                v.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
                v.TexCoord = uv;
                v.Color = color;
                v.JointIndices = glm::uvec4(0u, 0u, 0u, 0u);
                v.JointWeights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
                return v;
            };
            verts.push_back(mk(p0, {0.0f, 0.0f}));
            verts.push_back(mk(p1, {1.0f, 0.0f}));
            verts.push_back(mk(p2, {1.0f, 1.0f}));
            verts.push_back(mk(p3, {0.0f, 1.0f}));
            indices.push_back(base + 0u); indices.push_back(base + 1u); indices.push_back(base + 2u);
            indices.push_back(base + 0u); indices.push_back(base + 2u); indices.push_back(base + 3u);
        };
        addFace({-hx, -hy,  hz}, { hx, -hy,  hz}, { hx,  hy,  hz}, {-hx,  hy,  hz}, { 0,  0,  1});
        addFace({ hx, -hy, -hz}, {-hx, -hy, -hz}, {-hx,  hy, -hz}, { hx,  hy, -hz}, { 0,  0, -1});
        addFace({-hx,  hy,  hz}, { hx,  hy,  hz}, { hx,  hy, -hz}, {-hx,  hy, -hz}, { 0,  1,  0});
        addFace({-hx, -hy, -hz}, { hx, -hy, -hz}, { hx, -hy,  hz}, {-hx, -hy,  hz}, { 0, -1,  0});
        addFace({ hx, -hy,  hz}, { hx, -hy, -hz}, { hx,  hy, -hz}, { hx,  hy,  hz}, { 1,  0,  0});
        addFace({-hx, -hy, -hz}, {-hx, -hy,  hz}, {-hx,  hy,  hz}, {-hx,  hy, -hz}, {-1,  0,  0});

        RHISkinnedSubmesh sub{};
        sub.Name = "SkinnedBox";
        sub.MaterialSlotIndex = 0u;
        sub.IndexOffset = 0u;
        sub.IndexCount = static_cast<uint32_t>(indices.size());
        sub.VertexOffset = 0u;
        sub.VertexCount = static_cast<uint32_t>(verts.size());
        sub.BoundingMin = { -hx, -hy, -hz };
        sub.BoundingMax = { hx, hy, hz };

        auto mesh = std::make_shared<RHISkinnedMesh>();
        if (!mesh->Init(verts, indices, std::span<const RHISkinnedSubmesh>(&sub, 1u), "ClusteredSkinnedBox")) {
            return nullptr;
        }
        return mesh;
    }

    RenderWorld BuildRichMultiLightWorld(uint32_t pointCount,
                                         uint32_t spotCount,
                                         uint32_t rectCount,
                                         uint32_t addDirCount,
                                         float localIntensityScale = 1.0f) {
        RenderWorld world;
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.4f, 0.9f, 0.3f));
        sun.Color = { 1.0f, 0.96f, 0.90f };
        sun.Intensity = 0.25f;
        sun.CastsShadows = false;
        world.DirectionalLight = sun;

        for (uint32_t i = 0u; i < addDirCount; ++i) {
            RenderDirectionalLight dl{};
            dl.Direction = glm::normalize(glm::vec3(-0.3f + 0.2f * static_cast<float>(i), 0.8f, 0.4f));
            dl.Color = { 0.4f, 0.5f, 0.8f };
            dl.Intensity = 0.05f;
            world.AdditionalDirectionalLights.push_back(dl);
        }

        for (uint32_t i = 0u; i < pointCount; ++i) {
            RenderPointLight pl{};
            pl.EntityID = 1000u + i;
            const float gx = static_cast<float>(static_cast<int>(i % 7u) - 3) * (pointCount > 16u ? 2.4f : 1.15f);
            const float gy = static_cast<float>(static_cast<int>((i / 7u) % 4u) - 1) * (pointCount > 16u ? 1.8f : 0.85f);
            const float gz = -3.8f - static_cast<float>(i / 14u) * 4.5f;
            pl.Position = { gx, gy, gz };
            pl.Color = {
                0.4f + 0.6f * static_cast<float>((i * 37u) % 10u) / 9.0f,
                0.4f + 0.6f * static_cast<float>((i * 53u) % 10u) / 9.0f,
                0.4f + 0.6f * static_cast<float>((i * 71u) % 10u) / 9.0f
            };
            pl.Intensity = 0.8f * localIntensityScale;
            pl.Radius = (pointCount > 16u) ? 2.8f : 4.2f;
            pl.Falloff = 1.0f;
            world.PointLights.push_back(pl);
        }

        for (uint32_t i = 0u; i < spotCount; ++i) {
            RenderSpotLight sl{};
            sl.EntityID = 2000u + i;
            const float sx = -4.5f + static_cast<float>(i % 6u) * 1.8f;
            const float sy = 1.6f + static_cast<float>((i / 6u) % 3u) * 0.6f;
            const float sz = -4.0f - static_cast<float>(i / 6u) * 5.0f;
            sl.Position = { sx, sy, sz };
            sl.Direction = glm::normalize(glm::vec3(0.0f, -0.55f, -0.83f));
            sl.Color = { 0.9f, 0.7f, 0.35f };
            sl.Intensity = 1.1f * localIntensityScale;
            sl.Range = (spotCount > 8u) ? 4.5f : 9.0f;
            sl.InnerAngle = 18.0f;
            sl.OuterAngle = 36.0f;
            world.SpotLights.push_back(sl);
        }

        for (uint32_t i = 0u; i < rectCount; ++i) {
            RenderRectLight rl{};
            rl.EntityID = 3000u + i;
            const float rx = -4.0f + static_cast<float>(i % 4u) * 2.6f;
            rl.Position = { rx, 0.8f, -4.3f - 4.0f * static_cast<float>(i / 4u) };
            rl.Direction = glm::normalize(glm::vec3(0.0f, -0.25f, -1.0f));
            rl.Up = { 0.0f, 1.0f, 0.0f };
            rl.Color = { 0.35f, 0.85f, 1.0f };
            rl.Intensity = 1.2f * localIntensityScale;
            rl.Width = 1.4f;
            rl.Height = 0.8f;
            rl.Range = (rectCount > 4u) ? 4.0f : 7.0f;
            rl.TwoSided = (i % 2u) == 1u;
            rl.Shape = (i % 2u) == 1u ? AreaLightShape::Disk : AreaLightShape::Rectangle;
            world.RectLights.push_back(rl);
        }
        return world;
    }

    float MeanRegionLuminance(const std::vector<glm::vec4>& img,
                              uint32_t width,
                              uint32_t height,
                              uint32_t x0,
                              uint32_t y0,
                              uint32_t x1,
                              uint32_t y1) {
        double sum = 0.0;
        uint64_t count = 0u;
        const uint32_t cx1 = std::min(x1, width);
        const uint32_t cy1 = std::min(y1, height);
        for (uint32_t y = y0; y < cy1; ++y) {
            for (uint32_t x = x0; x < cx1; ++x) {
                const glm::vec4& p = img[static_cast<size_t>(y) * width + x];
                if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b)) return -1.0f;
                const double lum = 0.2126 * p.r + 0.7152 * p.g + 0.0722 * p.b;
                sum += lum;
                ++count;
            }
        }
        return count > 0u ? static_cast<float>(sum / static_cast<double>(count)) : 0.0f;
    }

    bool RunCPUTests() {
        // C23-13.1: Odd viewports, tile upscaling, perspective log-Z and ortho linear-Z slice math,
        // and multi-view header isolation.
        for (const auto [w, h] : std::array<std::pair<uint32_t, uint32_t>, 4>{
                 std::pair{127u, 129u}, std::pair{133u, 111u}, std::pair{1920u, 1080u}, std::pair{3840u, 2160u}}) {
            const glm::uvec3 dims = ComputeClusterGridDims(w, h);
            CF_CHECK(dims.x > 0u && dims.y > 0u && dims.z == kClusterDepthSlices, "Invalid grid dimensions");
            CF_CHECK(static_cast<uint64_t>(dims.x) * dims.y * dims.z <= kClusterMaxClusters, "Grid exceeded max clusters");
        }

        PerspectiveCamera perspCam(60.0f, 133.0f / 111.0f, 0.25f, 250.0f);
        perspCam.SetPosition({ 0.0f, 0.5f, 3.0f });
        const ClusterLightHeader perspHdr = BuildClusterLightHeader(
            perspCam.GetViewMatrix(), perspCam.GetProjectionMatrixZO(),
            133u, 111u, perspCam.GetNearClip(), perspCam.GetFarClip(),
            16u, 0u, 7u, true, kClusterTileSizePx, kClusterDepthSlices,
            kClusterDefaultMaxLightsPerCluster, kClusterDefaultMaxTotalIndices, 32.0f, 16.0f);
        CF_CHECK(perspHdr.DepthSliceParams.y < 0.5f, "Perspective header should mark isOrtho = 0");
        CF_CHECK(perspHdr.GridDims.x == 3u && perspHdr.GridDims.y == 2u && perspHdr.GridDims.z == kClusterDepthSlices,
                 "Odd viewport 133x111 should round up to 3x2 tiles at 64px tile size");

        float prevDepth = perspHdr.ViewportAndDepth.z - 1e-4f;
        for (uint32_t tz = 0u; tz < perspHdr.GridDims.z; ++tz) {
            const float z0 = ComputeClusterSliceDepth(static_cast<float>(tz), perspHdr.GridDims.z,
                                                      perspHdr.ViewportAndDepth.z, perspHdr.DepthSliceParams.x, false);
            const float z1 = ComputeClusterSliceDepth(static_cast<float>(tz + 1u), perspHdr.GridDims.z,
                                                      perspHdr.ViewportAndDepth.z, perspHdr.DepthSliceParams.x, false);
            CF_CHECK(z0 > prevDepth && z1 > z0, "Perspective depth slices must strictly increase");
            const uint32_t roundTrip = ComputeClusterSliceIndex(0.5f * (z0 + z1), perspHdr);
            CF_CHECK(roundTrip == tz, "Perspective slice midpoint must round-trip to slice index");
            prevDepth = z0;
        }
        const uint32_t subrectCluster = ComputeClusterIndexCPU(32.0f + 65.0f, 16.0f + 65.0f, 5.0f, perspHdr);
        const uint32_t txSub = subrectCluster % perspHdr.GridDims.x;
        const uint32_t tySub = (subrectCluster / perspHdr.GridDims.x) % perspHdr.GridDims.y;
        CF_CHECK(txSub == 1u && tySub == 1u, "Sub-rect viewport origin offset must map local tile (1, 1)");

        PerspectiveCamera orthoCam;
        orthoCam.SetOrthographic(12.0f, 1.0f, 0.5f, 120.0f);
        orthoCam.SetPosition({ 4.0f, 2.0f, 10.0f });
        const ClusterLightHeader orthoHdr = BuildClusterLightHeader(
            orthoCam.GetViewMatrix(), orthoCam.GetProjectionMatrixZO(),
            127u, 129u, orthoCam.GetNearClip(), orthoCam.GetFarClip(),
            8u, 0u, 8u, true);
        CF_CHECK(orthoHdr.DepthSliceParams.y > 0.5f, "Ortho header should mark isOrtho = 1");
        for (uint32_t tz = 0u; tz < orthoHdr.GridDims.z; ++tz) {
            const float z0 = ComputeClusterSliceDepth(static_cast<float>(tz), orthoHdr.GridDims.z,
                                                      orthoHdr.ViewportAndDepth.z, orthoHdr.DepthSliceParams.x, true);
            const float z1 = ComputeClusterSliceDepth(static_cast<float>(tz + 1u), orthoHdr.GridDims.z,
                                                      orthoHdr.ViewportAndDepth.z, orthoHdr.DepthSliceParams.x, true);
            CF_CHECK(ComputeClusterSliceIndex(0.5f * (z0 + z1), orthoHdr) == tz,
                     "Orthographic slice midpoint must round-trip to slice index");
        }
        CF_CHECK(perspHdr.LightAndMode.w != orthoHdr.LightAndMode.w &&
                 perspHdr.GridDims != orthoHdr.GridDims,
                 "Multi-view headers remain isolated");

        // C23-14.1: Canonical packing + shuffle invariance + shadow slot preservation (>80 lights)
        RenderWorld worldA = BuildRichMultiLightWorld(44u, 22u, 14u, 2u);
        uint32_t dirA = 0u;
        const auto packedA = PackClusteredLightsFromWorld(worldA, perspCam.GetViewMatrix(), dirA);
        CF_CHECK(packedA.size() == 82u && dirA == 2u, "Expected all 82 clustered lights packed");

        uint32_t shadowedPoints = 0u;
        uint32_t unshadowedPoints = 0u;
        uint32_t shadowedSpots = 0u;
        uint32_t unshadowedSpots = 0u;
        for (const auto& rec : packedA) {
            if (rec.Meta.x == kClusterLightTypePoint) {
                if (rec.Meta.y < 16u) ++shadowedPoints;
                else if (rec.Meta.y == kClusterInvalidShadowSlot) ++unshadowedPoints;
            } else if (rec.Meta.x == kClusterLightTypeSpot) {
                if (rec.Meta.y < 16u) ++shadowedSpots;
                else if (rec.Meta.y == kClusterInvalidShadowSlot) ++unshadowedSpots;
            }
        }
        CF_CHECK(shadowedPoints == 14u && unshadowedPoints == 30u,
                 "Point lights must preserve legacy slots 0..15 minus 2 dir slots");
        CF_CHECK(shadowedSpots == 16u && unshadowedSpots == 6u,
                 "Spot lights must preserve legacy slots 0..15 and mark >=16 unshadowed");

        RenderWorld worldShuffled = worldA;
        std::mt19937 rng(12345u);
        std::shuffle(worldShuffled.AdditionalDirectionalLights.begin(), worldShuffled.AdditionalDirectionalLights.end(), rng);
        std::shuffle(worldShuffled.PointLights.begin(), worldShuffled.PointLights.end(), rng);
        std::shuffle(worldShuffled.SpotLights.begin(), worldShuffled.SpotLights.end(), rng);
        std::shuffle(worldShuffled.RectLights.begin(), worldShuffled.RectLights.end(), rng);
        uint32_t dirShuf = 0u;
        const auto packedShuf = PackClusteredLightsFromWorld(worldShuffled, perspCam.GetViewMatrix(), dirShuf);
        CF_CHECK(dirShuf == dirA && packedShuf.size() == packedA.size(), "Shuffled pack size mismatch");
        for (size_t i = 0u; i < packedA.size(); ++i) {
            auto a = packedA[i];
            auto b = packedShuf[i];
            a.Meta.y = 0u; // Legacy shadow slot tracks input index before shuffle; canonical order & keys are invariant
            b.Meta.y = 0u;
            CF_CHECK(std::memcmp(&a, &b, sizeof(ClusteredLightRecord)) == 0,
                     "Canonical light sort must produce identical record order after shuffling");
        }

        // C23-14.2: Tight capacity forced overflow & recovery on CPU oracle
        const ClusterLightHeader tightHdr = BuildClusterLightHeader(
            perspCam.GetViewMatrix(), perspCam.GetProjectionMatrixZO(),
            133u, 111u, perspCam.GetNearClip(), perspCam.GetFarClip(),
            static_cast<uint32_t>(packedA.size()), dirA, 9u, true,
            kClusterTileSizePx, kClusterDepthSlices, 4u, 64u);
        std::vector<ClusterGridCell> gridOvf;
        std::vector<uint32_t> indicesOvf;
        ClusterCullTelemetry telOvf{};
        EvaluateClusterLightCullingCPU(tightHdr, packedA, gridOvf, indicesOvf, telOvf);
        CF_CHECK(telOvf.FallbackTriggered == 1u && telOvf.DroppedReferences > 0u &&
                 telOvf.PerClusterOverflowClusters > 0u && telOvf.GlobalPoolOverflowClusters > 0u &&
                 telOvf.TotalAssignedIndices <= 64u,
                 "CPU overflow oracle should trigger per-cluster and global pool overflow diagnostics");
        for (const auto& cell : gridOvf) {
            if (cell.OverflowStartIndex != kClusterNoOverflow && cell.Count > 0u) {
                const uint32_t lastStored = indicesOvf[cell.Offset + cell.Count - 1u];
                CF_CHECK(cell.OverflowStartIndex > lastStored,
                         "OverflowStartIndex must be strictly greater than last stored index (monotonic no double-eval)");
            }
        }

        const ClusterLightHeader normalHdr = BuildClusterLightHeader(
            perspCam.GetViewMatrix(), perspCam.GetProjectionMatrixZO(),
            133u, 111u, perspCam.GetNearClip(), perspCam.GetFarClip(),
            static_cast<uint32_t>(packedA.size()), dirA, 10u, true);
        std::vector<ClusterGridCell> gridOk;
        std::vector<uint32_t> indicesOk;
        ClusterCullTelemetry telOk{};
        EvaluateClusterLightCullingCPU(normalHdr, packedA, gridOk, indicesOk, telOk);
        CF_CHECK(telOk.FallbackTriggered == 0u && telOk.DroppedReferences == 0u &&
                 telOk.PerClusterOverflowClusters == 0u && telOk.GlobalPoolOverflowClusters == 0u,
                 "Restored capacities must cleanly recover without overflow flags");

        std::cout << "PASS ClusteredForwardPlus CPU (C23-13.1, C23-14.1, C23-14.2)\n";
        return true;
    }

    bool RunComputeParityAndOverflowGPU(const RenderWorld& world,
                                        const RenderWorld& shuffledWorld,
                                        const PerspectiveCamera& camA,
                                        const PerspectiveCamera& camB) {
        auto& device = RHIDevice::Get();
        ClusterLightCuller culler;
        CF_CHECK(culler.Init(), "ClusterLightCuller::Init failed: " + culler.GetDiagnostic());

        auto runSingleCull = [&](const RenderWorld& w,
                                 const PerspectiveCamera& cam,
                                 uint32_t viewW,
                                 uint32_t viewH,
                                 std::optional<uint32_t> maxPerCluster,
                                 std::optional<uint32_t> maxTotal,
                                 ClusterLightHeader& outHdr,
                                 std::vector<ClusteredLightRecord>& outLights,
                                 std::vector<ClusterGridCell>& outGrid,
                                 std::vector<uint32_t>& outIndices,
                                 ClusterCullTelemetry& outTel) -> bool {
            CF_CHECK(culler.PrepareFromWorld(
                w, cam.GetViewMatrix(), cam.GetProjectionMatrixZO(),
                viewW, viewH, cam.GetNearClip(), cam.GetFarClip(),
                true, 0.0f, 0.0f, maxPerCluster, maxTotal),
                "PrepareFromWorld failed");
            outHdr = culler.GetLastHeader();
            outLights = culler.GetLastLights();

            RenderGraph graph;
            RHICommandBuffer cmd;
            CF_CHECK(cmd.Init() && cmd.Begin(), "Command buffer begin failed");
            CF_CHECK(culler.DeclareCullPass(graph, "ClusterLightCull"), "DeclareCullPass failed");
            CF_CHECK(graph.Compile(cmd), "ClusterLightCull RenderGraph compile failed");
            CF_CHECK(graph.BeginPass("ClusterLightCull", cmd), "BeginPass ClusterLightCull failed");
            CF_CHECK(culler.RecordCull(cmd), "RecordCull failed");
            graph.EndRecording();
            CF_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "ClusterLightCull submit failed");
            culler.StampCompletion({});

            std::vector<ClusterCullTelemetry> telVec;
            CF_CHECK(ReadbackBuffer(*culler.GetActiveGridBuffer(), outGrid) &&
                     ReadbackBuffer(*culler.GetActiveIndicesBuffer(), outIndices) &&
                     ReadbackBuffer(*culler.GetActiveTelemetryBuffer(), telVec),
                     "Cluster buffer readback failed");
            CF_CHECK(!telVec.empty(), "Telemetry readback empty");
            outTel = telVec[0];
            return true;
        };

        // View A on odd 133x111 viewport vs CPU oracle
        ClusterLightHeader hdrA{};
        std::vector<ClusteredLightRecord> lightsA;
        std::vector<ClusterGridCell> gpuGridA;
        std::vector<uint32_t> gpuIndicesA;
        ClusterCullTelemetry gpuTelA{};
        CF_CHECK(runSingleCull(world, camA, 133u, 111u, std::nullopt, std::nullopt,
                               hdrA, lightsA, gpuGridA, gpuIndicesA, gpuTelA),
                 "GPU View A cull failed");

        std::vector<ClusterGridCell> cpuGridA;
        std::vector<uint32_t> cpuIndicesA;
        ClusterCullTelemetry cpuTelA{};
        EvaluateClusterLightCullingCPU(hdrA, lightsA, cpuGridA, cpuIndicesA, cpuTelA);
        CF_CHECK(gpuTelA.TotalAssignedIndices == cpuTelA.TotalAssignedIndices &&
                 gpuTelA.ActiveClusterCount == cpuTelA.ActiveClusterCount &&
                 gpuTelA.MaxLightsInAnyCluster == cpuTelA.MaxLightsInAnyCluster &&
                 gpuTelA.FallbackTriggered == 0u && gpuTelA.DroppedReferences == 0u,
                 "GPU vs CPU telemetry mismatch on View A (133x111): gpu=[" +
                 std::to_string(gpuTelA.TotalAssignedIndices) + "," +
                 std::to_string(gpuTelA.ActiveClusterCount) + "," +
                 std::to_string(gpuTelA.MaxLightsInAnyCluster) + "," +
                 std::to_string(gpuTelA.FallbackTriggered) + "] cpu=[" +
                 std::to_string(cpuTelA.TotalAssignedIndices) + "," +
                 std::to_string(cpuTelA.ActiveClusterCount) + "," +
                 std::to_string(cpuTelA.MaxLightsInAnyCluster) + "," +
                 std::to_string(cpuTelA.FallbackTriggered) + "]");
        CF_CHECK(gpuGridA.size() >= cpuGridA.size(), "GPU grid smaller than CPU grid");
        for (size_t i = 0u; i < cpuGridA.size(); ++i) {
            CF_CHECK(gpuGridA[i] == cpuGridA[i], "GPU grid cell mismatch vs CPU oracle");
        }
        CF_CHECK(gpuIndicesA.size() >= cpuIndicesA.size() &&
                 std::memcmp(gpuIndicesA.data(), cpuIndicesA.data(), cpuIndicesA.size() * sizeof(uint32_t)) == 0,
                 "GPU compacted cluster index buffer mismatch vs CPU oracle");

        // View B (320x191 moved camera) immediately after View A to prove multi-view isolation
        ClusterLightHeader hdrB{};
        std::vector<ClusteredLightRecord> lightsB;
        std::vector<ClusterGridCell> gpuGridB;
        std::vector<uint32_t> gpuIndicesB;
        ClusterCullTelemetry gpuTelB{};
        CF_CHECK(runSingleCull(world, camB, 320u, 191u, std::nullopt, std::nullopt,
                               hdrB, lightsB, gpuGridB, gpuIndicesB, gpuTelB),
                 "GPU View B cull failed");
        std::vector<ClusterGridCell> cpuGridB;
        std::vector<uint32_t> cpuIndicesB;
        ClusterCullTelemetry cpuTelB{};
        EvaluateClusterLightCullingCPU(hdrB, lightsB, cpuGridB, cpuIndicesB, cpuTelB);
        CF_CHECK(gpuTelB.TotalAssignedIndices == cpuTelB.TotalAssignedIndices &&
                 gpuTelB.GridGeneration != gpuTelA.GridGeneration,
                 "GPU View B telemetry/generation isolation failed");
        for (size_t i = 0u; i < cpuGridB.size(); ++i) {
            CF_CHECK(gpuGridB[i] == cpuGridB[i], "GPU View B grid cell mismatch vs CPU oracle");
        }

        // Shuffled light array on View A must yield byte-for-byte identical GPU result
        ClusterLightHeader hdrShuf{};
        std::vector<ClusteredLightRecord> lightsShuf;
        std::vector<ClusterGridCell> gpuGridShuf;
        std::vector<uint32_t> gpuIndicesShuf;
        ClusterCullTelemetry gpuTelShuf{};
        CF_CHECK(runSingleCull(shuffledWorld, camA, 133u, 111u, std::nullopt, std::nullopt,
                               hdrShuf, lightsShuf, gpuGridShuf, gpuIndicesShuf, gpuTelShuf),
                 "GPU shuffled View A cull failed");
        CF_CHECK(gpuTelShuf.TotalAssignedIndices == gpuTelA.TotalAssignedIndices &&
                 std::memcmp(gpuGridShuf.data(), gpuGridA.data(), cpuGridA.size() * sizeof(ClusterGridCell)) == 0 &&
                 std::memcmp(gpuIndicesShuf.data(), gpuIndicesA.data(), cpuIndicesA.size() * sizeof(uint32_t)) == 0,
                 "GPU clustered grid/indices must be byte-identical after light-order shuffle");

        // C23-14.2: Tight capacity overflow (maxPerCluster = 4, maxTotal = 64) + repeat determinism + recovery
        ClusterLightHeader hdrOvf1{}, hdrOvf2{};
        std::vector<ClusteredLightRecord> lightsOvf1, lightsOvf2;
        std::vector<ClusterGridCell> gpuGridOvf1, gpuGridOvf2;
        std::vector<uint32_t> gpuIdxOvf1, gpuIdxOvf2;
        ClusterCullTelemetry gpuTelOvf1{}, gpuTelOvf2{};
        CF_CHECK(runSingleCull(world, camA, 133u, 111u, 4u, 64u,
                               hdrOvf1, lightsOvf1, gpuGridOvf1, gpuIdxOvf1, gpuTelOvf1),
                 "GPU forced overflow pass 1 failed");
        std::vector<ClusterGridCell> cpuGridOvf;
        std::vector<uint32_t> cpuIdxOvf;
        ClusterCullTelemetry cpuTelOvf{};
        EvaluateClusterLightCullingCPU(hdrOvf1, lightsOvf1, cpuGridOvf, cpuIdxOvf, cpuTelOvf);
        CF_CHECK(gpuTelOvf1.FallbackTriggered == 1u &&
                 gpuTelOvf1.PerClusterOverflowClusters == cpuTelOvf.PerClusterOverflowClusters &&
                 gpuTelOvf1.GlobalPoolOverflowClusters == cpuTelOvf.GlobalPoolOverflowClusters &&
                 gpuTelOvf1.DroppedReferences == cpuTelOvf.DroppedReferences &&
                 gpuTelOvf1.TotalAssignedIndices == cpuTelOvf.TotalAssignedIndices,
                 "GPU overflow telemetry mismatch vs CPU oracle");
        for (size_t i = 0u; i < cpuGridOvf.size(); ++i) {
            CF_CHECK(gpuGridOvf1[i] == cpuGridOvf[i], "GPU overflow grid cell mismatch vs CPU oracle");
        }

        CF_CHECK(runSingleCull(world, camA, 133u, 111u, 4u, 64u,
                               hdrOvf2, lightsOvf2, gpuGridOvf2, gpuIdxOvf2, gpuTelOvf2),
                 "GPU forced overflow pass 2 failed");
        CF_CHECK(gpuTelOvf2.DroppedReferences == gpuTelOvf1.DroppedReferences &&
                 gpuTelOvf2.TotalAssignedIndices == gpuTelOvf1.TotalAssignedIndices &&
                 std::memcmp(gpuGridOvf2.data(), gpuGridOvf1.data(), cpuGridOvf.size() * sizeof(ClusterGridCell)) == 0,
                 "Repeated GPU overflow must remain deterministic");

        // Recovery to default capacities
        ClusterLightHeader hdrRec{};
        std::vector<ClusteredLightRecord> lightsRec;
        std::vector<ClusterGridCell> gpuGridRec;
        std::vector<uint32_t> gpuIdxRec;
        ClusterCullTelemetry gpuTelRec{};
        CF_CHECK(runSingleCull(world, camA, 133u, 111u, std::nullopt, std::nullopt,
                               hdrRec, lightsRec, gpuGridRec, gpuIdxRec, gpuTelRec),
                 "GPU recovery pass failed");
        CF_CHECK(gpuTelRec.FallbackTriggered == 0u && gpuTelRec.DroppedReferences == 0u &&
                 gpuTelRec.PerClusterOverflowClusters == 0u && gpuTelRec.GlobalPoolOverflowClusters == 0u,
                 "GPU culler must recover cleanly from overflow");

        culler.Shutdown();
        return true;
    }

    bool RunRendererIntegrationGPU(const std::filesystem::path& workspace) {
        auto& device = RHIDevice::Get();

        // Build MaterialGraph asset for quadrant 4
        auto graphDoc = MaterialGraph::Create("ClusteredForwardGraph");
        graphDoc.Identity = 7766554433221100ULL;
        graphDoc.CullMode = "None";
        for (auto& input : graphDoc.Nodes[0].Inputs) {
            if (input.Name == "BaseColor") input.Default->Components = { 0.78f, 0.78f, 0.78f };
            if (input.Name == "Roughness") input.Default->Components = { 0.45f };
            if (input.Name == "Metallic") input.Default->Components = { 0.0f };
        }
        const std::filesystem::path graphPath = workspace / "clustered_graph_mat.axleasset";
        std::filesystem::create_directories(workspace);
        CF_CHECK(MaterialGraph::Save(graphPath, graphDoc), "Failed to save MaterialGraph asset");

        // Built-in opaque PBR, transparent PBR, and skinned meshes
        auto matOpaqueDesc = RHIMaterialDesc{};
        matOpaqueDesc.ShadingModel = RHIShadingModel::SolidColor;
        matOpaqueDesc.SurfaceType = SurfaceType::Opaque;
        matOpaqueDesc.Roughness = 0.45f;
        matOpaqueDesc.Metallic = 0.0f;
        auto matOpaque = std::make_shared<RHIMaterial>(matOpaqueDesc);

        auto matTranspDesc = matOpaqueDesc;
        matTranspDesc.SurfaceType = SurfaceType::Transparent;
        matTranspDesc.BaseColor = { 0.75f, 0.85f, 0.95f, 0.55f };
        auto matTransp = std::make_shared<RHIMaterial>(matTranspDesc);

        auto boxMesh = RHIMesh::CreateCube(1.25f);
        auto backdropMesh = RHIMesh::CreatePlane(14.0f, 8.0f, 1u, 1u);
        auto skinnedMesh = MakeSkinnedBoxMesh(0.625f, 0.625f, 0.625f, { 0.85f, 0.85f, 0.85f, 1.0f });
        CF_CHECK(boxMesh && boxMesh->IsValid() && backdropMesh && backdropMesh->IsValid() &&
                 skinnedMesh && skinnedMesh->IsValid(),
                 "Failed to create integration test meshes");

        RHISceneRenderer renderer;
        CF_CHECK(renderer.Init(device), "RHISceneRenderer::Init failed");

        constexpr uint32_t W = 256u;
        constexpr uint32_t H = 128u;
        RHITexture colorHDR, depthTex;
        CF_CHECK(colorHDR.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA16_FLOAT)) &&
                 depthTex.Init(RHITextureDesc::DepthStencil2D(W, H)),
                 "Failed to init HDR render target + depth");

        PerspectiveCamera cam(52.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
        cam.SetPosition({ 0.0f, 0.0f, 3.0f });

        auto populateSceneGeometry = [&](RenderWorld& w) {
            // Backdrop behind transparent + others
            RenderMeshInstance bg{};
            bg.EntityID = 10u;
            bg.NativeMesh = backdropMesh;
            bg.NativeView = backdropMesh->CaptureView();
            bg.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -7.8f }) *
                                glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), { 1.0f, 0.0f, 0.0f });
            bg.Material.RHIMaterialAsset = matOpaque;
            bg.Material.AlbedoColor = { 0.7f, 0.7f, 0.7f, 1.0f };
            bg.Material.Roughness = 0.6f;
            bg.CastsShadows = false;
            w.Meshes.push_back(bg);

            // Q1: Opaque ForwardPBR
            RenderMeshInstance q1{};
            q1.EntityID = 11u;
            q1.NativeMesh = boxMesh;
            q1.NativeView = boxMesh->CaptureView();
            q1.WorldTransform = glm::translate(glm::mat4(1.0f), { -2.7f, 0.0f, -5.5f });
            q1.Material.RHIMaterialAsset = matOpaque;
            q1.Material.AlbedoColor = { 0.8f, 0.8f, 0.8f, 1.0f };
            q1.Material.Roughness = 0.45f;
            q1.CastsShadows = false;
            w.Meshes.push_back(q1);

            // Q2: Skeletal space6 skinned box
            RenderSkinInstance q2{};
            q2.EntityID = 12u;
            q2.StableUUID = 12u;
            q2.Tag = "SkinnedBox";
            q2.NativeMesh = skinnedMesh;
            q2.NativeView = skinnedMesh->CaptureView();
            q2.WorldTransform = glm::translate(glm::mat4(1.0f), { -0.9f, 0.0f, -5.5f });
            RenderMaterialData skinMat{};
            skinMat.RHIMaterialAsset = matOpaque;
            skinMat.AlbedoColor = { 0.8f, 0.8f, 0.8f, 1.0f };
            skinMat.Roughness = 0.45f;
            q2.SubmeshMaterials.push_back(skinMat);
            q2.CurrPalette.resize(1u);
            q2.CurrPalette[0].Row0 = { 1.0f, 0.0f, 0.0f, 0.0f };
            q2.CurrPalette[0].Row1 = { 0.0f, 1.0f, 0.0f, 0.0f };
            q2.CurrPalette[0].Row2 = { 0.0f, 0.0f, 1.0f, 0.0f };
            q2.WorldBoundsMin = { -1.6f, -0.7f, -6.2f };
            q2.WorldBoundsMax = { -0.2f,  0.7f, -4.8f };
            q2.HasValidBounds = true;
            q2.CastsShadows = false;
            w.Skins.push_back(q2);

            // Q3: Transparent built-in box
            RenderMeshInstance q3{};
            q3.EntityID = 13u;
            q3.NativeMesh = boxMesh;
            q3.NativeView = boxMesh->CaptureView();
            q3.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.9f, 0.0f, -5.5f });
            q3.Material.RHIMaterialAsset = matTransp;
            q3.Material.AlbedoColor = { 0.75f, 0.85f, 0.95f, 0.55f };
            q3.Material.Roughness = 0.45f;
            q3.CastsShadows = false;
            w.Meshes.push_back(q3);

            // Q4: Generated MaterialGraph box
            RenderMeshInstance q4{};
            q4.EntityID = 14u;
            q4.NativeMesh = boxMesh;
            q4.NativeView = boxMesh->CaptureView();
            q4.WorldTransform = glm::translate(glm::mat4(1.0f), { 2.7f, 0.0f, -5.5f });
            q4.Material.RHIMaterialAsset = matOpaque;
            q4.Material.UseMaterialGraph = true;
            q4.Material.MaterialPath = graphPath.string();
            q4.Material.MaterialUUID = UUID(graphDoc.Identity);
            q4.Material.AlbedoColor = { 0.8f, 0.8f, 0.8f, 1.0f };
            q4.CastsShadows = false;
            w.Meshes.push_back(q4);
        };

        auto renderHDR = [&](const RenderWorld& w, bool enableClustered) -> std::vector<glm::vec4> {
            SceneRenderSettings settings{};
            settings.EnableSkybox = false;
            settings.EnableParticles = false;
            settings.EnableShadows = false;
            settings.EnableStudioLightLobes = false;
            settings.EnableGTAO = false;
            settings.EnableSSR = false;
            settings.EnableBloom = false;
            settings.EnableToneMapping = false;
            settings.EnableFXAA = false;
            settings.EnableClusteredLighting = enableClustered;
            settings.ClearColor = { 0.0f, 0.0f, 0.0f, 1.0f };

            renderer.RenderWorldView(w, cam, &colorHDR, &depthTex, settings);
            if (!renderer.WasLastRenderSuccessful() || !device.WaitIdle()) {
                return {};
            }
            return ReadbackRGBA16F(colorHDR);
        };

        // 1. Subtest A: <= 16 light parity (Clustered ON vs OFF) across all 4 surface routes
        RenderWorld parityWorld = BuildRichMultiLightWorld(3u, 2u, 1u, 0u, 1.2f);
        populateSceneGeometry(parityWorld);
        const auto legacyParity = renderHDR(parityWorld, false);
        const auto clusteredParity = renderHDR(parityWorld, true);
        CF_CHECK(legacyParity.size() == W * H && clusteredParity.size() == W * H,
                 "HDR parity render failed");

        float maxDiff = 0.0f;
        for (size_t i = 0u; i < legacyParity.size(); ++i) {
            const glm::vec3 d = glm::abs(glm::vec3(clusteredParity[i]) - glm::vec3(legacyParity[i]));
            maxDiff = std::max(maxDiff, std::max(d.r, std::max(d.g, d.b)));
        }
        CF_CHECK(maxDiff < 0.025f,
                 "Clustered vs legacy <=16 light HDR parity exceeded tolerance: maxDiff=" + std::to_string(maxDiff));

        // Check that all 4 quadrants actually rendered non-black lit geometry
        CF_CHECK(MeanRegionLuminance(clusteredParity, W, H, 10u,  24u,  54u, 104u) > 0.02f &&
                 MeanRegionLuminance(clusteredParity, W, H, 72u,  24u, 118u, 104u) > 0.02f &&
                 MeanRegionLuminance(clusteredParity, W, H, 138u, 24u, 184u, 104u) > 0.02f &&
                 MeanRegionLuminance(clusteredParity, W, H, 200u, 24u, 246u, 104u) > 0.02f,
                 "Expected non-zero lit HDR pixels across all four quadrants");

        // 2. Subtest B: > 64 local lights (bright lights placed AFTER legacy 16-light slot cap!)
        RenderWorld manyLightsWorld;
        RenderDirectionalLight darkSun{};
        darkSun.Direction = { 0.0f, 1.0f, 0.0f };
        darkSun.Color = { 1.0f, 1.0f, 1.0f };
        darkSun.Intensity = 0.0f;
        darkSun.AmbientIntensity = 0.0f;
        darkSun.CastsShadows = false;
        manyLightsWorld.DirectionalLight = darkSun;
        manyLightsWorld.Skybox.Type = 0;

        // First 20 point lights placed far off to side/tiny intensity so legacy slots [0..15] contribute ~0
        for (uint32_t i = 0u; i < 20u; ++i) {
            RenderPointLight dummy{};
            dummy.EntityID = 5000u + i;
            dummy.Position = { -100.0f - static_cast<float>(i), 50.0f, -50.0f };
            dummy.Color = { 1.0f, 1.0f, 1.0f };
            dummy.Intensity = 0.01f;
            dummy.Radius = 1.0f;
            manyLightsWorld.PointLights.push_back(dummy);
        }
        // Next 28 bright point lights directly illuminating the 4 objects
        for (uint32_t i = 0u; i < 28u; ++i) {
            RenderPointLight bright{};
            bright.EntityID = 6000u + i;
            const float x = -3.0f + (static_cast<float>(i % 7u) / 6.0f) * 6.0f;
            bright.Position = { x, 0.25f, -4.1f - 0.1f * static_cast<float>(i / 7u) };
            bright.Color = { 1.0f, 0.92f, 0.85f };
            bright.Intensity = 45.0f;
            bright.Radius = 5.0f;
            manyLightsWorld.PointLights.push_back(bright);
        }
        // Plus 18 spot lights (16 dummy far away + 2 bright on scene) and 4 rect lights = 70 total local lights
        for (uint32_t i = 0u; i < 18u; ++i) {
            RenderSpotLight sl{};
            sl.EntityID = 7000u + i;
            if (i < 16u) {
                sl.Position = { 120.0f + static_cast<float>(i), 40.0f, -50.0f };
                sl.Intensity = 0.01f;
                sl.Range = 1.0f;
            } else {
                sl.Position = { (i == 16u) ? -1.5f : 1.5f, 1.2f, -3.5f };
                sl.Direction = glm::normalize(glm::vec3(0.0f, -0.4f, -1.0f));
                sl.Color = { 0.8f, 0.95f, 1.0f };
                sl.Intensity = 45.0f;
                sl.Range = 9.0f;
            }
            sl.InnerAngle = 20.0f;
            sl.OuterAngle = 45.0f;
            manyLightsWorld.SpotLights.push_back(sl);
        }
        for (uint32_t i = 0u; i < 4u; ++i) {
            RenderRectLight rl{};
            rl.EntityID = 8000u + i;
            rl.Position = { -2.7f + 1.8f * static_cast<float>(i), 0.7f, -4.2f };
            rl.Direction = glm::normalize(glm::vec3(0.0f, -0.2f, -1.0f));
            rl.Up = { 0.0f, 1.0f, 0.0f };
            rl.Color = { 0.7f, 0.9f, 1.0f };
            rl.Intensity = 25.0f;
            rl.Width = 1.2f;
            rl.Height = 0.6f;
            rl.Range = 6.0f;
            manyLightsWorld.RectLights.push_back(rl);
        }
        populateSceneGeometry(manyLightsWorld);

        const auto legacyMany = renderHDR(manyLightsWorld, false);
        const auto clusteredMany = renderHDR(manyLightsWorld, true);
        CF_CHECK(legacyMany.size() == W * H && clusteredMany.size() == W * H,
                 "HDR >64-light render failed");

        for (const auto [name, x0, x1] : std::array<std::tuple<const char*, uint32_t, uint32_t>, 4>{
                 std::tuple{"ForwardPBR_Opaque", 12u, 52u},
                 std::tuple{"Skinned_Space6",   74u, 114u},
                 std::tuple{"Transparent",     140u, 180u},
                 std::tuple{"MaterialGraph",   202u, 242u}}) {
            const float lumLeg = MeanRegionLuminance(legacyMany, W, H, x0, 28u, x1, 100u);
            const float lumCl = MeanRegionLuminance(clusteredMany, W, H, x0, 28u, x1, 100u);
            CF_CHECK(lumCl > lumLeg + 0.015f && lumCl > lumLeg * 2.5f,
                     std::string("Clustered Forward+ failed to illuminate beyond legacy 16-light cap for ") +
                     name + " (legacy=" + std::to_string(lumLeg) + ", clustered=" + std::to_string(lumCl) + ")");
        }

        renderer.Shutdown();
        colorHDR.Shutdown();
        depthTex.Shutdown();
        skinnedMesh.reset();
        boxMesh.reset();
        backdropMesh.reset();
        matOpaque.reset();
        matTransp.reset();
        RHIMaterial::ReleaseDefaultTextures();
        return true;
    }

    bool RunGPUTests(RHIType backend) {
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        devDesc.EnableNRIValidation = true;
        auto& device = RHIDevice::Get();
        CF_CHECK(device.Init(devDesc), "RHIDevice::Init failed");

        bool ok = true;
        const std::filesystem::path workspace = std::filesystem::current_path() / "build" / "test_clustered_workspace";
        {
            RenderWorld world = BuildRichMultiLightWorld(46u, 24u, 14u, 2u);
            RenderWorld shuffled = world;
            std::mt19937 rng(424242u);
            std::shuffle(shuffled.AdditionalDirectionalLights.begin(), shuffled.AdditionalDirectionalLights.end(), rng);
            std::shuffle(shuffled.PointLights.begin(), shuffled.PointLights.end(), rng);
            std::shuffle(shuffled.SpotLights.begin(), shuffled.SpotLights.end(), rng);
            std::shuffle(shuffled.RectLights.begin(), shuffled.RectLights.end(), rng);

            PerspectiveCamera camA(55.0f, 133.0f / 111.0f, 0.2f, 200.0f);
            camA.SetPosition({ 0.0f, 0.4f, 3.0f });
            PerspectiveCamera camB(55.0f, 320.0f / 191.0f, 0.2f, 200.0f);
            camB.SetPosition({ 1.5f, 1.0f, 4.5f });

            ok = RunComputeParityAndOverflowGPU(world, shuffled, camA, camB) &&
                 RunRendererIntegrationGPU(workspace);
        }

        const uint32_t valErrors = GetRHIValidationErrorCount();
        device.Shutdown();
        CF_CHECK(valErrors == 0u, "Expected 0 RHI validation errors, saw " + std::to_string(valErrors));
        CF_CHECK(ok, "ClusteredForwardPlus GPU checks failed");
        std::cout << "PASS ClusteredForwardPlus GPU ("
                  << (backend == RHIType::Vulkan ? "vulkan" : "dx12")
                  << ") (C23-13.1, C23-14.1, C23-14.2, C23-15.1)\n";
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: AxleClusteredForwardPlusTests <cpu|dx12|vulkan>\n";
        return 2;
    }
    const std::string mode = argv[1];
    try {
        if (mode == "cpu") {
            return RunCPUTests() ? 0 : 1;
        }
        if (mode == "dx12") {
            return RunGPUTests(RHIType::Direct3D12) ? 0 : 1;
        }
        if (mode == "vulkan") {
            return RunGPUTests(RHIType::Vulkan) ? 0 : 1;
        }
        std::cerr << "Unknown test mode: " << mode << "\n";
        return 2;
    } catch (const std::exception& e) {
        std::cerr << "Exception: " << e.what() << "\n";
        return 1;
    }
}
