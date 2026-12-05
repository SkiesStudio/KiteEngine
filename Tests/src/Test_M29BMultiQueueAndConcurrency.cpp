#include <Kite/AssetSerializer.hpp>
#include <Kite/Components.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHIObjectPicker.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderWorker.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/ViewRequest.hpp>
#include <Kite/VirtualGeometryPage.hpp>
#include <Kite/VirtualGeometryStreamer.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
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

#include <Kite/RHI/RHIFaultInjection.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

    using namespace Kite;

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
            return false;
        }
        return true;
    }

    double ComputePSNRRGBA8(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double mse = 0.0;
        for (size_t i = 0; i < a.size(); ++i) {
            const double diff = static_cast<double>(a[i]) - static_cast<double>(b[i]);
            mse += diff * diff;
        }
        mse /= static_cast<double>(a.size());
        if (mse <= 1e-12) return 120.0;
        return 10.0 * std::log10((255.0 * 255.0) / mse);
    }

    bool HasNonBlackPixels(const std::vector<uint8_t>& rgba8) {
        uint64_t lumSum = 0ull;
        for (size_t i = 0; i + 3u < rgba8.size(); i += 4u) {
            lumSum += static_cast<uint64_t>(rgba8[i]) + rgba8[i + 1u] + rgba8[i + 2u];
        }
        return lumSum > 0ull;
    }

    bool ReadbackTextureRGBA8(RHI::RHIDevice& device,
                              const RHI::RHITexture& tex,
                              RHI::RHIResourceLayout currentLayout,
                              uint32_t width,
                              uint32_t height,
                              std::vector<uint8_t>& outBytes) {
        if (!tex.IsValid() || !device.WaitIdle()) return false;
        const auto& memAlign = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment;
        const uint32_t align = std::max<uint32_t>(256u, memAlign.uploadBufferTextureRow);
        const uint32_t rowBytes = width * 4u;
        const uint32_t rowPitch = (rowBytes + align - 1u) & ~(align - 1u);
        const uint32_t sliceAlign = std::max<uint32_t>(512u, memAlign.uploadBufferTextureSlice);
        const uint32_t slicePitch = (rowPitch * height + sliceAlign - 1u) & ~(sliceAlign - 1u);

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc bd{};
        bd.Size = slicePitch;
        bd.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        bd.DebugName = "M29BMultiQueueRB";
        if (!rb.Init(bd)) return false;

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin() || !cmd.KeepAlive(tex.AcquireLease()) || !cmd.KeepAlive(rb.AcquireLease())) {
            return false;
        }
        if (currentLayout != RHI::RHIResourceLayout::CopySource) {
            RHI::RHIBarrierGroup b;
            b.AddTexture(RHI::RHITextureBarrier{
                tex.GetNative(), currentLayout, RHI::RHIResourceLayout::CopySource,
                RHI::RHISubresourceRange{ 0u, 1u, 0u, 1u }
            });
            cmd.PipelineBarrier(b);
        }
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = slicePitch;
        nri::TextureRegionDesc region{};
        region.width = static_cast<uint16_t>(width);
        region.height = static_cast<uint16_t>(height);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return false;
        outBytes.clear();
        outBytes.reserve(static_cast<size_t>(rowBytes) * height);
        for (uint32_t y = 0; y < height; ++y) {
            const uint8_t* src = mapped + static_cast<size_t>(y) * rowPitch;
            outBytes.insert(outBytes.end(), src, src + rowBytes);
        }
        rb.Unmap();
        return true;
    }

    std::shared_ptr<RHI::RHIMesh> BuildPlaneMesh() {
        auto mesh = std::make_shared<RHI::RHIMesh>();
        std::vector<RHI::RHIVertex3D> verts(4);
        verts[0].Position = { -10.0f, -1.5f,  10.0f };
        verts[1].Position = {  10.0f, -1.5f,  10.0f };
        verts[2].Position = {  10.0f, -1.5f, -10.0f };
        verts[3].Position = { -10.0f, -1.5f, -10.0f };
        for (auto& v : verts) {
            v.Normal = { 0.0f, 1.0f, 0.0f };
            v.Color = { 0.78f, 0.78f, 0.80f, 1.0f };
        }
        if (!mesh->Init(verts, { 0u, 1u, 2u, 0u, 2u, 3u }, "M29B_PlaneMesh")) {
            return nullptr;
        }
        return mesh;
    }

    std::shared_ptr<RHI::RHIMesh> BuildBoxMesh() {
        auto mesh = std::make_shared<RHI::RHIMesh>();
        std::vector<RHI::RHIVertex3D> verts(8);
        const glm::vec3 pos[8] = {
            {-0.8f, -0.8f,  0.8f}, { 0.8f, -0.8f,  0.8f}, { 0.8f,  0.8f,  0.8f}, {-0.8f,  0.8f,  0.8f},
            {-0.8f, -0.8f, -0.8f}, { 0.8f, -0.8f, -0.8f}, { 0.8f,  0.8f, -0.8f}, {-0.8f,  0.8f, -0.8f}
        };
        for (size_t i = 0; i < 8; ++i) {
            verts[i].Position = pos[i];
            verts[i].Normal = glm::normalize(pos[i]);
            verts[i].Color = { 0.90f, 0.55f, 0.30f, 1.0f };
        }
        const std::vector<uint32_t> indices = {
            0,1,2, 0,2,3, 1,5,6, 1,6,2, 5,4,7, 5,7,6,
            4,0,3, 4,3,7, 3,2,6, 3,6,7, 4,5,1, 4,1,0
        };
        if (!mesh->Init(verts, indices, "M29B_BoxMesh")) {
            return nullptr;
        }
        return mesh;
    }

    KiteMeshSource MakeDenseWaveGridMesh(uint32_t gridN) {
        KiteMeshSource src{};
        src.Name = "M29B_AsyncCopyGrid";
        const uint32_t stride = gridN + 1u;
        const size_t vCount = static_cast<size_t>(stride) * stride;
        src.Vertices.resize(vCount);
        src.Normals.resize(vCount);
        src.UVs.resize(vCount);
        constexpr float kExtent = 12.0f;
        for (uint32_t z = 0u; z <= gridN; ++z) {
            const float v = static_cast<float>(z) / static_cast<float>(gridN);
            const float wz = (v - 0.5f) * kExtent;
            for (uint32_t x = 0u; x <= gridN; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(gridN);
                const float wx = (u - 0.5f) * kExtent;
                const float wy = 0.5f * std::sin(wx) * std::cos(wz);
                const size_t idx = static_cast<size_t>(z) * stride + x;
                src.Vertices[idx] = { wx, wy, wz };
                src.Normals[idx] = { 0.0f, 1.0f, 0.0f };
                src.UVs[idx] = { u * 4.0f, v * 4.0f };
            }
        }
        src.Indices.reserve(static_cast<size_t>(gridN) * gridN * 6ull);
        for (uint32_t z = 0u; z < gridN; ++z) {
            for (uint32_t x = 0u; x < gridN; ++x) {
                const uint32_t i00 = z * stride + x;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + stride;
                const uint32_t i11 = i01 + 1u;
                src.Indices.push_back(i00); src.Indices.push_back(i01); src.Indices.push_back(i10);
                src.Indices.push_back(i10); src.Indices.push_back(i01); src.Indices.push_back(i11);
            }
        }
        return src;
    }

    // Subtest 1: Hardware Multi-Queue + AsyncCompute Overlap Parity (C29B-07)
    bool TestSubtest1_MultiQueueAsyncComputeParity(RHI::RHIDevice& device, const char* label) {
        bool ok = true;
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();

        ok &= Check(device.HasHardwareComputeQueue(), std::string(label) + ": HasHardwareComputeQueue() must be true");
        ok &= Check(device.HasHardwareCopyQueue(), std::string(label) + ": HasHardwareCopyQueue() must be true");

        auto& svc = RenderService::Get();
        ok &= Check(svc.Init(), std::string(label) + ": RenderService::Init must succeed");
        if (!ok) return false;
        struct SvcGuard {
            RenderService& S; RHI::RHIDevice& D;
            ~SvcGuard() { D.WaitIdle(); S.Shutdown(); }
        } svcGuard{ svc, device };

        Scene scene;
        auto plane = BuildPlaneMesh();
        auto box = BuildBoxMesh();
        RHI::RHIMaterialDesc md{};
        md.Name = "M29B_MQMat";
        md.ShadingModel = RHI::RHIShadingModel::SolidColor;
        md.BaseColor = { 0.85f, 0.65f, 0.45f, 1.0f };
        md.Roughness = 0.4f;
        auto mat = std::make_shared<RHI::RHIMaterial>(md);

        {
            Entity eFloor = scene.CreateEntity("Floor");
            auto& mc = scene.GetRegistry().emplace<MeshInstance3D>(static_cast<entt::entity>(eFloor));
            mc.RHIMeshAsset = plane;
            mc.RHIMaterialAsset = mat;
        }
        {
            Entity eBox = scene.CreateEntity("Box");
            const entt::entity ent = static_cast<entt::entity>(eBox);
            auto& mc = scene.GetRegistry().emplace<MeshInstance3D>(ent);
            mc.RHIMeshAsset = box;
            mc.RHIMaterialAsset = mat;
            scene.GetRegistry().get<TransformComponent>(ent).Translation = { 0.0f, -0.5f, -3.5f };
            scene.MarkTransformDirty(ent);
        }
        for (int i = 0; i < 8; ++i) {
            Entity eLight = scene.CreateEntity("PtLight_" + std::to_string(i));
            const entt::entity ent = static_cast<entt::entity>(eLight);
            auto& pt = scene.GetRegistry().emplace<PointLightComponent>(ent);
            pt.Color = { (i & 1) ? 1.0f : 0.4f, (i & 2) ? 0.9f : 0.5f, 0.95f };
            pt.Intensity = 4.0f;
            pt.Radius = 8.0f;
            scene.GetRegistry().get<TransformComponent>(ent).Translation = {
                static_cast<float>(i - 4) * 1.2f, 0.6f, -3.5f
            };
            scene.MarkTransformDirty(ent);
        }
        Entity sun = scene.CreateEntity("Sun");
        auto& dl = scene.GetRegistry().emplace<DirectionalLightComponent>(static_cast<entt::entity>(sun));
        dl.Intensity = 2.5f;
        dl.CastShadows = true;
        scene.UpdateWorldTransforms();

        PerspectiveCamera cam;
        cam.SetPosition({ 0.0f, 1.2f, 2.5f });
        cam.SetPerspective(60.0f, 512.0f / 288.0f, 0.1f, 80.0f);

        RenderWorld world{};
        ExtractRenderWorldInto(scene, world, {});

        constexpr uint32_t W = 512u, H = 288u;
        RHI::RHITexture colSingle, depSingle, colAsync, depAsync;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(W, H, RHI::RHITextureFormat::RGBA8_UNORM, "M29B_MQCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
        auto depDesc = RHI::RHITextureDesc::DepthStencil2D(W, H, RHI::RHITextureFormat::D32_FLOAT, "M29B_MQDep");
        ok &= Check(colSingle.Init(colDesc) && depSingle.Init(depDesc) && colAsync.Init(colDesc) && depAsync.Init(depDesc),
                    "Multi-queue parity target init failed");
        if (!ok) return false;

        ViewRequest req{};
        req.Kind = RenderViewKind::Main;
        req.Width = W;
        req.Height = H;
        req.Camera = cam;
        req.CameraCut = true;
        req.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        req.Settings.EnableClusteredLighting = true;
        req.Settings.EnableGTAO = true;
        req.Settings.EnableVolumetricFog = true;
        req.Settings.FogTemporalWeight = 0.0f;
        req.Settings.EnableShadows = true;
        req.Settings.EnableVirtualShadowMaps = false;
        req.Settings.EnableToneMapping = true;
        req.Settings.EnableSkybox = false;

        // Baseline: single-queue Graphics
        req.Settings.EnableAsyncCompute = false;
        req.ColorTarget = &colSingle;
        req.DepthTarget = &depSingle;
        req.ViewInstanceKey = 0x29BD101ull;
        const auto resSingle = svc.RenderView(world, req);
        ok &= Check(resSingle.Success, std::string(label) + " Subtest1 single-queue RenderView failed: " + resSingle.ErrorMessage);
        const auto singleBatches = svc.GetSceneRendererForTest()->GetLastAsyncComputeBatchCount();

        // Multi-queue: Graphics + hardware AsyncCompute
        req.Settings.EnableAsyncCompute = true;
        req.ColorTarget = &colAsync;
        req.DepthTarget = &depAsync;
        req.ViewInstanceKey = 0x29BD102ull;
        const auto resAsync = svc.RenderView(world, req);
        ok &= Check(resAsync.Success, std::string(label) + " Subtest1 multi-queue RenderView failed: " + resAsync.ErrorMessage);
        const auto asyncBatches = svc.GetSceneRendererForTest()->GetLastAsyncComputeBatchCount();
        const auto crossWaits = svc.GetSceneRendererForTest()->GetLastCrossQueueFenceWaits();

        ok &= Check(singleBatches == 0u, std::string(label) + " Subtest1 expected 0 AsyncCompute batches when disabled");
        ok &= Check(asyncBatches > 0u && crossWaits > 0u,
                    std::string(label) + " Subtest1 expected >0 AsyncCompute batches & CrossQueueFenceWaits (got batches=" +
                    std::to_string(asyncBatches) + ", waits=" + std::to_string(crossWaits) + ")");

        std::vector<uint8_t> pxSingle, pxAsync;
        ok &= Check(ReadbackTextureRGBA8(device, colSingle, RHI::RHIResourceLayout::ShaderResource, W, H, pxSingle) &&
                    ReadbackTextureRGBA8(device, colAsync, RHI::RHIResourceLayout::ShaderResource, W, H, pxAsync),
                    std::string(label) + " Subtest1 RGBA8 readback failed");
        const double psnr = ComputePSNRRGBA8(pxSingle, pxAsync);
        ok &= Check(HasNonBlackPixels(pxAsync), std::string(label) + " Subtest1 rendered image must be non-black");
        ok &= Check(psnr >= 40.0, std::string(label) + " Subtest1 single vs multi-queue PSNR=" + std::to_string(psnr) + " dB < 40 dB");
        ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore, std::string(label) + " Subtest1 must record 0 NRI errors");

        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label
                  << " Subtest 1 (AsyncCompute batches=" << asyncBatches << ", crossWaits=" << crossWaits
                  << ", PSNR=" << psnr << " dB)\n";
        return ok;
    }

    // Subtest 2: Clustered 256-512 Lights + Clustered VolumetricFog + Rotated 12-tap Poisson CSM Parity (C29B-07)
    bool TestSubtest2_ClusteredFogAndPoissonCSMParity(RHI::RHIDevice& device, const char* label, uint32_t stressFrames) {
        bool ok = true;
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();

        auto& svc = RenderService::Get();
        ok &= Check(svc.Init(), std::string(label) + ": RenderService::Init must succeed");
        if (!ok) return false;
        struct SvcGuard {
            RenderService& S; RHI::RHIDevice& D;
            ~SvcGuard() { D.WaitIdle(); S.Shutdown(); }
        } svcGuard{ svc, device };

        const uint32_t lightCount = (stressFrames >= 500u) ? 512u : 256u;
        Scene scene;
        auto plane = BuildPlaneMesh();
        auto box = BuildBoxMesh();
        RHI::RHIMaterialDesc md{};
        md.Name = "M29B_CLMat";
        md.ShadingModel = RHI::RHIShadingModel::SolidColor;
        md.BaseColor = { 0.8f, 0.8f, 0.85f, 1.0f };
        md.Roughness = 0.5f;
        auto mat = std::make_shared<RHI::RHIMaterial>(md);

        {
            Entity eFloor = scene.CreateEntity("Floor");
            auto& mc = scene.GetRegistry().emplace<MeshInstance3D>(static_cast<entt::entity>(eFloor));
            mc.RHIMeshAsset = plane;
            mc.RHIMaterialAsset = mat;
        }
        {
            Entity eBox = scene.CreateEntity("ShadowCaster");
            const entt::entity ent = static_cast<entt::entity>(eBox);
            auto& mc = scene.GetRegistry().emplace<MeshInstance3D>(ent);
            mc.RHIMeshAsset = box;
            mc.RHIMaterialAsset = mat;
            scene.GetRegistry().get<TransformComponent>(ent).Translation = { 0.0f, -0.5f, -3.5f };
            scene.MarkTransformDirty(ent);
        }
        for (uint32_t i = 0; i < lightCount; ++i) {
            Entity e = scene.CreateEntity("L_" + std::to_string(i));
            const entt::entity ent = static_cast<entt::entity>(e);
            auto& pt = scene.GetRegistry().emplace<PointLightComponent>(ent);
            pt.Color = {
                0.35f + 0.65f * static_cast<float>((i * 37u) % 10u) / 9.0f,
                0.35f + 0.65f * static_cast<float>((i * 53u) % 10u) / 9.0f,
                0.35f + 0.65f * static_cast<float>((i * 71u) % 10u) / 9.0f
            };
            pt.Intensity = 2.0f;
            pt.Radius = 6.0f;
            const float gx = static_cast<float>(i % 16u) - 7.5f;
            const float gz = static_cast<float>((i / 16u) % 16u) - 10.5f;
            scene.GetRegistry().get<TransformComponent>(ent).Translation = { gx * 0.9f, 0.5f, gz * 0.8f };
            scene.MarkTransformDirty(ent);
        }
        Entity sun = scene.CreateEntity("Sun");
        auto& dl = scene.GetRegistry().emplace<DirectionalLightComponent>(static_cast<entt::entity>(sun));
        dl.Intensity = 3.0f;
        dl.CastShadows = true;
        scene.UpdateWorldTransforms();

        PerspectiveCamera cam;
        cam.SetPosition({ 0.0f, 1.5f, 3.0f });
        cam.SetPerspective(60.0f, 512.0f / 288.0f, 0.1f, 80.0f);

        RenderWorld world{};
        ExtractRenderWorldInto(scene, world, {});

        constexpr uint32_t W = 512u, H = 288u;
        RHI::RHITexture colRef, depRef, colMQ, depMQ;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(W, H, RHI::RHITextureFormat::RGBA8_UNORM, "M29B_CLCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
        auto depDesc = RHI::RHITextureDesc::DepthStencil2D(W, H, RHI::RHITextureFormat::D32_FLOAT, "M29B_CLDep");
        ok &= Check(colRef.Init(colDesc) && depRef.Init(depDesc) && colMQ.Init(colDesc) && depMQ.Init(depDesc),
                    "Subtest2 target init failed");
        if (!ok) return false;

        ViewRequest req{};
        req.Kind = RenderViewKind::Main;
        req.Width = W;
        req.Height = H;
        req.Camera = cam;
        req.CameraCut = true;
        req.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        req.Settings.EnableClusteredLighting = true;
        req.Settings.EnableVolumetricFog = true;
        req.Settings.FogDensity = 0.04f;
        req.Settings.FogTemporalWeight = 0.0f;
        req.Settings.EnableShadows = true;
        req.Settings.EnableVirtualShadowMaps = false;
        req.Settings.ForceM23Shadows = true;
        req.Settings.EnableToneMapping = true;
        req.Settings.EnableSkybox = false;

        req.Settings.EnableAsyncCompute = false;
        req.ColorTarget = &colRef;
        req.DepthTarget = &depRef;
        req.ViewInstanceKey = 0x29BD201ull;
        ok &= Check(svc.RenderView(world, req).Success, std::string(label) + " Subtest2 single-queue render failed");

        const auto t0 = std::chrono::steady_clock::now();
        req.Settings.EnableAsyncCompute = true;
        req.ColorTarget = &colMQ;
        req.DepthTarget = &depMQ;
        req.ViewInstanceKey = 0x29BD202ull;
        ok &= Check(svc.RenderView(world, req).Success, std::string(label) + " Subtest2 multi-queue render failed");
        ok &= Check(device.WaitIdle(), "Subtest2 WaitIdle failed");
        const double msMQ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

        std::vector<uint8_t> pxRef, pxMQ;
        ok &= Check(ReadbackTextureRGBA8(device, colRef, RHI::RHIResourceLayout::ShaderResource, W, H, pxRef) &&
                    ReadbackTextureRGBA8(device, colMQ, RHI::RHIResourceLayout::ShaderResource, W, H, pxMQ),
                    std::string(label) + " Subtest2 readback failed");
        const double psnr = ComputePSNRRGBA8(pxRef, pxMQ);
        ok &= Check(HasNonBlackPixels(pxMQ), std::string(label) + " Subtest2 image must be non-black");
        ok &= Check(psnr >= 40.0, std::string(label) + " Subtest2 PSNR=" + std::to_string(psnr) + " dB < 40 dB");
        ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore, std::string(label) + " Subtest2 must record 0 NRI errors");

        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label
                  << " Subtest 2 (lights=" << lightCount << ", frameWallMs=" << msMQ
                  << ", PSNR=" << psnr << " dB)\n";
        return ok;
    }

    // Subtest 3: AsyncCopy DMA Streaming Parity (C29B-08)
    bool TestSubtest3_AsyncCopyStreamingParity(RHI::RHIDevice& device, const char* label) {
        bool ok = true;
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();

        if (!JobSystem::IsInitialized()) {
            JobSystem::Init(8u);
        }

        const std::filesystem::path workDir = std::filesystem::temp_directory_path() / "kite_m29b_asynccopy_test";
        std::error_code ec;
        std::filesystem::remove_all(workDir, ec);
        std::filesystem::create_directories(workDir, ec);
        struct CleanupGuard {
            std::filesystem::path Dir;
            ~CleanupGuard() {
                std::error_code cEc;
                std::filesystem::remove_all(Dir, cEc);
            }
        } cleanupGuard{ workDir };

        const KiteMeshSource gridSrc = MakeDenseWaveGridMesh(64u);
        StaticClusterDAGData dag{};
        VirtualGeometryPageData vpag{};
        std::vector<uint8_t> kitebinBytes;
        VirtualGeometryPageProfile smallProf{};
        smallProf.TargetPageBytes = 8192u;
        smallProf.MaxPageBytes = 16384u;
        smallProf.CompressStreamingPages = true;
        smallProf.AllowSmallTestPageBudget = true;
        ok &= Check(AssetSerializer::SerializeKiteBinaryWithDerived(
                        gridSrc, kitebinBytes, SHA256Digest{},
                        StaticMeshLODProfile{}, true,
                        StaticMeshletProfile{}, true,
                        {}, nullptr, nullptr,
                        StaticClusterDAGProfile{}, true, &dag,
                        smallProf, true, &vpag),
                    std::string(label) + " Subtest3: SerializeKiteBinaryWithDerived failed");
        const std::filesystem::path assetPath = workDir / "asynccopy_grid.kitebin";
        {
            std::ofstream ofs(assetPath, std::ios::binary | std::ios::trunc);
            ok &= Check(ofs.is_open(), "Open asynccopy_grid.kitebin failed");
            if (ofs.is_open()) {
                ofs.write(reinterpret_cast<const char*>(kitebinBytes.data()), static_cast<std::streamsize>(kitebinBytes.size()));
            }
        }
        if (!ok) return false;

        VirtualGeometryStreamer streamer;
        VirtualGeometryStreamerDesc sDesc{};
        sDesc.PoolDesc.PoolBudgetBytes = 8ull * 1024ull * 1024ull;
        sDesc.MaxPageRequestsPerFrame = 256u;
        sDesc.ReadbackRingSlots = 3u;
        sDesc.MaxInFlightIOJobs = 8u;
        sDesc.MaxPageUploadsPerFrame = 4u;
        sDesc.UseAsyncCopyQueue = true;
        ok &= Check(streamer.Init(sDesc), std::string(label) + " Subtest3 streamer Init: " + streamer.GetDiagnostic());
        if (!ok) return false;
        struct StreamerGuard {
            VirtualGeometryStreamer& S; RHI::RHIDevice& D;
            ~StreamerGuard() { D.WaitIdle(); S.Shutdown(); }
        } streamerGuard{ streamer, device };

        uint32_t assetID = 0u;
        std::string regErr;
        ok &= Check(streamer.RegisterStreamingAsset(assetPath, assetID, &regErr) && assetID != 0u,
                    std::string(label) + " Subtest3 RegisterStreamingAsset failed: " + regErr);

        const uint32_t totalPages = vpag.Directory.PageCount();
        const uint64_t drainsBefore = device.GetQueueDrainCount();
        std::array<RHI::RHICompletionToken, 3> ringTokens{};
        bool converged = false;

        for (uint32_t frame = 0u; frame < 64u; ++frame) {
            if (ringTokens[frame % 3u]) {
                device.WaitForCompletion(ringTokens[frame % 3u], 5000u);
            }
            if (streamer.GetStats().InFlightIOJobCount > 0u) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            ok &= Check(streamer.PollAndDispatchPageLoads(), "PollAndDispatchPageLoads failed");
            RHI::RHICommandBuffer cmd;
            ok &= Check(cmd.Init() && cmd.Begin(), "Subtest3 cmd begin failed");
            ok &= Check(streamer.RecordClearPageRequests(cmd, frame), "RecordClearPageRequests failed");
            std::vector<GPUPageRequestRecord> batchReq;
            for (uint32_t p = vpag.Directory.RootPageCount; p < totalPages; ++p) {
                if (!streamer.IsPageResident(assetID, p)) {
                    batchReq.push_back({ assetID, p, 1000u + (totalPages - p) * 10u, frame });
                }
            }
            if (!batchReq.empty()) {
                ok &= Check(streamer.RecordSyntheticPageRequestsForTest(cmd, batchReq, frame), "Synthetic requests failed");
            }
            ok &= Check(streamer.RecordCompactAndReadbackPageRequests(cmd, frame), "RecordCompactAndReadbackPageRequests failed");
            ok &= Check(streamer.RecordPendingPageUploads(cmd), "RecordPendingPageUploads failed");
            ok &= Check(cmd.End() && cmd.Submit(), "Subtest3 cmd End/Submit failed");
            const RHI::RHICompletionToken tok = device.GetLastSubmittedToken();
            streamer.StampFrameCompletion(tok);
            ringTokens[frame % 3u] = tok;
            if (streamer.GetResidentPageCount() == totalPages) {
                converged = true;
                break;
            }
        }
        const uint64_t drainsDuring = device.GetQueueDrainCount();
        ok &= Check(device.WaitIdle(), "Subtest3 WaitIdle failed");
        const auto stats = streamer.GetStats();
        ok &= Check(converged, std::string(label) + " Subtest3 failed to converge " + std::to_string(totalPages) + " pages");
        ok &= Check(stats.TotalAsyncCopySubmissions > 0ull,
                    std::string(label) + " Subtest3 expected TotalAsyncCopySubmissions > 0 (got " +
                    std::to_string(stats.TotalAsyncCopySubmissions) + ")");
        ok &= Check(drainsDuring == drainsBefore, std::string(label) + " Subtest3 expected 0 queue drains during streaming");
        ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore, std::string(label) + " Subtest3 must record 0 NRI errors");

        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label
                  << " Subtest 3 (pages=" << totalPages << ", asyncCopySubs=" << stats.TotalAsyncCopySubmissions << ")\n";
        return ok;
    }

    // Subtest 4: RenderWorker True Thread Ownership & 60/500-Frame Stress (C29B-09)
    bool TestSubtest4_RenderWorkerOwnershipStress(RHI::RHIType backend, const char* label, uint32_t stressFrames) {
        bool ok = true;
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();

        Scene scene;
        auto box = BuildBoxMesh();
        RHI::RHIMaterialDesc md{};
        md.Name = "M29B_WorkerMat";
        md.ShadingModel = RHI::RHIShadingModel::SolidColor;
        md.BaseColor = { 0.35f, 0.75f, 0.90f, 1.0f };
        md.Roughness = 0.45f;
        auto mat = std::make_shared<RHI::RHIMaterial>(md);
        {
            Entity eBox = scene.CreateEntity("WorkerBox");
            const entt::entity ent = static_cast<entt::entity>(eBox);
            auto& mc = scene.GetRegistry().emplace<MeshInstance3D>(ent);
            mc.RHIMeshAsset = box;
            mc.RHIMaterialAsset = mat;
            scene.GetRegistry().get<TransformComponent>(ent).Translation = { 0.0f, 0.0f, -3.0f };
            scene.MarkTransformDirty(ent);
        }
        Entity sun = scene.CreateEntity("WorkerSun");
        scene.GetRegistry().emplace<DirectionalLightComponent>(static_cast<entt::entity>(sun)).Intensity = 2.0f;
        scene.UpdateWorldTransforms();

        PerspectiveCamera cam;
        cam.SetPosition({ 0.0f, 0.0f, 1.0f });
        cam.SetPerspective(60.0f, 16.0f / 9.0f, 0.1f, 50.0f);

        RenderWorkerConfig wcfg{};
        wcfg.Device.PreferredBackend = backend;
        wcfg.Device.AllowFallback = false;
        wcfg.Device.Headless = true;
        wcfg.Device.EnableValidation = true;
        wcfg.Device.ProbeTransientAliasingOnInit = false;
        wcfg.QueueCapacity = 3u;
        wcfg.InitializeDevice = true;

        RenderWorker worker;
        if (!worker.Start(wcfg)) {
            std::cerr << "[FAIL] " << label << " Subtest4 RenderWorker::Start failed\n";
            return false;
        }
        struct WorkerGuard {
            RenderWorker& W;
            ~WorkerGuard() {
                W.Stop();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) RHI::RHIShaderCompiler::Get().Shutdown();
                if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) JobSystem::Shutdown();
            }
        } guard{ worker };

        // Wait until worker finishes RHIDevice + RenderService initialization and enters Running
        const auto waitStart = std::chrono::steady_clock::now();
        while (worker.GetState() == RenderWorkerState::Starting) {
            if (std::chrono::steady_clock::now() - waitStart > std::chrono::seconds(30)) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        ok &= Check(worker.GetState() == RenderWorkerState::Running,
                    std::string(label) + " Subtest4 worker must reach Running state (err=" + worker.GetLastError() + ")");

        bool supportsOwnership = false;
        bool workerIsOwner = false;
        bool mainIsNotOwner = !RHI::RHIDevice::Get().IsOwnerThread();
        const bool marshalOk = worker.MarshalToOwnerThread([&] {
            auto& dev = RHI::RHIDevice::Get();
            supportsOwnership = dev.GetCapabilities().SupportsRenderWorkerOwnership;
            workerIsOwner = dev.IsOwnerThread();
        });
        ok &= Check(marshalOk, std::string(label) + " Subtest4 MarshalToOwnerThread must succeed");
        ok &= Check(supportsOwnership && workerIsOwner && mainIsNotOwner,
                    std::string(label) + " Subtest4 must report SupportsRenderWorkerOwnership=true on worker owner thread");

        uint32_t submitted = 0u;
        uint32_t completed = 0u;
        uint32_t succeeded = 0u;
        uint32_t inFlight = 0u;
        const auto loopStart = std::chrono::steady_clock::now();

        while (completed < stressFrames) {
            if (std::chrono::steady_clock::now() - loopStart > std::chrono::seconds(90)) {
                ok &= Check(false, std::string(label) + " Subtest4 timed out waiting for worker frames");
                break;
            }
            RenderWorkerResult res{};
            while (worker.Poll(res)) {
                ++completed;
                if (res.Result.Success) ++succeeded;
                if (inFlight > 0u) --inFlight;
            }
            if (submitted < stressFrames && inFlight < wcfg.QueueCapacity) {
                RenderWorkerFrame wf{};
                (void)worker.AcquireRecycledWorld(wf.World);
                ExtractRenderWorldInto(scene, wf.World, {});
                wf.Request.Kind = RenderViewKind::Main;
                wf.Request.Width = 256u;
                wf.Request.Height = 144u;
                wf.Request.Camera = cam;
                wf.Request.CameraCut = (submitted == 0u);
                wf.Request.ViewInstanceKey = 0x29BD400ull;
                wf.Request.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
                wf.Request.Settings.EnableShadows = false;
                wf.Request.Settings.EnableSkybox = false;
                wf.Request.Settings.EnableToneMapping = true;
                wf.RequestId = static_cast<uint64_t>(submitted) + 1ull;
                if (worker.Submit(std::move(wf))) {
                    ++submitted;
                    ++inFlight;
                }
            } else if (completed < stressFrames) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }

        worker.Stop();
        ok &= Check(completed == stressFrames && succeeded == stressFrames,
                    std::string(label) + " Subtest4 expected " + std::to_string(stressFrames) +
                    " succeeded frames (completed=" + std::to_string(completed) +
                    ", succeeded=" + std::to_string(succeeded) + ")");
        ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore,
                    std::string(label) + " Subtest4 RenderWorker stress must produce 0 NRI errors");

        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label
                  << " Subtest 4 (frames=" << succeeded << "/" << stressFrames << ", ownership=" << (supportsOwnership ? 1 : 0) << ")\n";
        return ok;
    }

    // Subtest 5: Cold enkiTS Async PSO Compilation & Fallback Swap (C29B-10)
    bool TestSubtest5_AsyncPSOFallbackAndSwap(RHI::RHIDevice& device, const char* label) {
        bool ok = true;
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();

        if (!JobSystem::IsInitialized()) {
            JobSystem::Init(8u);
        }
        auto& compiler = RHI::RHIShaderCompiler::Get();
        if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) {
            return Check(false, std::string(label) + " Subtest5 shader compiler init failed");
        }

        const RHI::RHIShaderFormat fmt = (device.GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;

        auto compileStr = [&](const char* src, const char* entry, RHI::RHIShaderStage stage, RHI::RHIShaderBytecode& out) -> bool {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = src;
            cd.SourcePath = "M29B_AsyncPSO_Test.hlsl";
            cd.EntryPoint = entry;
            cd.Stage = stage;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            const auto res = compiler.Compile(cd);
            if (!res.Success || !res.Bytecode.IsValid()) {
                std::cerr << "[ERR] Shader compile (" << entry << "): " << res.ErrorMessage << "\n";
                return false;
            }
            out = res.Bytecode;
            return true;
        };

        const char* kComputeSrc = R"(
            [numthreads(4, 4, 1)]
            void CSWarm(uint3 id : SV_DispatchThreadID) {}
            [numthreads(8, 8, 1)]
            void CSCold(uint3 id : SV_DispatchThreadID) {}
        )";
        const char* kGfxSrc = R"(
            struct VSOut { float4 pos : SV_Position; };
            VSOut VSMain(uint vid : SV_VertexID) {
                VSOut o;
                float2 p = float2((vid << 1) & 2, vid & 2);
                o.pos = float4(p * 2.0f - 1.0f, 0.0f, 1.0f);
                return o;
            }
            float4 PSWarm() : SV_Target { return float4(0.1f, 0.2f, 0.3f, 1.0f); }
            float4 PSCold() : SV_Target { return float4(0.4f, 0.5f, 0.6f, 1.0f); }
        )";

        RHI::RHIShaderBytecode csWarmBC, csColdBC, vsBC, psWarmBC, psColdBC;
        ok &= Check(compileStr(kComputeSrc, "CSWarm", RHI::RHIShaderStage::Compute, csWarmBC) &&
                    compileStr(kComputeSrc, "CSCold", RHI::RHIShaderStage::Compute, csColdBC) &&
                    compileStr(kGfxSrc, "VSMain", RHI::RHIShaderStage::Vertex, vsBC) &&
                    compileStr(kGfxSrc, "PSWarm", RHI::RHIShaderStage::Fragment, psWarmBC) &&
                    compileStr(kGfxSrc, "PSCold", RHI::RHIShaderStage::Fragment, psColdBC),
                    std::string(label) + " Subtest5 shader compiles must succeed");
        if (!ok) return false;

        RHI::RHIPipelineLayout computeLayout, gfxLayout;
        {
            nri::PipelineLayoutDesc pl{};
            pl.shaderStages = nri::StageBits::COMPUTE_SHADER;
            ok &= Check(computeLayout.Init(pl), "Compute empty layout init");
        }
        {
            nri::PipelineLayoutDesc pl{};
            pl.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
            ok &= Check(gfxLayout.Init(pl), "Gfx empty layout init");
        }
        if (!ok) return false;

        auto& psoCache = RHI::RHIPipelineCache::Get();
        RHI::RHIComputePipelineDesc csWarmDesc{};
        csWarmDesc.Layout = &computeLayout;
        csWarmDesc.ComputeShader = csWarmBC;
        nri::Pipeline* csFallback = psoCache.GetOrCreateComputePipeline(csWarmDesc);

        RHI::RHIGraphicsPipelineDesc gfxWarmDesc{};
        gfxWarmDesc.Layout = &gfxLayout;
        gfxWarmDesc.Shaders = { vsBC, psWarmBC };
        gfxWarmDesc.Rasterizer.CullMode = nri::CullMode::NONE;
        gfxWarmDesc.DepthStencil.DepthTestEnable = false;
        gfxWarmDesc.DepthStencil.DepthWriteEnable = false;
        gfxWarmDesc.ColorAttachmentFormats = { nri::Format::RGBA8_UNORM };
        gfxWarmDesc.ColorAttachments = { RHI::RHIBlendAttachmentDesc::Opaque() };
        nri::Pipeline* gfxFallback = psoCache.GetOrCreateGraphicsPipeline(gfxWarmDesc);
        ok &= Check(csFallback != nullptr && gfxFallback != nullptr, "Fallback PSO creation must succeed");
        if (!ok) return false;

        const auto statsBefore = psoCache.GetAsyncStats();

        RHI::RHIComputePipelineDesc csColdDesc = csWarmDesc;
        csColdDesc.ComputeShader = csColdBC;
        RHI::RHIGraphicsPipelineDesc gfxColdDesc = gfxWarmDesc;
        gfxColdDesc.Shaders = { vsBC, psColdBC };

        // Cold request must return fallback immediately without blocking
        nri::Pipeline* csFirst = psoCache.TryGetOrCreateComputePipelineAsync(csColdDesc, csFallback);
        nri::Pipeline* gfxFirst = psoCache.TryGetOrCreateGraphicsPipelineAsync(gfxColdDesc, gfxFallback);
        ok &= Check(csFirst == csFallback && gfxFirst == gfxFallback,
                    std::string(label) + " Subtest5 cold async request must return fallback immediately");

        psoCache.WaitForAsyncPipelines();
        (void)psoCache.FlushCompletedAsyncPipelines();

        const auto statsAfter = psoCache.GetAsyncStats();
        nri::Pipeline* csPromoted = psoCache.TryGetOrCreateComputePipelineAsync(csColdDesc, csFallback);
        nri::Pipeline* gfxPromoted = psoCache.TryGetOrCreateGraphicsPipelineAsync(gfxColdDesc, gfxFallback);
        const auto statsFinal = psoCache.GetAsyncStats();

        ok &= Check(csPromoted != nullptr && csPromoted != csFallback,
                    std::string(label) + " Subtest5 promoted compute PSO must replace fallback");
        ok &= Check(gfxPromoted != nullptr && gfxPromoted != gfxFallback,
                    std::string(label) + " Subtest5 promoted graphics PSO must replace fallback");
        ok &= Check(statsAfter.Completed >= statsBefore.Completed + 2ull,
                    std::string(label) + " Subtest5 AsyncStats.Completed must increase by >= 2");
        ok &= Check(statsFinal.CacheHits >= statsAfter.CacheHits + 2ull,
                    std::string(label) + " Subtest5 AsyncStats.CacheHits must increase after promotion");
        ok &= Check(statsFinal.FallbackHits >= statsBefore.FallbackHits + 2ull,
                    std::string(label) + " Subtest5 AsyncStats.FallbackHits must record cold misses");

        // Exercise promoted PSOs in a tiny command buffer to verify valid native execution
        RHI::RHITexture rtTex;
        auto rtDesc = RHI::RHITextureDesc::RenderTarget2D(32u, 32u, RHI::RHITextureFormat::RGBA8_UNORM, "AsyncPSO_RT");
        ok &= Check(rtTex.Init(rtDesc), "AsyncPSO test RT init");
        if (ok) {
            RHI::RHICommandBuffer cmd;
            ok &= Check(cmd.Init() && cmd.Begin(), "AsyncPSO cmd begin");
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, computeLayout);
            cmd.SetPipeline(csPromoted);
            cmd.Dispatch(1u, 1u, 1u);
            cmd.TransitionTexture(rtTex.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ColorAttachment);
            nri::AttachmentDesc att{};
            att.descriptor = rtTex.GetRTV();
            att.loadOp = nri::LoadOp::CLEAR;
            att.storeOp = nri::StoreOp::STORE;
            nri::RenderingDesc rd{};
            rd.colors = &att;
            rd.colorNum = 1u;
            cmd.BeginRendering(rd);
            cmd.SetViewport({ 0.0f, 0.0f, 32.0f, 32.0f, 0.0f, 1.0f });
            cmd.SetScissor({ 0, 0, 32u, 32u });
            cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, gfxLayout);
            cmd.SetPipeline(gfxPromoted);
            cmd.Draw(3u);
            cmd.EndRendering();
            ok &= Check(cmd.End() && cmd.Submit() && device.WaitIdle(), "Promoted async PSO execution failed");
        }
        ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore,
                    std::string(label) + " Subtest5 must record 0 NRI errors");

        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label
                  << " Subtest 5 (AsyncPSO submitted=" << statsFinal.Submitted
                  << ", completed=" << statsFinal.Completed << ")\n";
        return ok;
    }

    // Subtest 6: Dynamic Resolution Scaling (InternalRenderExtent vs OutputDisplayExtent) & DRS Picker (C29B-11)
    bool TestSubtest6_DynamicResolutionScalingAndPicker(RHI::RHIDevice& device, const char* label) {
        bool ok = true;
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();

        // Validate clamping contract [0.50, 1.00]
        {
            uint32_t iw = 0u, ih = 0u;
            bool clampedLow = false, clampedHigh = false, clampedMid = false;
            RHI::RHIViewTargets::ComputeInternalRenderExtent(512u, 288u, 0.20f, iw, ih, &clampedLow);
            ok &= Check(clampedLow && iw == 256u && ih == 144u,
                        std::string(label) + " Subtest6 RenderScale=0.20 must clamp to 256x144");
            RHI::RHIViewTargets::ComputeInternalRenderExtent(512u, 288u, 1.50f, iw, ih, &clampedHigh);
            ok &= Check(clampedHigh && iw == 512u && ih == 288u,
                        std::string(label) + " Subtest6 RenderScale=1.50 must clamp to 512x288");
            RHI::RHIViewTargets::ComputeInternalRenderExtent(512u, 288u, 0.75f, iw, ih, &clampedMid);
            ok &= Check(!clampedMid && iw == 384u && ih == 216u,
                        std::string(label) + " Subtest6 RenderScale=0.75 must resolve to 384x216");
        }

        auto& svc = RenderService::Get();
        ok &= Check(svc.Init(), std::string(label) + ": RenderService::Init must succeed for Subtest6");
        if (!ok) return false;
        struct SvcGuard {
            RenderService& S; RHI::RHIDevice& D;
            ~SvcGuard() { D.WaitIdle(); S.Shutdown(); }
        } svcGuard{ svc, device };

        auto scene = std::make_shared<Scene>();
        auto plane = BuildPlaneMesh();
        auto box = BuildBoxMesh();
        RHI::RHIMaterialDesc mdFloor{}, mdBox{};
        mdFloor.Name = "M29B_DRSFloorMat";
        mdFloor.ShadingModel = RHI::RHIShadingModel::SolidColor;
        mdFloor.BaseColor = { 0.45f, 0.50f, 0.58f, 1.0f };
        mdFloor.Roughness = 0.5f;
        mdBox.Name = "M29B_DRSBoxMat";
        mdBox.ShadingModel = RHI::RHIShadingModel::SolidColor;
        mdBox.BaseColor = { 0.90f, 0.35f, 0.25f, 1.0f };
        mdBox.Roughness = 0.35f;
        auto matFloor = std::make_shared<RHI::RHIMaterial>(mdFloor);
        auto matBox = std::make_shared<RHI::RHIMaterial>(mdBox);

        {
            Entity eFloor = scene->CreateEntity("DRSFloor");
            auto& mc = scene->GetRegistry().emplace<MeshInstance3D>(static_cast<entt::entity>(eFloor));
            mc.RHIMeshAsset = plane;
            mc.RHIMaterialAsset = matFloor;
        }
        uint32_t boxEntityID = 0u;
        {
            Entity eBox = scene->CreateEntity("DRSBox");
            const entt::entity ent = static_cast<entt::entity>(eBox);
            boxEntityID = static_cast<uint32_t>(ent);
            auto& mc = scene->GetRegistry().emplace<MeshInstance3D>(ent);
            mc.RHIMeshAsset = box;
            mc.RHIMaterialAsset = matBox;
            scene->GetRegistry().get<TransformComponent>(ent).Translation = { 0.0f, 0.2f, -2.5f };
            scene->GetRegistry().get<TransformComponent>(ent).Scale = { 1.6f, 1.6f, 1.6f };
            scene->MarkTransformDirty(ent);
        }
        Entity sun = scene->CreateEntity("Sun");
        auto& dl = scene->GetRegistry().emplace<DirectionalLightComponent>(static_cast<entt::entity>(sun));
        dl.Intensity = 2.8f;
        dl.CastShadows = true;
        scene->UpdateWorldTransforms();

        PerspectiveCamera cam;
        cam.SetPerspective(60.0f, 512.0f / 288.0f, 0.1f, 80.0f);
        cam.SetViewMatrix(glm::lookAt(glm::vec3{ 0.0f, 0.6f, 2.2f },
                                      glm::vec3{ 0.0f, 0.2f, -2.5f },
                                      glm::vec3{ 0.0f, 1.0f, 0.0f }),
                          { 0.0f, 0.6f, 2.2f });

        RenderWorld world{};
        ExtractRenderWorldInto(*scene, world, {});

        constexpr uint32_t W = 512u, H = 288u;
        RHI::RHITexture col100, dep100, col075, dep075, col050, dep050;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(W, H, RHI::RHITextureFormat::RGBA8_UNORM, "M29B_DRSCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
        auto depDesc = RHI::RHITextureDesc::DepthStencil2D(W, H, RHI::RHITextureFormat::D32_FLOAT, "M29B_DRSDep");
        ok &= Check(col100.Init(colDesc) && dep100.Init(depDesc) &&
                    col075.Init(colDesc) && dep075.Init(depDesc) &&
                    col050.Init(colDesc) && dep050.Init(depDesc),
                    std::string(label) + " Subtest6 target init failed");
        if (!ok) return false;

        ViewRequest req{};
        req.Kind = RenderViewKind::Main;
        req.Width = W;
        req.Height = H;
        req.Camera = cam;
        req.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        req.Settings.EnableClusteredLighting = true;
        req.Settings.EnableGTAO = true;
        req.Settings.EnableVolumetricFog = true;
        req.Settings.FogTemporalWeight = 0.0f;
        req.Settings.EnableShadows = true;
        req.Settings.EnableVirtualShadowMaps = false;
        req.Settings.EnableToneMapping = true;
        req.Settings.EnableTAA = true;
        req.Settings.EnableAsyncCompute = true;
        req.Settings.EnableSkybox = false;

        // 1. Native 100% baseline (RenderScale = 1.00f)
        req.Settings.RenderScale = 1.00f;
        req.ColorTarget = &col100;
        req.DepthTarget = &dep100;
        for (uint32_t f = 0; f < 3u; ++f) {
            req.CameraCut = (f == 0u);
            ok &= Check(svc.RenderView(world, req).Success, std::string(label) + " Subtest6 100% render failed");
        }
        const auto diag100 = svc.GetLastFrameDiagnostics();
        ok &= Check(diag100.MultiQueueTelemetry.InternalRenderWidth == 512u &&
                    diag100.MultiQueueTelemetry.InternalRenderHeight == 288u &&
                    diag100.MultiQueueTelemetry.OutputDisplayWidth == 512u &&
                    diag100.MultiQueueTelemetry.OutputDisplayHeight == 288u,
                    std::string(label) + " Subtest6 100% extent diagnostic mismatch");

        // 2. DRS 75% (Internal 384x216 -> TAA temporal upscale -> Output 512x288)
        req.Settings.RenderScale = 0.75f;
        req.ColorTarget = &col075;
        req.DepthTarget = &dep075;
        for (uint32_t f = 0; f < 4u; ++f) {
            req.CameraCut = (f == 0u);
            ok &= Check(svc.RenderView(world, req).Success, std::string(label) + " Subtest6 75% render failed");
        }
        const auto diag075 = svc.GetLastFrameDiagnostics();
        ok &= Check(diag075.MultiQueueTelemetry.InternalRenderWidth == 384u &&
                    diag075.MultiQueueTelemetry.InternalRenderHeight == 216u &&
                    diag075.MultiQueueTelemetry.OutputDisplayWidth == 512u &&
                    diag075.MultiQueueTelemetry.OutputDisplayHeight == 288u,
                    std::string(label) + " Subtest6 75% extent diagnostic mismatch");

        // 3. DRS 50% (Internal 256x144 -> TAA temporal upscale -> Output 512x288)
        req.Settings.RenderScale = 0.50f;
        req.ColorTarget = &col050;
        req.DepthTarget = &dep050;
        for (uint32_t f = 0; f < 3u; ++f) {
            req.CameraCut = (f == 0u);
            ok &= Check(svc.RenderView(*scene, req).Success, std::string(label) + " Subtest6 50% scene render failed");
        }
        const auto diag050 = svc.GetLastFrameDiagnostics();
        ok &= Check(diag050.MultiQueueTelemetry.InternalRenderWidth == 256u &&
                    diag050.MultiQueueTelemetry.InternalRenderHeight == 144u &&
                    diag050.MultiQueueTelemetry.OutputDisplayWidth == 512u &&
                    diag050.MultiQueueTelemetry.OutputDisplayHeight == 288u,
                    std::string(label) + " Subtest6 50% extent diagnostic mismatch");

        // 4. Out-of-range clamp check (0.20f -> 0.50f with diagnostic)
        req.Settings.RenderScale = 0.20f;
        req.CameraCut = true;
        const RenderResult resClamped = svc.RenderView(world, req);
        ok &= Check(resClamped.Success, std::string(label) + " Subtest6 clamped render failed");
        ok &= Check(std::abs(resClamped.ResolvedSettings.RenderScale - 0.50f) < 1e-4f,
                    std::string(label) + " Subtest6 expected ResolvedSettings.RenderScale==0.50");
        const auto diagClamped = svc.GetLastFrameDiagnostics();
        const bool hasClampFallback = std::find(diagClamped.Fallbacks.begin(), diagClamped.Fallbacks.end(),
                                                std::string("render_scale_clamped:[0.50,1.00]")) != diagClamped.Fallbacks.end();
        ok &= Check(hasClampFallback && diagClamped.MultiQueueTelemetry.InternalRenderWidth == 256u &&
                    diagClamped.MultiQueueTelemetry.InternalRenderHeight == 144u,
                    std::string(label) + " Subtest6 clamped fallback or internal extent missing");

        std::vector<uint8_t> px100, px075, px050;
        ok &= Check(ReadbackTextureRGBA8(device, col100, RHI::RHIResourceLayout::ShaderResource, W, H, px100) &&
                    ReadbackTextureRGBA8(device, col075, RHI::RHIResourceLayout::ShaderResource, W, H, px075) &&
                    ReadbackTextureRGBA8(device, col050, RHI::RHIResourceLayout::ShaderResource, W, H, px050),
                    std::string(label) + " Subtest6 readback failed");
        const double psnr075 = ComputePSNRRGBA8(px100, px075);
        ok &= Check(HasNonBlackPixels(px075) && HasNonBlackPixels(px050),
                    std::string(label) + " Subtest6 DRS output must be non-black");
        ok &= Check(psnr075 >= 24.0,
                    std::string(label) + " Subtest6 DRS 75% vs 100% PSNR=" + std::to_string(psnr075) + " dB < 24 dB");

        // 5. RHIObjectPicker scaled coordinate mapping + RenderService::PickEntity verification
        const auto* picker = svc.GetSceneRendererForTest()->GetObjectPicker();
        ok &= Check(picker && picker->IsInitialized(), "Subtest6 ObjectPicker must be initialized");
        if (picker && picker->IsInitialized()) {
            RHIObjectPicker localPicker;
            ok &= Check(localPicker.Init(device), "Subtest6 local RHIObjectPicker::Init");
            if (localPicker.IsInitialized()) {
                const uint32_t p100 = localPicker.PickScaled(world, cam, W, H, W / 2u, H / 2u, 1.00f);
                const uint32_t p075 = localPicker.PickScaled(world, cam, W, H, W / 2u, H / 2u, 0.75f);
                const uint32_t p050 = localPicker.PickScaled(world, cam, W, H, W / 2u, H / 2u, 0.50f);
                ok &= Check(p100 == boxEntityID && p075 == boxEntityID && p050 == boxEntityID,
                            std::string(label) + " Subtest6 PickScaled mismatch (p100=" + std::to_string(p100) +
                            ", p075=" + std::to_string(p075) + ", p050=" + std::to_string(p050) +
                            ", expected=" + std::to_string(boxEntityID) + ")");
                localPicker.Shutdown();
            }
            const uint32_t pSvc = svc.PickEntity(scene, cam, W, H, W / 2u, H / 2u);
            ok &= Check(pSvc == boxEntityID,
                        std::string(label) + " Subtest6 RenderService::PickEntity mismatch under DRS");
        }

        ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore,
                    std::string(label) + " Subtest6 must record 0 NRI errors");
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label
                  << " Subtest 6 (DRS 0.75=384x216->512x288 PSNR=" << psnr075
                  << " dB, PickerEntity=" << boxEntityID << ")\n";
        return ok;
    }

    // Subtest 7: GPU Crash Breadcrumbs & Multi-Queue DEVICE_LOST Recovery (C29B-12)
    bool TestSubtest7_GPUBreadcrumbsAndDeviceLostRecovery(RHI::RHIType backend, const char* label) {
        bool ok = true;
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        devDesc.ProbeTransientAliasingOnInit = false;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << label << " unavailable in Subtest7; skipping.\n";
            return true;
        }

        uint64_t epoch1 = 0;
        {
            epoch1 = device.GetEpoch();
            auto& svc = RenderService::Get();
            ok &= Check(svc.Init(), std::string(label) + " Subtest7 Epoch1 RenderService::Init failed");
            if (!ok) {
                device.Shutdown();
                return false;
            }

            {
                struct Epoch1Guard {
                    RHI::RHIDevice& Dev;
                    ~Epoch1Guard() {
                        if (Dev.GetState() != RHI::RHIDeviceState::Lost) {
                            Dev.WaitIdle();
                        }
                        RenderService::Get().Shutdown();
                        RHI::RHIBindlessRegistry::Get().Shutdown();
                        RHI::RHIPipelineCache::Get().Clear();
                        Dev.Shutdown();
                        if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                            RHI::RHIShaderCompiler::Get().Shutdown();
                        }
                        if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                            JobSystem::Shutdown();
                        }
                    }
                } epoch1Guard{ device };

                auto scene = std::make_unique<Scene>();
                auto plane = BuildPlaneMesh();
                auto box = BuildBoxMesh();
                RHI::RHIMaterialDesc md{};
                md.Name = "M29B_BreadcrumbMat";
                md.ShadingModel = RHI::RHIShadingModel::SolidColor;
                md.BaseColor = { 0.35f, 0.72f, 0.92f, 1.0f };
                auto mat = std::make_shared<RHI::RHIMaterial>(md);
                {
                    Entity eFloor = scene->CreateEntity("Floor");
                    auto& mc = scene->GetRegistry().emplace<MeshInstance3D>(static_cast<entt::entity>(eFloor));
                    mc.RHIMeshAsset = plane;
                    mc.RHIMaterialAsset = mat;
                }
                {
                    Entity eBox = scene->CreateEntity("Box");
                    const entt::entity ent = static_cast<entt::entity>(eBox);
                    auto& mc = scene->GetRegistry().emplace<MeshInstance3D>(ent);
                    mc.RHIMeshAsset = box;
                    mc.RHIMaterialAsset = mat;
                    scene->GetRegistry().get<TransformComponent>(ent).Translation = { 0.0f, 0.25f, -3.0f };
                    scene->MarkTransformDirty(ent);
                }
                Entity sun = scene->CreateEntity("Sun");
                auto& dl = scene->GetRegistry().emplace<DirectionalLightComponent>(static_cast<entt::entity>(sun));
                dl.Intensity = 2.6f;
                dl.CastShadows = true;
                scene->UpdateWorldTransforms();

                PerspectiveCamera cam;
                cam.SetPerspective(60.0f, 256.0f / 144.0f, 0.1f, 80.0f);
                cam.SetViewMatrix(glm::lookAt(glm::vec3{ 0.0f, 0.8f, 2.5f },
                                              glm::vec3{ 0.0f, 0.25f, -3.0f },
                                              glm::vec3{ 0.0f, 1.0f, 0.0f }),
                                  { 0.0f, 0.8f, 2.5f });
                RenderWorld world{};
                ExtractRenderWorldInto(*scene, world, {});

                constexpr uint32_t W = 256u, H = 144u;
                RHI::RHITexture col1, dep1;
                auto colDesc = RHI::RHITextureDesc::RenderTarget2D(W, H, RHI::RHITextureFormat::RGBA8_UNORM, "M29B_BC_Col1");
                colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
                auto depDesc = RHI::RHITextureDesc::DepthStencil2D(W, H, RHI::RHITextureFormat::D32_FLOAT, "M29B_BC_Dep1");
                ok &= Check(col1.Init(colDesc) && dep1.Init(depDesc),
                            std::string(label) + " Subtest7 Epoch1 target init failed");

                ViewRequest req{};
                req.Kind = RenderViewKind::Main;
                req.Width = W;
                req.Height = H;
                req.Camera = cam;
                req.ColorTarget = &col1;
                req.DepthTarget = &dep1;
                req.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
                req.Settings.EnableClusteredLighting = true;
                req.Settings.EnableGTAO = true;
                req.Settings.EnableVolumetricFog = true;
                req.Settings.EnableToneMapping = true;
                req.Settings.EnableTAA = true;
                req.Settings.EnableAsyncCompute = true;
                req.Settings.EnableSkybox = false;
                req.CameraCut = true;
                ok &= Check(svc.RenderView(world, req).Success, std::string(label) + " Subtest7 Epoch1 render failed");
                const auto liveDiag = svc.GetLastFrameDiagnostics();
                ok &= Check(device.WaitIdle(), std::string(label) + " Subtest7 WaitIdle failed");

                // 1. Live multi-queue breadcrumb verification
                const auto liveReport = device.CaptureBreadcrumbReport();
                ok &= Check(liveReport.Valid && liveReport.DeviceEpoch == epoch1,
                            std::string(label) + " Subtest7 live breadcrumb report invalid or epoch mismatch");
                ok &= Check(liveReport.Queues[0].LastCompletedMarker > 0u &&
                            !liveReport.Queues[0].LastCompletedPass.empty(),
                            std::string(label) + " Subtest7 Graphics breadcrumb not completed");
                if (device.HasHardwareComputeQueue()) {
                    ok &= Check(liveReport.Queues[1].LastCompletedMarker > 0u,
                                std::string(label) + " Subtest7 AsyncCompute breadcrumb not completed");
                }
                ok &= Check(liveDiag.MultiQueueTelemetry.LastBreadcrumbSummary.find("Graphics[") != std::string::npos,
                            std::string(label) + " Subtest7 MultiQueueTelemetry.LastBreadcrumbSummary missing Graphics entry");

                // 2. AsyncCopy queue breadcrumb probe
                {
                    RHI::RHICommandBuffer copyCmd;
                    ok &= Check(copyCmd.Init(device.GetCopyQueue()) && copyCmd.Begin(),
                                std::string(label) + " Subtest7 AsyncCopy probe cmd begin failed");
                    const uint32_t seqBegin = device.StampBreadcrumbBegin(copyCmd, "M29B_AsyncCopyProbe", 77ull);
                    const uint32_t seqEnd = device.StampBreadcrumbEnd(copyCmd, "M29B_AsyncCopyProbe", 77ull);
                    ok &= Check(seqBegin > 0u && seqEnd > seqBegin && copyCmd.End(),
                                std::string(label) + " Subtest7 AsyncCopy probe stamp/end failed");
                    ok &= Check(copyCmd.Submit(device.GetCopyQueue()) && device.WaitIdle(),
                                std::string(label) + " Subtest7 AsyncCopy probe submit/wait failed");
                    const size_t copySlotIdx = device.HasHardwareCopyQueue() ? 2u : 0u;
                    const auto copyReport = device.CaptureBreadcrumbReport();
                    ok &= Check(copyReport.Queues[copySlotIdx].LastCompletedPass == "M29B_AsyncCopyProbe" &&
                                copyReport.Queues[copySlotIdx].LastFrameIndex == 77ull,
                                std::string(label) + " Subtest7 AsyncCopy probe readback mismatch");
                }

                // 3. Simulated TDR / DEVICE_LOST with unfinished pass marker in Graphics ring
                {
                    RHI::RHICommandBuffer faultCmd;
                    ok &= Check(faultCmd.Init(device.GetGraphicsQueue()) && faultCmd.Begin(),
                                std::string(label) + " Subtest7 faultCmd init/begin failed");
                    const uint32_t tdrSeq = device.StampBreadcrumbBegin(faultCmd, "M29B_SimulatedTDRPass", 99ull);
                    ok &= Check(tdrSeq > 0u && faultCmd.End(),
                                std::string(label) + " Subtest7 faultCmd stamp/end failed");
                    {
                        RHI::ScopedRHIFault fault([](std::string_view op) -> std::optional<nri::Result> {
                            if (op == "QueueSubmit") {
                                return nri::Result::DEVICE_LOST;
                            }
                            return std::nullopt;
                        });
                        const bool submitOk = faultCmd.Submit(device.GetGraphicsQueue());
                        ok &= Check(!submitOk, std::string(label) + " Subtest7 injected DEVICE_LOST submit must fail");
                    }
                    ok &= Check(device.GetState() == RHI::RHIDeviceState::Lost,
                                std::string(label) + " Subtest7 expected RHIDeviceState::Lost");
                    const auto firstErr = device.GetFirstError();
                    ok &= Check(firstErr.has_value() &&
                                firstErr->NativeResult == nri::Result::DEVICE_LOST &&
                                firstErr->BreadcrumbSummary.find("M29B_SimulatedTDRPass") != std::string::npos,
                                std::string(label) + " Subtest7 FirstError BreadcrumbSummary missing simulated TDR pass");
                    const auto& crashReport = device.GetLastCrashBreadcrumbReport();
                    ok &= Check(crashReport.Valid &&
                                crashReport.DeviceEpoch == epoch1 &&
                                crashReport.Queues[0].ActiveIncompletePass == "M29B_SimulatedTDRPass",
                                std::string(label) + " Subtest7 CrashBreadcrumbReport active pass mismatch");
                }
            }

            // 4. Verify Epoch1 shutdown completed cleanly
            ok &= Check(device.GetState() == RHI::RHIDeviceState::Uninitialized,
                        std::string(label) + " Subtest7 expected Uninitialized after Lost shutdown");
        }

        // 5. Full DeviceEpoch recovery and clean post-recovery render + breadcrumbs
        ok &= Check(device.Init(devDesc), std::string(label) + " Subtest7 Epoch2 recovery RHIDevice::Init failed");
        const uint64_t epoch2 = device.GetEpoch();
        ok &= Check(epoch2 > epoch1 && device.GetState() == RHI::RHIDeviceState::Ready,
                    std::string(label) + " Subtest7 Epoch2 must advance beyond Epoch1 and be Ready");

        {
            struct Epoch2Guard {
                RHI::RHIDevice& Dev;
                ~Epoch2Guard() {
                    Dev.WaitIdle();
                    RenderService::Get().Shutdown();
                    RHI::RHIBindlessRegistry::Get().Shutdown();
                    RHI::RHIPipelineCache::Get().Clear();
                    Dev.Shutdown();
                    if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                        RHI::RHIShaderCompiler::Get().Shutdown();
                    }
                    if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                        JobSystem::Shutdown();
                    }
                }
            } epoch2Guard{ device };

            auto& svc2 = RenderService::Get();
            ok &= Check(svc2.Init(), std::string(label) + " Subtest7 Epoch2 RenderService::Init failed");
            auto scene2 = std::make_unique<Scene>();
            auto box2 = BuildBoxMesh();
            RHI::RHIMaterialDesc md2{};
            md2.Name = "M29B_BreadcrumbMat2";
            md2.ShadingModel = RHI::RHIShadingModel::SolidColor;
            md2.BaseColor = { 0.85f, 0.55f, 0.25f, 1.0f };
            auto mat2 = std::make_shared<RHI::RHIMaterial>(md2);
            {
                Entity eBox = scene2->CreateEntity("RecoveredBox");
                const entt::entity ent = static_cast<entt::entity>(eBox);
                auto& mc = scene2->GetRegistry().emplace<MeshInstance3D>(ent);
                mc.RHIMeshAsset = box2;
                mc.RHIMaterialAsset = mat2;
                scene2->GetRegistry().get<TransformComponent>(ent).Translation = { 0.0f, 0.2f, -2.5f };
                scene2->MarkTransformDirty(ent);
            }
            Entity sun2 = scene2->CreateEntity("Sun2");
            auto& dl2 = scene2->GetRegistry().emplace<DirectionalLightComponent>(static_cast<entt::entity>(sun2));
            dl2.Intensity = 2.6f;
            scene2->UpdateWorldTransforms();

            PerspectiveCamera cam2;
            cam2.SetPerspective(60.0f, 256.0f / 144.0f, 0.1f, 80.0f);
            cam2.SetViewMatrix(glm::lookAt(glm::vec3{ 0.0f, 0.6f, 2.2f },
                                           glm::vec3{ 0.0f, 0.2f, -2.5f },
                                           glm::vec3{ 0.0f, 1.0f, 0.0f }),
                               { 0.0f, 0.6f, 2.2f });
            RenderWorld world2{};
            ExtractRenderWorldInto(*scene2, world2, {});

            constexpr uint32_t W = 256u, H = 144u;
            RHI::RHITexture col2, dep2;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(W, H, RHI::RHITextureFormat::RGBA8_UNORM, "M29B_BC_Col2");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
            auto depDesc = RHI::RHITextureDesc::DepthStencil2D(W, H, RHI::RHITextureFormat::D32_FLOAT, "M29B_BC_Dep2");
            ok &= Check(col2.Init(colDesc) && dep2.Init(depDesc),
                        std::string(label) + " Subtest7 Epoch2 target init failed");

            ViewRequest req2{};
            req2.Kind = RenderViewKind::Main;
            req2.Width = W;
            req2.Height = H;
            req2.Camera = cam2;
            req2.ColorTarget = &col2;
            req2.DepthTarget = &dep2;
            req2.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            req2.Settings.EnableClusteredLighting = true;
            req2.Settings.EnableToneMapping = true;
            req2.Settings.EnableTAA = false;
            req2.Settings.EnableSkybox = false;
            req2.CameraCut = true;
            ok &= Check(svc2.RenderView(world2, req2).Success, std::string(label) + " Subtest7 Epoch2 render failed");
            ok &= Check(device.WaitIdle(), std::string(label) + " Subtest7 Epoch2 WaitIdle failed");

            std::vector<uint8_t> px2;
            ok &= Check(ReadbackTextureRGBA8(device, col2, RHI::RHIResourceLayout::ShaderResource, W, H, px2),
                        std::string(label) + " Subtest7 Epoch2 readback failed");
            ok &= Check(HasNonBlackPixels(px2), std::string(label) + " Subtest7 Epoch2 rendered frame is blank");

            const auto recReport = device.CaptureBreadcrumbReport();
            ok &= Check(recReport.Valid && recReport.DeviceEpoch == epoch2 && recReport.Queues[0].LastCompletedMarker > 0u,
                        std::string(label) + " Subtest7 Epoch2 breadcrumb recovery mismatch");
        }

        ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore,
                    std::string(label) + " Subtest7 must record 0 NRI errors");
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label
                  << " Subtest 7 (Breadcrumbs + Simulated TDR DEVICE_LOST Epoch " << epoch1 << "->" << epoch2 << " recovered)\n";
        return ok;
    }

    bool RunBackendTests(RHI::RHIType backend, const char* label, uint32_t stressFrames) {
        MemoryTelemetryRegistry::Get().ResetForTests();

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        devDesc.ProbeTransientAliasingOnInit = true;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << label << " unavailable; skipping backend GPU test.\n";
            return true;
        }

        bool ok = true;
        {
            struct DeviceGuard {
                RHI::RHIDevice& Dev;
                ~DeviceGuard() {
                    Dev.WaitIdle();
                    RenderService::Get().Shutdown();
                    RHI::RHIBindlessRegistry::Get().Shutdown();
                    RHI::RHIPipelineCache::Get().Clear();
                    Dev.Shutdown();
                    if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                        RHI::RHIShaderCompiler::Get().Shutdown();
                    }
                    if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                        JobSystem::Shutdown();
                    }
                }
            } guard{ device };

            ok &= Check(RHI::GetRHIValidationErrorCount() == 0ull,
                        std::string(label) + ": RHIDevice::Init must produce 0 validation errors");
            ok &= Check(TestSubtest1_MultiQueueAsyncComputeParity(device, label), "TestSubtest1_MultiQueueAsyncComputeParity");
            ok &= Check(TestSubtest2_ClusteredFogAndPoissonCSMParity(device, label, stressFrames), "TestSubtest2_ClusteredFogAndPoissonCSMParity");
            ok &= Check(TestSubtest3_AsyncCopyStreamingParity(device, label), "TestSubtest3_AsyncCopyStreamingParity");
            ok &= Check(TestSubtest5_AsyncPSOFallbackAndSwap(device, label), "TestSubtest5_AsyncPSOFallbackAndSwap");
            ok &= Check(TestSubtest6_DynamicResolutionScalingAndPicker(device, label), "TestSubtest6_DynamicResolutionScalingAndPicker");
        }

        // Subtest 4 initializes and owns RHIDevice strictly on RenderWorker's dedicated thread.
        ok &= Check(TestSubtest4_RenderWorkerOwnershipStress(backend, label, stressFrames), "TestSubtest4_RenderWorkerOwnershipStress");
        ok &= Check(TestSubtest7_GPUBreadcrumbsAndDeviceLostRecovery(backend, label), "TestSubtest7_GPUBreadcrumbsAndDeviceLostRecovery");
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    uint32_t stressFrames = 60u;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--stress-frames") == 0 && i + 1 < argc) {
            const unsigned long val = std::strtoul(argv[++i], nullptr, 10);
            if (val > 0ul) stressFrames = static_cast<uint32_t>(val);
        }
    }

    std::cout << "=== KiteM29BMultiQueueAndConcurrencyTests (stressFrames=" << stressFrames << ") ===\n";
    bool ok = true;
    ok &= Check(RunBackendTests(RHI::RHIType::Direct3D12, "Direct3D12", stressFrames), "RunBackendTests(Direct3D12)");
    ok &= Check(RunBackendTests(RHI::RHIType::Vulkan, "Vulkan", stressFrames), "RunBackendTests(Vulkan)");
    MemoryTelemetryRegistry::Get().Shutdown();
    Log::Shutdown();

    if (!ok) {
        std::cerr << "[FAIL] KiteM29BMultiQueueAndConcurrencyTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] All KiteM29BMultiQueueAndConcurrencyTests checks passed.\n";
    return 0;
}
