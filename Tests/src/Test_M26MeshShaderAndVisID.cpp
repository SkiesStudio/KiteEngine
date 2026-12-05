#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIResource.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/VisibilityBufferData.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <unordered_set>
#include <vector>

namespace {

    bool Check(bool condition, const char* message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    Kite::RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        using Kite::RHI::RHIResourceLayout;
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

    bool TestVisID32Contract() {
        using namespace Kite;
        using namespace Kite::RHI;
        bool ok = true;

        ok &= Check(kVisBufferFormat == RHITextureFormat::R32_UINT,
                    "kVisBufferFormat must be R32_UINT");
        ok &= Check(kVisBufferMaxVerticesPerCluster == 64u,
                    "kVisBufferMaxVerticesPerCluster must be 64");
        ok &= Check(kVisBufferMaxTrianglesPerCluster == 126u,
                    "kVisBufferMaxTrianglesPerCluster must be 126");
        ok &= Check(kVisBufferMaxDiscreteChunkTriangles == 21u,
                    "kVisBufferMaxDiscreteChunkTriangles must be 21");
        ok &= Check(kVisBufferTriBits == 7u && kVisBufferTriMask == 0x7Fu,
                    "VisID32 triangle packing must use 7 bits (mask 0x7F)");

        const uint32_t rowPitchR32 = ComputeTextureRowPitchBytes(kVisBufferFormat, 256u);
        const uint32_t rowPitchRG32 = ComputeTextureRowPitchBytes(RHITextureFormat::RG32_UINT, 256u);
        ok &= Check(rowPitchR32 == 256u * 4u && rowPitchR32 * 2u == rowPitchRG32,
                    "R32_UINT VisBuffer must be 50% smaller per pixel than legacy RG32_UINT");

        uint32_t decodedIdx = 999u;
        uint32_t decodedTri = 999u;
        ok &= Check(!DecodeVisBufferID32(0u, decodedIdx, decodedTri),
                    "VisID32 value 0 must decode as background / invalid");

        struct Case { uint32_t ClusterOrDraw; uint32_t LocalTri; };
        const Case cases[] = {
            { 0u, 0u },
            { 0u, 125u },
            { 42u, 20u },
            { 0x01FFFFFFu - 2u, 125u }
        };
        for (const auto& c : cases) {
            const uint32_t packed = EncodeVisBufferID32(c.ClusterOrDraw, c.LocalTri);
            uint32_t outIdx = 0u;
            uint32_t outTri = 0u;
            ok &= Check(DecodeVisBufferID32(packed, outIdx, outTri),
                        "Non-zero EncodeVisBufferID32 value must decode cleanly");
            ok &= Check(outIdx == c.ClusterOrDraw && outTri == c.LocalTri,
                        "EncodeVisBufferID32 / DecodeVisBufferID32 must roundtrip exact IDs");
        }
        return ok;
    }

    std::shared_ptr<Kite::RHI::RHIMesh> BuildSubdividedQuadMesh(uint32_t cols,
                                                                uint32_t rows,
                                                                float xMin, float xMax,
                                                                float yMin, float yMax,
                                                                bool frontFacingCCW,
                                                                const char* debugName) {
        using namespace Kite::RHI;
        std::vector<RHIVertex3D> verts;
        verts.reserve(static_cast<size_t>(cols + 1u) * (rows + 1u));
        for (uint32_t y = 0u; y <= rows; ++y) {
            const float v = static_cast<float>(y) / static_cast<float>(rows);
            const float py = yMin + (yMax - yMin) * v;
            for (uint32_t x = 0u; x <= cols; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(cols);
                const float px = xMin + (xMax - xMin) * u;
                RHIVertex3D vert{};
                vert.Position = { px, py, 0.0f };
                vert.Normal = { 0.0f, 0.0f, frontFacingCCW ? 1.0f : -1.0f };
                vert.Tangent = { 1.0f, 0.0f, 0.0f, 1.0f };
                vert.TexCoord = { u, v };
                vert.Color = { 1.0f, 1.0f, 1.0f, 1.0f };
                verts.push_back(vert);
            }
        }

        std::vector<uint32_t> indices;
        indices.reserve(static_cast<size_t>(cols) * rows * 6u);
        for (uint32_t y = 0u; y < rows; ++y) {
            for (uint32_t x = 0u; x < cols; ++x) {
                const uint32_t i00 = y * (cols + 1u) + x;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + (cols + 1u);
                const uint32_t i11 = i01 + 1u;
                if (frontFacingCCW) {
                    indices.push_back(i00); indices.push_back(i10); indices.push_back(i11);
                    indices.push_back(i00); indices.push_back(i11); indices.push_back(i01);
                } else {
                    indices.push_back(i00); indices.push_back(i11); indices.push_back(i10);
                    indices.push_back(i00); indices.push_back(i01); indices.push_back(i11);
                }
            }
        }

        auto mesh = std::make_shared<RHIMesh>();
        mesh->AddSubmesh({
            "Main",
            0u,
            static_cast<uint32_t>(indices.size()),
            0u,
            static_cast<uint32_t>(verts.size()),
            { xMin, yMin, -0.05f },
            { xMax, yMax,  0.05f }
        });
        if (!mesh->Init(verts, indices, debugName)) {
            return nullptr;
        }
        return mesh;
    }

    bool ReadbackTextureU32(Kite::RHI::RHIDevice& device,
                            const Kite::RHI::RHITexture& texture,
                            std::vector<uint32_t>& outPixels) {
        using namespace Kite::RHI;
        const uint32_t w = texture.GetWidth();
        const uint32_t h = texture.GetHeight();
        const uint64_t rowPitch = static_cast<uint64_t>(w) * sizeof(uint32_t);
        const uint64_t byteSize = rowPitch * h;

        RHIBuffer rb;
        RHIBufferDesc rbDesc{};
        rbDesc.Size = byteSize;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M26A11TexReadback";
        if (!rb.Init(rbDesc)) {
            std::cerr << "[FAIL] Readback buffer init failed\n";
            return false;
        }

        const auto lease = device.GetResources().AcquireNative(texture.GetNative());
        const auto tracked = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        const RHIResourceLayout beforeLayout = tracked.has_value()
            ? FromNRILayout(tracked->layout)
            : RHIResourceLayout::ShaderResource;

        RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) {
            std::cerr << "[FAIL] Readback command buffer init/begin failed\n";
            return false;
        }
        cmd.KeepAlive(lease);
        cmd.KeepAlive(rb.AcquireLease());

        if (beforeLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(texture.GetNative(), beforeLayout, RHIResourceLayout::CopySource);
        }

        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = static_cast<uint32_t>(rowPitch);
        dl.slicePitch = static_cast<uint32_t>(byteSize);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *texture.GetNative(), region);

