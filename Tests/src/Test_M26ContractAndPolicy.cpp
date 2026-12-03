#include <Kite/AssetSerializer.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/VisibilityBufferData.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <chrono>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    bool Check(bool condition, const char* message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    bool TestTierBudgets() {
        using namespace Kite::RHI;
        bool ok = true;

        ok &= Check(kBindlessDefaultMaxMaterials >= 8192u,
                    "kBindlessDefaultMaxMaterials must be >= 8192");
        ok &= Check(kBindlessMaxMaterials >= kBindlessDefaultMaxMaterials,
                    "kBindlessMaxMaterials must cover kBindlessDefaultMaxMaterials");

        RHIDeviceCapabilities caps{};
        caps.IsBindlessSupported = true;

        caps.BindlessTier = 1u;
        const auto tier1 = RHIBindlessRegistry::EvaluateTierBudget(caps, 2048u, 64u, 8192u, false);
        ok &= Check(tier1.Supported && tier1.Tier == 1u && tier1.MaxMaterials >= 8192u,
                    "Tier-1 bindless budget must permit >= 8192 materials");

        caps.BindlessTier = 2u;
        const auto tier2 = RHIBindlessRegistry::EvaluateTierBudget(caps, 2048u, 64u, 8192u, false);
        ok &= Check(tier2.Supported && tier2.Tier == 2u && tier2.MaxMaterials >= 8192u,
                    "Tier-2 bindless budget must permit >= 8192 materials");

        const auto forcedTier1 = RHIBindlessRegistry::EvaluateTierBudget(caps, 2048u, 64u, 8192u, true);
        ok &= Check(forcedTier1.Supported && forcedTier1.Tier == 1u && forcedTier1.MaxMaterials >= 8192u,
                    "Forced Tier-1 downgrade must still permit >= 8192 materials");

        caps.BindlessTier = 0u;
        caps.IsBindlessSupported = false;
        const auto unsupported = RHIBindlessRegistry::EvaluateTierBudget(caps, 2048u, 64u, 8192u, false);
        ok &= Check(!unsupported.Supported && unsupported.Tier == 0u,
                    "Tier-0 / unsupported adapter must report Supported == false");

        return ok;
    }

    bool BuildMultiMaterialQuadMesh(std::shared_ptr<Kite::RHI::RHIMesh>& outMesh,
                                    Kite::StaticClusterDAGData& outDag,
                                    std::vector<uint8_t>& outDagBlob) {
        using namespace Kite;
        KiteMeshSource src{};
        src.Name = "M26MultiMatQuad";
        src.Vertices = {
            // Submesh 0 (left quad)
            { -1.2f, -0.5f, 0.0f }, { -0.2f, -0.5f, 0.0f }, { -0.2f, 0.5f, 0.0f }, { -1.2f, 0.5f, 0.0f },
            // Submesh 1 (right quad)
            {  0.2f, -0.5f, 0.0f }, {  1.2f, -0.5f, 0.0f }, {  1.2f, 0.5f, 0.0f }, {  0.2f, 0.5f, 0.0f }
        };
        src.Normals.assign(8u, { 0.0f, 0.0f, 1.0f });
        src.UVs = {
            { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f },
            { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f }
        };
        src.Indices = {
            0u, 1u, 2u, 0u, 2u, 3u,
            4u, 5u, 6u, 4u, 6u, 7u
        };

        std::vector<StaticMeshMaterialRange> ranges = {
            { 0u, 0u, 6u },
            { 1u, 6u, 6u }
        };
        std::string err;
        const auto dagRes = StaticClusterDAGBuilder::Build(src, {}, ranges);
        if (!dagRes.Success) {
            std::cerr << "[FAIL] StaticClusterDAGBuilder::Build failed: " << dagRes.ErrorMessage << "\n";
            return false;
        }
        outDag = dagRes.Data;
        if (!StaticClusterDAGBuilder::PackGPUHierarchyBlob(outDag, outDagBlob, &err)) {
            std::cerr << "[FAIL] PackGPUHierarchyBlob failed: " << err << "\n";
            return false;
        }

        std::vector<RHI::RHIVertex3D> rhiVerts(src.Vertices.size());
        for (size_t i = 0; i < src.Vertices.size(); ++i) {
            rhiVerts[i].Position = src.Vertices[i];
            rhiVerts[i].Normal = src.Normals[i];
            rhiVerts[i].Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
            rhiVerts[i].TexCoord = src.UVs[i];
            rhiVerts[i].Color = glm::vec4(1.0f);
        }

        outMesh = std::make_shared<RHI::RHIMesh>();
        outMesh->AddSubmesh({ "Slot0", 0u, 6u, 0u, 4u, { -1.2f, -0.5f, -0.1f }, { -0.2f, 0.5f, 0.1f } });
        outMesh->AddSubmesh({ "Slot1", 6u, 6u, 0u, 4u, {  0.2f, -0.5f, -0.1f }, {  1.2f, 0.5f, 0.1f } });
        if (!outMesh->Init(rhiVerts, src.Indices, "M26MultiMatQuad")) {
            std::cerr << "[FAIL] RHIMesh::Init failed for multi-material mesh\n";
            return false;
        }
        return true;
    }

    bool TestLivePersistentBindlessAndBatchPrep() {
        using namespace Kite;
        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = RHI::RHIType::Direct3D12;
        devDesc.AllowFallback = true;
        devDesc.Headless = true;
        devDesc.EnableValidation = false;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless Direct3D12 init unavailable; skipping live GPU M26-A0.1 checks.\n";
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
        } guard;

        bool ok = true;
        {
            Kite::RHISceneRenderer renderer;
            if (!renderer.Init(device, false)) {
                std::cerr << "[FAIL] RHISceneRenderer::Init failed\n";
                return false;
            }
            struct RendererGuard {
                Kite::RHI::RHIDevice* Dev = nullptr;
                Kite::RHISceneRenderer* Renderer = nullptr;
                ~RendererGuard() {
                    if (Dev) Dev->WaitIdle();
                    if (Renderer) Renderer->Shutdown();
                }
            } rGuard{ &device, &renderer };
            std::cout << "[STEP] RHISceneRenderer initialized." << std::endl;

        constexpr uint32_t kWidth = 256u;
        constexpr uint32_t kHeight = 256u;
        RHI::RHITexture colorTarget;
        RHI::RHITexture depthTarget;
        if (!colorTarget.Init(RHI::RHITextureDesc::RenderTarget2D(kWidth, kHeight, RHI::RHITextureFormat::RGBA8_UNORM, "M26A01Color")) ||
            !depthTarget.Init(RHI::RHITextureDesc::DepthStencil2D(kWidth, kHeight, RHI::RHITextureFormat::D32_FLOAT, "M26A01Depth"))) {
            std::cerr << "[FAIL] Offscreen target creation failed\n";
            return false;
        }

        auto cubeMesh = RHI::RHIMesh::CreateCube(1.0f);
        std::shared_ptr<RHI::RHIMesh> multiMesh;
        StaticClusterDAGData multiDag;
        std::vector<uint8_t> multiDagBlob;
        if (!cubeMesh || !BuildMultiMaterialQuadMesh(multiMesh, multiDag, multiDagBlob)) {
            return false;
        }

        auto multiView = multiMesh->CaptureView();
        auto* arena = renderer.GetGeometryArena();
        if (!arena || !arena->IsValid() || !multiView) {
            std::cerr << "[FAIL] UnifiedGeometryArena unavailable\n";
            return false;
        }
        AssetGeometryAdmissionRequest req{};
        req.AssetKey = 0x4D32365F41303101ull;
        req.AssetName = "M26MultiMatQuad";
        req.FallbackMeshView = multiView;
        req.OptionalHierarchyData = multiDagBlob.data();
        req.OptionalHierarchyBytes = multiDagBlob.size();
        AssetAdmissionReport admitRep{};
        std::cout << "[STEP] Admitting multi-material CDAG..." << std::endl;
        const auto geoHandle = arena->AdmitAssetGeneration(req, nullptr, &admitRep);
        std::cout << "[STEP] Admitted CDAG valid=" << geoHandle.Valid << std::endl;
        if (!geoHandle.Valid || !admitRep.HierarchyResident) {
            std::cerr << "[FAIL] Failed to admit multi-material CDAG into UnifiedGeometryArena: " << admitRep.Reason << "\n";
            return false;
        }

        RenderWorld world{};
        {
            RenderMeshInstance cubeInst{};
            cubeInst.EntityID = 1u;
            cubeInst.StableUUID = 101ull;
            cubeInst.NativeMesh = cubeMesh;
            cubeInst.NativeView = cubeMesh->CaptureView();
            cubeInst.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -4.0f));
            cubeInst.PrevWorldTransform = cubeInst.WorldTransform;
            cubeInst.Material.AlbedoColor = glm::vec4(0.8f, 0.8f, 0.8f, 1.0f);
            cubeInst.Material.PatternMode = 3;
            world.Meshes.push_back(std::move(cubeInst));

            RenderMeshInstance multiInst{};
            multiInst.EntityID = 2u;
            multiInst.StableUUID = 102ull;
            multiInst.NativeMesh = multiMesh;
            multiInst.NativeView = multiView;
            multiInst.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -3.0f));
            multiInst.PrevWorldTransform = multiInst.WorldTransform;
            RenderMaterialData m0{};
            m0.AlbedoColor = glm::vec4(1.0f, 0.1f, 0.1f, 1.0f);
            m0.PatternMode = 3;
            RenderMaterialData m1{};
            m1.AlbedoColor = glm::vec4(0.1f, 0.2f, 1.0f, 1.0f);
            m1.PatternMode = 3;
            multiInst.Material = m0;
            multiInst.SubmeshMaterials = { m0, m1 };
            world.Meshes.push_back(std::move(multiInst));
        }

        PerspectiveCamera camera;
        camera.SetPosition({ 0.0f, 0.0f, 2.0f });
        camera.SetPerspective(60.0f, 1.0f, 0.1f, 100.0f);

        SceneRenderSettings settings{};
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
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

        // Warm-up frames to populate persistent bindless material cache
        std::cout << "[STEP] Running 4 warm-up frames..." << std::endl;
        for (int i = 0; i < 4; ++i) {
            renderer.RenderWorldView(world, camera, &colorTarget, &depthTarget, settings, nullptr, {}, i == 0);
            std::cout << "[STEP] Warm-up frame " << i << " completed." << std::endl;
        }

        const auto& route = renderer.GetLastEffectiveViewRoute();
        ok &= Check(route.VisibilityBufferActive,
                    "Visibility Buffer must be active on Direct3D12");

        const auto& statsAfterWarm = renderer.GetLastReceiverSurfaceStats();
        ok &= Check(statsAfterWarm.Valid && statsAfterWarm.OpaqueBatchPrepCount == 1u,
                    "PrepareOpaqueBatches must execute exactly once per frame when VisBuffer is active");
        ok &= Check(statsAfterWarm.EligibleVisDrawCount >= 3u && renderer.GetLastVisibilityDAGCandidateCount() >= 3u,
                    "Multi-material submesh instance must submit all submesh materials to VisBuffer (>= 3 total eligible)");

        auto& bindless = RHI::RHIBindlessRegistry::Get();
        ok &= Check(bindless.GetTierBudget().MaxMaterials >= 8192u,
                    "Active RHIBindlessRegistry must support MaxMaterials >= 8192");
        const auto diagBefore = bindless.GetDiagnostics();