        if (beforeLayout != RHIResourceLayout::CopySource &&
            beforeLayout != RHIResourceLayout::Undefined) {
            cmd.TransitionTexture(texture.GetNative(), RHIResourceLayout::CopySource, beforeLayout);
        }

        cmd.End();
        if (!cmd.Submit() || !device.WaitIdle()) {
            std::cerr << "[FAIL] Readback command submit/wait failed\n";
            return false;
        }

        const auto* mapped = static_cast<const uint32_t*>(rb.Map());
        if (!mapped) {
            std::cerr << "[FAIL] Readback buffer Map failed\n";
            return false;
        }
        outPixels.assign(mapped, mapped + (static_cast<size_t>(w) * h));
        rb.Unmap();
        return true;
    }

    struct RouteReadbackMetrics {
        uint32_t NonZeroVisPixels = 0u;
        uint32_t RightSideCulledPixels = 0u;
        uint32_t DistinctChunkCount = 0u;
        uint32_t InvalidTriIndexCount = 0u;
        uint32_t ShadedColorPixels = 0u;
    };

    bool AnalyzeReadback(const std::vector<uint32_t>& visPixels,
                         const std::vector<uint32_t>& colorPixels,
                         uint32_t width,
                         uint32_t height,
                         RouteReadbackMetrics& outMetrics) {
        outMetrics = {};
        if (visPixels.size() != static_cast<size_t>(width) * height ||
            colorPixels.size() != static_cast<size_t>(width) * height) {
            return false;
        }

        std::unordered_set<uint32_t> chunks;
        for (uint32_t y = 0u; y < height; ++y) {
            for (uint32_t x = 0u; x < width; ++x) {
                const size_t idx = static_cast<size_t>(y) * width + x;
                const uint32_t packed = visPixels[idx];
                if (packed != 0u) {
                    ++outMetrics.NonZeroVisPixels;
                    uint32_t chunkIdx = 0u;
                    uint32_t triIdx = 0u;
                    if (!Kite::DecodeVisBufferID32(packed, chunkIdx, triIdx) ||
                        triIdx >= Kite::kVisBufferMaxTrianglesPerCluster) {
                        ++outMetrics.InvalidTriIndexCount;
                    } else {
                        chunks.insert(chunkIdx);
                    }
                    if (x >= 180u) {
                        ++outMetrics.RightSideCulledPixels;
                    }
                }

                // RGBA8_UNORM packed little-endian: low 24 bits hold RGB
                if ((colorPixels[idx] & 0x00FFFFFFu) != 0u) {
                    ++outMetrics.ShadedColorPixels;
                }
            }
        }
        outMetrics.DistinctChunkCount = static_cast<uint32_t>(chunks.size());
        return true;
    }

    bool TestLiveDualRouteVisID32AndMeshShader() {
        using namespace Kite;
        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = RHI::RHIType::Direct3D12;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless Direct3D12 init unavailable; skipping live GPU M26-A1.1 checks.\n";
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
                if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                    JobSystem::Shutdown();
                }
                MemoryTelemetryRegistry::Get().Shutdown();
                Log::Shutdown();
            }
        } devGuard;

        bool ok = true;
        {
            RHISceneRenderer renderer;
            if (!renderer.Init(device, false)) {
                std::cerr << "[FAIL] RHISceneRenderer::Init failed\n";
                return false;
            }
            struct RendererGuard {
                RHI::RHIDevice* Dev = nullptr;
                RHISceneRenderer* Renderer = nullptr;
                ~RendererGuard() {
                    if (Dev) Dev->WaitIdle();
                    if (Renderer) Renderer->Shutdown();
                }
            } renderGuard{ &device, &renderer };

            constexpr uint32_t kWidth = 256u;
            constexpr uint32_t kHeight = 256u;
            RHI::RHITexture colorTarget;
            RHI::RHITexture depthTarget;
            auto colorDesc = RHI::RHITextureDesc::RenderTarget2D(
                kWidth, kHeight, RHI::RHITextureFormat::RGBA8_UNORM, "M26A11Color");
            colorDesc.Usage = RHI::RHITextureUsage::ColorAttachment |
                              RHI::RHITextureUsage::ShaderResource |
                              RHI::RHITextureUsage::CopySource;
            if (!colorTarget.Init(colorDesc) ||
                !depthTarget.Init(RHI::RHITextureDesc::DepthStencil2D(
                    kWidth, kHeight, RHI::RHITextureFormat::D32_FLOAT, "M26A11Depth"))) {
                std::cerr << "[FAIL] Offscreen target init failed\n";
                return false;
            }

            // 400-triangle (20x10 quads) CCW discrete mesh on left-center (no CDAG -> tests <= 21-tri chunking)
            auto frontMesh = BuildSubdividedQuadMesh(
                20u, 10u, -1.6f, 0.4f, -1.0f, 1.0f, true, "M26A11Front400Tris");
            // 2-triangle CW quad on the right side (x >= 180 px) to exercise backface culling
            auto backQuad = BuildSubdividedQuadMesh(
                1u, 1u, 1.0f, 2.0f, -0.6f, 0.6f, false, "M26A11BackfaceCW");
            if (!frontMesh || !backQuad) {
                std::cerr << "[FAIL] Procedural test mesh init failed\n";
                return false;
            }

            RenderWorld world{};
            {
                RHI::RHIMaterialDesc matDesc{};
                matDesc.Name = "M26A11CullBackSolid";
                matDesc.CullMode = CullMode::Back;
                matDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
                matDesc.BaseColor = { 0.85f, 0.35f, 0.25f, 1.0f };
                matDesc.EmissiveColor = { 0.8f, 0.4f, 0.2f };
                matDesc.EmissiveIntensity = 1.0f;
                auto backCullMat = std::make_shared<RHI::RHIMaterial>(matDesc);

                RenderDirectionalLight sun{};
                sun.Direction = { 0.0f, 0.0f, 1.0f };
                sun.Color = { 1.0f, 1.0f, 1.0f };
                sun.Intensity = 2.0f;
                sun.AmbientIntensity = 0.4f;
                sun.CastsShadows = false;
                world.DirectionalLight = sun;

                RenderMeshInstance instFront{};
                instFront.EntityID = 10u;
                instFront.StableUUID = 1010ull;
                instFront.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -2.5f));
                instFront.PrevWorldTransform = instFront.WorldTransform;
                RenderMeshRecord frontRec{};
                frontRec.NativeMesh = frontMesh;
                frontRec.NativeView = frontMesh->CaptureView();
                RenderMaterialRecord frontMatRec{};
                frontMatRec.RHIMaterialAsset = backCullMat;
                frontMatRec.AlbedoColor = glm::vec4(0.85f, 0.35f, 0.25f, 1.0f);
                frontMatRec.SecondaryColor = glm::vec4(0.8f, 0.4f, 0.2f, 1.0f);
                frontMatRec.PatternMode = 3;
                frontMatRec.Emission = 1.0f;
                world.EmplaceMeshInstance(instFront, frontRec, frontMatRec);

                RenderMeshInstance instBack{};
                instBack.EntityID = 11u;
                instBack.StableUUID = 1011ull;
                instBack.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -2.5f));
                instBack.PrevWorldTransform = instBack.WorldTransform;
                RenderMeshRecord backRec{};
                backRec.NativeMesh = backQuad;
                backRec.NativeView = backQuad->CaptureView();
                RenderMaterialRecord backMatRec{};
                backMatRec.RHIMaterialAsset = backCullMat;
                backMatRec.AlbedoColor = glm::vec4(0.2f, 0.9f, 0.2f, 1.0f);
                backMatRec.SecondaryColor = glm::vec4(0.2f, 0.9f, 0.2f, 1.0f);
                backMatRec.PatternMode = 3;
                backMatRec.Emission = 1.0f;
                world.EmplaceMeshInstance(instBack, backRec, backMatRec);
            }

            PerspectiveCamera camera;
            camera.SetPosition({ 0.0f, 0.0f, 2.0f });
            camera.SetPerspective(60.0f, 1.0f, 0.1f, 100.0f);

            SceneRenderSettings settings{};
            settings.EnableClusteredLighting = true;
            settings.EnableBindlessMaterials = true;
            settings.EnableShadows = false;
            settings.EnableSkybox = false;
            settings.EnableGTAO = false;
            settings.EnableSSR = false;
            settings.EnableBloom = false;
            settings.EnableTAA = false;
            settings.EnableFXAA = false;
            settings.EnableToneMapping = false;

            auto runRouteCheck = [&](GeometryVisibilityMode mode,
                                     EffectiveGeometryRoute expectedRoute,
                                     const char* label,
                                     RouteReadbackMetrics& outMetrics) -> bool {
                settings.GeometryRouteMode = mode;
                for (int f = 0; f < 2; ++f) {
                    renderer.RenderWorldView(world, camera, &colorTarget, &depthTarget, settings, nullptr, {}, f == 0);
                }
                if (!device.WaitIdle()) {
                    std::cerr << "[FAIL] WaitIdle failed for " << label << "\n";
                    return false;
                }

                const auto& route = renderer.GetLastEffectiveViewRoute();
                bool routeOk = true;
                routeOk &= Check(renderer.WasLastRenderSuccessful(),
                                 "RenderWorldView must succeed");
                routeOk &= Check(route.VisibilityBufferActive,
                                 "VisibilityBufferActive must be true on D3D12");
                routeOk &= Check(route.GeometryRoute == expectedRoute,
                                 "EffectiveGeometryRoute must match requested VisBuffer route");

                const auto* visTex = renderer.GetLastVisBufferTexture();
                routeOk &= Check(visTex != nullptr && visTex->IsValid(),
                                 "GetLastVisBufferTexture must return a valid VisBuffer");
                if (!visTex || !visTex->IsValid()) {
                    return false;
                }
                routeOk &= Check(visTex->GetFormat() == RHI::RHITextureFormat::R32_UINT,
                                 "Live VisBuffer texture format must be R32_UINT");
                routeOk &= Check(visTex->GetWidth() == kWidth && visTex->GetHeight() == kHeight,
                                 "VisBuffer dimensions must match target");

                std::vector<uint32_t> visPixels;
                std::vector<uint32_t> colorPixels;
                if (!ReadbackTextureU32(device, *visTex, visPixels) ||
                    !ReadbackTextureU32(device, colorTarget, colorPixels) ||
                    !AnalyzeReadback(visPixels, colorPixels, kWidth, kHeight, outMetrics)) {
                    return false;
                }

                std::cout << "[INFO] " << label
                          << ": visPixels=" << outMetrics.NonZeroVisPixels
                          << " chunks=" << outMetrics.DistinctChunkCount
                          << " shadedPixels=" << outMetrics.ShadedColorPixels
                          << " rightCulledNonZero=" << outMetrics.RightSideCulledPixels
                          << " invalidTri=" << outMetrics.InvalidTriIndexCount << "\n";

                routeOk &= Check(outMetrics.NonZeroVisPixels > 1000u,
                                 "Front 400-tri quad must rasterize > 1000 VisBuffer pixels");
                routeOk &= Check(outMetrics.InvalidTriIndexCount == 0u,
                                 "Every VisID32 pixel must decode with localTri < 126");
                routeOk &= Check(outMetrics.DistinctChunkCount >= 10u,
                                 "Discrete 400-tri mesh must produce >= 10 chunks (<= 21 tris/chunk)");
                routeOk &= Check(outMetrics.RightSideCulledPixels == 0u,
                                 "Back-facing CW quad must be backface-culled");
                routeOk &= Check(outMetrics.ShadedColorPixels > 1000u,
                                 "VisBufferResolve + Composite must output > 1000 non-zero color pixels");
                return routeOk;
            };

            RouteReadbackMetrics indexedMetrics{};
            ok &= runRouteCheck(GeometryVisibilityMode::VisibilityIndexed,
                                EffectiveGeometryRoute::VisibilityIndexedIndirect,
                                "VisibilityIndexed",
                                indexedMetrics);

            if (device.GetCapabilities().IsMeshShaderSupported &&
                device.GetCapabilities().SupportsMeshShaderInterface) {
                RouteReadbackMetrics meshMetrics{};
                ok &= runRouteCheck(GeometryVisibilityMode::VisibilityMeshShader,
                                    EffectiveGeometryRoute::VisibilityTaskMesh,
                                    "VisibilityMeshShader",
                                    meshMetrics);

                if (indexedMetrics.NonZeroVisPixels > 0u) {
                    const double visDiff = std::abs(
                        static_cast<double>(meshMetrics.NonZeroVisPixels) -
                        static_cast<double>(indexedMetrics.NonZeroVisPixels)) /
                        static_cast<double>(indexedMetrics.NonZeroVisPixels);
                    const double colDiff = std::abs(
                        static_cast<double>(meshMetrics.ShadedColorPixels) -
                        static_cast<double>(indexedMetrics.ShadedColorPixels)) /
                        static_cast<double>(indexedMetrics.ShadedColorPixels);
                    ok &= Check(visDiff <= 0.05 && colDiff <= 0.05,
                                "VisibilityMeshShader pixel coverage must match VisibilityIndexed within 5%");
                }
            } else {
                std::cout << "[INFO] Adapter does not report SupportsMeshShaders; skipping live MeshShader comparison.\n";
            }
        }

        return ok;
    }

} // namespace

int main() {
    bool ok = true;
    ok &= Check(TestVisID32Contract(), "TestVisID32Contract");
    ok &= Check(TestLiveDualRouteVisID32AndMeshShader(), "TestLiveDualRouteVisID32AndMeshShader");

    if (!ok) {
        std::cerr << "[FAIL] KiteM26MeshShaderAndVisIDTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] All KiteM26MeshShaderAndVisIDTests checks passed.\n";
    return 0;
}