#ifdef _DEBUG
        // Debug builds run 200 steady frames (~65s total incl. shader compile) to stay within the 120s CTest budget;
        // Release builds run the full 1,000-frame steady loop.
        constexpr int kSteadyFrames = 200;
#else
        constexpr int kSteadyFrames = 1000;
#endif
        const auto t0 = std::chrono::steady_clock::now();
        for (int frame = 0; frame < kSteadyFrames; ++frame) {
            renderer.RenderWorldView(world, camera, &colorTarget, &depthTarget, settings);
            if ((frame + 1) % 100 == 0) {
                std::cout << "[STEP] Steady frame " << (frame + 1) << "/" << kSteadyFrames << std::endl;
            }
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double totalMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
        std::cout << "[INFO] M26-A0.1 " << kSteadyFrames << "-frame persistent VisBuffer loop avg="
                  << (totalMs / static_cast<double>(kSteadyFrames)) << " ms/frame" << std::endl;

        const auto diagAfter = bindless.GetDiagnostics();
        const auto& statsFinal = renderer.GetLastReceiverSurfaceStats();
        ok &= Check(diagAfter.ActiveMaterials == diagBefore.ActiveMaterials,
                    "Persistent bindless material cache must incur zero leaks over 1,000 frames");
        ok &= Check(diagAfter.CapacityExhaustions == 0u,
                    "Persistent bindless material cache must have 0 capacity exhaustions");
        ok &= Check(diagAfter.MaterialHeapUploads == diagBefore.MaterialHeapUploads,
                    "Persistent bindless material cache must avoid redundant MaterialHeap uploads on steady frames");
        ok &= Check(statsFinal.OpaqueBatchPrepCount == 1u,
                    "Single-pass PrepareOpaqueBatches invariant must hold on frame 1000");

        device.WaitIdle();
        }
        return ok;
    }

} // namespace

int main() {
    bool ok = true;
    ok &= TestTierBudgets();
    ok &= TestLivePersistentBindlessAndBatchPrep();
    if (!ok) {
        std::cerr << "KiteM26ContractAndPolicyTests FAILED" << std::endl;
        return 1;
    }
    std::cout << "KiteM26ContractAndPolicyTests PASSED" << std::endl;
    return 0;
}
