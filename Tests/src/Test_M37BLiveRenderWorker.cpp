#include "M30BenchmarkFixtures.hpp"

#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIPresentationContext.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderWorker.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/Window.hpp>
#include <GLFW/glfw3.h>
#if defined(KITE_M37B_HAS_EDITOR_UI)
#include <Kite/ImGuiDrawDataSnapshot.hpp>
#include <Kite/ImGuiLayer.hpp>
#include <imgui.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifndef KITE_SOURCE_DIR
#define KITE_SOURCE_DIR "."
#endif

namespace {

    using namespace Kite;

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
            return false;
        }
        return true;
    }

    double ComputePsnrDb(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
        if (a.empty() || a.size() != b.size()) {
            return 0.0;
        }
        double sse = 0.0;
        for (size_t i = 0; i < a.size(); ++i) {
            const double d = static_cast<double>(a[i]) - static_cast<double>(b[i]);
            sse += d * d;
        }
        const double mse = sse / static_cast<double>(a.size());
        if (mse <= 1e-12) {
            return 120.0;
        }
        return 10.0 * std::log10((255.0 * 255.0) / mse);
    }

    void CleanupGlobalSubsystems() {
        if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
            RHI::RHIShaderCompiler::Get().Shutdown();
        }
        if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
            JobSystem::Shutdown();
        }
    }

    GraphicsAPI ToGraphicsApi(RHI::RHIType backend) {
        return backend == RHI::RHIType::Vulkan ? GraphicsAPI::Vulkan : GraphicsAPI::Direct3D12;
    }

    struct OwnerWorkerMeshBundle {
        std::shared_ptr<RHI::RHIMesh> Plane;
        std::shared_ptr<RHI::RHIMesh> Box;
    };

    void PopulateCoreSceneEntities(Scene& scene, const OwnerWorkerMeshBundle& bundle,
                                   uint32_t gridSide, uint32_t pointLightCount) {
        RHI::RHIMaterialDesc floorMd{};
        floorMd.Name = "M37B_FloorMat";
        floorMd.ShadingModel = RHI::RHIShadingModel::WorldXZCaro;
        floorMd.BaseColor = { 0.42f, 0.44f, 0.47f, 1.0f };
        floorMd.Roughness = 0.72f;
        floorMd.Metallic = 0.08f;
        auto floorMat = std::make_shared<RHI::RHIMaterial>(floorMd);

        RHI::RHIMaterialDesc boxMd{};
        boxMd.Name = "M37B_BoxMat";
        boxMd.ShadingModel = RHI::RHIShadingModel::SolidColor;
        boxMd.BaseColor = { 0.85f, 0.52f, 0.28f, 1.0f };
        boxMd.Roughness = 0.35f;
        boxMd.Metallic = 0.65f;
        auto boxMat = std::make_shared<RHI::RHIMaterial>(boxMd);

        {
            Entity eFloor = scene.CreateEntity("M30_Floor");
            auto& mc = scene.GetRegistry().emplace<MeshInstance3D>(static_cast<entt::entity>(eFloor));
            mc.RHIMeshAsset = bundle.Plane;
            mc.RHIMaterialAsset = floorMat;
        }

        const float spacing = 2.0f;
        const float halfOffset = 0.5f * static_cast<float>(gridSide > 0u ? gridSide - 1u : 0u) * spacing;
        for (uint32_t z = 0; z < gridSide; ++z) {
            for (uint32_t x = 0; x < gridSide; ++x) {
                Entity eBox = scene.CreateEntity("M30_Prop_" + std::to_string(z * gridSide + x));
                const entt::entity ent = static_cast<entt::entity>(eBox);
                auto& mc = scene.GetRegistry().emplace<MeshInstance3D>(ent);
                mc.RHIMeshAsset = bundle.Box;
                mc.RHIMaterialAsset = boxMat;
                auto& tr = scene.GetRegistry().get<TransformComponent>(ent);
                tr.Translation = {
                    static_cast<float>(x) * spacing - halfOffset,
                    0.65f,
                    static_cast<float>(z) * spacing - halfOffset
                };
                scene.MarkTransformDirty(ent);
            }
        }

        {
            Entity sun = scene.CreateEntity("M30_Sun");
            const entt::entity ent = static_cast<entt::entity>(sun);
            auto& dl = scene.GetRegistry().emplace<DirectionalLightComponent>(ent);
            dl.Color = { 1.0f, 0.96f, 0.90f };
            dl.Intensity = 3.0f;
            dl.CastShadows = true;
            scene.GetRegistry().get<TransformComponent>(ent).Rotation =
                glm::quat(glm::radians(glm::vec3{ -45.0f, 35.0f, 0.0f }));
            scene.MarkTransformDirty(ent);
        }

        for (uint32_t i = 0; i < pointLightCount; ++i) {
            Entity ePt = scene.CreateEntity("M30_PtLight_" + std::to_string(i));
            const entt::entity ent = static_cast<entt::entity>(ePt);
            auto& pt = scene.GetRegistry().emplace<PointLightComponent>(ent);
            const float a = static_cast<float>(i) * 6.2831853f / static_cast<float>(std::max(1u, pointLightCount));
            pt.Color = { 0.55f + 0.45f * std::sin(a), 0.55f + 0.45f * std::cos(a), 0.85f };
            pt.Intensity = 3.2f;
            pt.Radius = 7.5f;
            auto& tr = scene.GetRegistry().get<TransformComponent>(ent);
            tr.Translation = { std::cos(a) * 5.0f, 1.8f, std::sin(a) * 5.0f };
            scene.MarkTransformDirty(ent);
        }
    }

    void DetachMeshAssetsOnMainThread(Scene& scene) {
        auto view = scene.GetRegistry().view<MeshInstance3D>();
        for (const entt::entity ent : view) {
            view.get<MeshInstance3D>(ent).RHIMeshAsset.reset();
        }
    }

    // Subtest 1 (C37B-03): Live pipelined RenderWorker (QueueCapacity=2) stress + --sync-render parity
    bool TestRuntimePipelinedAndSyncParity(RHI::RHIType backend, const char* label,
                                           uint32_t frameCount, bool enableValidation) {
        MemoryTelemetryRegistry::Get().ResetForTests();
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();

        constexpr uint32_t W = 320u;
        constexpr uint32_t H = 180u;
        const float aspect = static_cast<float>(W) / static_cast<float>(H);
        const PerspectiveCamera frame0Cam = M30Bench::EvaluateBenchmarkCameraSpline(0.15, aspect);

        auto configureMainRequest = [&](ViewRequest& req, const PerspectiveCamera& cam, bool cameraCut) {
            req.Kind = RenderViewKind::Main;
            req.Width = W;
            req.Height = H;
            req.Camera = cam;
            req.CameraCut = cameraCut;
            req.ViewInstanceKey = 0x37B1001ull;
            req.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            req.Settings.EnableClusteredLighting = true;
            req.Settings.EnableGTAO = true;
            req.Settings.EnableVolumetricFog = false;
            req.Settings.EnableToneMapping = true;
            req.Settings.EnableTAA = !cameraCut;
            req.Settings.EnableAsyncCompute = true;
            req.Settings.EnableSkybox = false;
        };

        RenderCpuImage asyncRefImage{};
        bool ok = true;

        {
            RenderWorker worker;
            RenderWorkerConfig wcfg{};
            wcfg.Device.PreferredBackend = backend;
            wcfg.Device.AllowFallback = false;
            wcfg.Device.Headless = true;
            wcfg.Device.EnableValidation = enableValidation;
            wcfg.QueueCapacity = 2u;
            wcfg.InitializeDevice = true;
            wcfg.AdoptExistingDevice = false;

            if (!worker.Start(wcfg) || !worker.WaitUntilReady(30000u)) {
                worker.Stop();
                CleanupGlobalSubsystems();
                std::cerr << "[WARN] Headless " << label << " unavailable in RuntimePipelined; skipping.\n";
                return true;
            }

            OwnerWorkerMeshBundle workerMeshes{};
            ok &= Check(worker.MarshalToOwnerThread([&] {
                workerMeshes.Plane = M30Bench::BuildPlaneMesh(26.0f, "M37B_WorkerPlane");
                workerMeshes.Box = M30Bench::BuildBoxMesh("M37B_WorkerBox");
            }), std::string(label) + " Subtest1: mesh init failed on owner thread");
            ok &= Check(workerMeshes.Plane != nullptr && workerMeshes.Box != nullptr,
                        std::string(label) + " Subtest1: worker mesh creation returned null");
            auto scene = std::make_unique<Scene>();
            PopulateCoreSceneEntities(*scene, workerMeshes, 4u, 8u);

            SceneExtractionOptions extractOpts{};
            extractOpts.ResolveResources = false;

            uint32_t submitted = 0u;
            uint32_t completed = 0u;
            uint32_t succeeded = 0u;
            uint32_t capturedCount = 0u;
            const auto loopStart = std::chrono::steady_clock::now();

            while (completed < frameCount && ok) {
                if (std::chrono::steady_clock::now() - loopStart > std::chrono::seconds(180)) {
                    ok = Check(false, std::string(label) + " Subtest1: pipelined RenderWorker timed out");
                    break;
                }

                RenderWorkerResult res{};
                while (worker.Poll(res)) {
                    ++completed;
                    if (res.Result.Success && res.DidMainView) {
                        ++succeeded;
                    }
                    if (res.RequestId == 1ull) {
                        asyncRefImage = std::move(res.Image);
                        ++capturedCount;
                    }
                }

                if (submitted < frameCount) {
                    if (worker.GetInFlightCount() >= wcfg.QueueCapacity) {
                        (void)worker.WaitForAvailableSlot(5000u);
                        while (worker.Poll(res)) {
                            ++completed;
                            if (res.Result.Success && res.DidMainView) {
                                ++succeeded;
                            }
                            if (res.RequestId == 1ull) {
                                asyncRefImage = std::move(res.Image);
                                ++capturedCount;
                            }
                        }
                    }

                    RenderWorkerFrame wf{};
                    (void)worker.AcquireRecycledWorld(wf.World);
                    ExtractRenderWorldInto(*scene, wf.World, extractOpts);
                    const double t = (submitted == 0u)
                        ? 0.15
                        : (0.15 + 0.35 * static_cast<double>(submitted) / static_cast<double>(std::max(1u, frameCount)));
                    const PerspectiveCamera cam = (submitted == 0u)
                        ? frame0Cam
                        : M30Bench::EvaluateBenchmarkCameraSpline(t, aspect);
                    configureMainRequest(wf.Request, cam, submitted == 0u);
                    wf.RequestId = static_cast<uint64_t>(submitted) + 1ull;
                    wf.CaptureRgba8 = (submitted == 0u);
                    if (worker.Submit(std::move(wf))) {
                        ++submitted;
                    }
                } else if (completed < frameCount) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }

            ok &= Check(worker.DrainAndWait(10000u, false),
                        std::string(label) + " Subtest1: DrainAndWait failed");
            RenderWorkerResult tailRes{};
            while (worker.Poll(tailRes)) {
                ++completed;
                if (tailRes.Result.Success && tailRes.DidMainView) {
                    ++succeeded;
                }
                if (tailRes.RequestId == 1ull) {
                    asyncRefImage = std::move(tailRes.Image);
                    ++capturedCount;
                }
            }

            ok &= Check(completed == frameCount && succeeded == frameCount,
                        std::string(label) + " Subtest1: expected " + std::to_string(frameCount) +
                        " succeeded main views, got " + std::to_string(succeeded));
            ok &= Check(worker.GetAcceptedFrames() == frameCount && worker.GetRejectedFrames() == 0ull,
                        std::string(label) + " Subtest1: accepted/rejected frame counter mismatch");
            ok &= Check(worker.GetInFlightCount() == 0ull,
                        std::string(label) + " Subtest1: expected 0 in-flight frames after DrainAndWait");
            ok &= Check(capturedCount == 1u && asyncRefImage.Width == W && asyncRefImage.Height == H &&
                        M30Bench::HasNonBlackPixels(asyncRefImage.Rgba8),
                        std::string(label) + " Subtest1: async Frame 0 capture missing or blank");

            // Release all RHIMesh GPU buffers on worker owner thread before stopping device.
            DetachMeshAssetsOnMainThread(*scene);
            scene.reset();
            {
                RenderWorld discarded{};
                while (worker.AcquireRecycledWorld(discarded)) {}
            }
            (void)worker.MarshalToOwnerThread([&] {
                workerMeshes.Plane.reset();
                workerMeshes.Box.reset();
            });
            worker.Stop();
            CleanupGlobalSubsystems();
        }

        // Synchronous --sync-render baseline comparison against Frame 0
        if (ok) {
            auto& device = RHI::RHIDevice::Get();
            RHI::RHIDeviceDesc syncDevDesc{};
            syncDevDesc.PreferredBackend = backend;
            syncDevDesc.AllowFallback = false;
            syncDevDesc.Headless = true;
            syncDevDesc.EnableValidation = enableValidation;
            ok &= Check(device.Init(syncDevDesc), std::string(label) + " Subtest1: sync RHIDevice::Init failed");
            if (ok) {
                JobSystem::Init();
                auto& svc = RenderService::Get();
                ok &= Check(svc.Init(), std::string(label) + " Subtest1: sync RenderService::Init failed");
                if (ok) {
                    OwnerWorkerMeshBundle syncMeshes{};
                    syncMeshes.Plane = M30Bench::BuildPlaneMesh(26.0f, "M37B_WorkerPlane");
                    syncMeshes.Box = M30Bench::BuildBoxMesh("M37B_WorkerBox");
                    auto syncScene = std::make_unique<Scene>();
                    PopulateCoreSceneEntities(*syncScene, syncMeshes, 4u, 8u);
                    RenderWorkerFrame syncFrame{};
                    SceneExtractionOptions extractOpts{};
                    extractOpts.ResolveResources = false;
                    ExtractRenderWorldInto(*syncScene, syncFrame.World, extractOpts);
                    configureMainRequest(syncFrame.Request, frame0Cam, true);
                    syncFrame.RequestId = 1ull;
                    syncFrame.CaptureRgba8 = true;

                    RenderWorker syncWorker;
                    RenderWorkerResult syncRes{};
                    ok &= Check(syncWorker.RenderSynchronously(std::move(syncFrame), syncRes),
                                std::string(label) + " Subtest1: RenderSynchronously failed");
                    ok &= Check(syncRes.Result.Success && syncRes.DidMainView,
                                std::string(label) + " Subtest1: sync DidMainView/Result failed");
                    ok &= Check(syncRes.Image.Width == W && syncRes.Image.Height == H,
                                std::string(label) + " Subtest1: sync image dimension mismatch");
                    const double psnr = ComputePsnrDb(asyncRefImage.Rgba8, syncRes.Image.Rgba8);
                    ok &= Check(psnr >= 40.0,
                                std::string(label) + " Subtest1: async vs sync PSNR too low (" +
                                std::to_string(psnr) + " dB)");
                    if (ok) {
                        std::cout << "[INFO] " << label << " Subtest1 (" << frameCount
                                  << " pipelined frames): async vs --sync-render PSNR = " << psnr << " dB\n";
                    }
                    syncScene.reset();
                    syncMeshes.Plane.reset();
                    syncMeshes.Box.reset();
                    (void)device.WaitIdle();
                    svc.Shutdown();
                }
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                device.Shutdown();
                CleanupGlobalSubsystems();
            }
        }

        ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore,
                    std::string(label) + " Subtest1 must record 0 NRI validation errors");
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label
                  << " Subtest 1 (Runtime Pipelined RenderWorker " << frameCount
                  << "f + --sync-render Parity)\n";
        return ok;
    }

    // Subtest 2 (C37B-04): AdoptExistingDevice / StopAndReleaseDevice live toggle,
    // ImGuiDrawDataSnapshot deep-copy isolation, Aux preview view, and worker PickEntity.
    bool TestEditorAdoptSnapshotPickAndToggle(RHI::RHIType backend, const char* label, bool enableValidation) {
        MemoryTelemetryRegistry::Get().ResetForTests();
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = enableValidation;
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless " << label << " unavailable in EditorAdoptSnapshot; skipping.\n";
            return true;
        }

        bool ok = true;
        JobSystem::Init();
        auto& svc = RenderService::Get();
        ok &= Check(svc.Init(), std::string(label) + " Subtest2: RenderService::Init failed");
        if (!ok) {
            RHI::RHIBindlessRegistry::Get().Shutdown();
            RHI::RHIPipelineCache::Get().Clear();
            device.Shutdown();
            CleanupGlobalSubsystems();
            return false;
        }

        constexpr uint32_t W = 320u, H = 180u;
        constexpr uint32_t AuxW = 160u, AuxH = 90u;

        {
            Scene scene;
            Scene previewScene;
            (void)M30Bench::BuildCanonicalCoreScene(scene, 4u, 6u);
            SceneExtractionOptions extractOpts{};
            extractOpts.ResolveResources = false;

            RHI::RHITexture mainCol, mainDep, auxCol, auxDep;
            auto makeColorDesc = [](uint32_t w, uint32_t h, const char* name) {
                auto d = RHI::RHITextureDesc::RenderTarget2D(w, h, RHI::RHITextureFormat::RGBA8_UNORM, name);
                d.Usage = d.Usage | RHI::RHITextureUsage::CopySource | RHI::RHITextureUsage::ShaderResource;
                return d;
            };
            ok &= Check(mainCol.Init(makeColorDesc(W, H, "M37B_EdMainCol")) &&
                        mainDep.Init(RHI::RHITextureDesc::DepthStencil2D(W, H, RHI::RHITextureFormat::D32_FLOAT, "M37B_EdMainDep")) &&
                        auxCol.Init(makeColorDesc(AuxW, AuxH, "M37B_EdAuxCol")) &&
                        auxDep.Init(RHI::RHITextureDesc::DepthStencil2D(AuxW, AuxH, RHI::RHITextureFormat::D32_FLOAT, "M37B_EdAuxDep")),
                        std::string(label) + " Subtest2: owner-managed target init failed");

            const std::thread::id mainTid = std::this_thread::get_id();
            RenderWorker worker;
            RenderWorkerConfig adoptCfg{};
            adoptCfg.Device = devDesc;
            adoptCfg.QueueCapacity = 2u;
            adoptCfg.InitializeDevice = false;
            adoptCfg.AdoptExistingDevice = true;

            ok &= Check(worker.Start(adoptCfg) && worker.WaitUntilReady(30000u),
                        std::string(label) + " Subtest2: RenderWorker Start(AdoptExistingDevice=true) failed");

            std::atomic<uint32_t> callbackOnWorkerCount{0u};
            std::atomic<uint32_t> snapshotChecksPassed{0u};
            std::atomic<uint32_t> deferredReleasesFired{0u};
            bool pickExecuted = false;
            uint32_t pickEntityResult = 0u;

#if defined(KITE_M37B_HAS_EDITOR_UI)
            ImGuiContext* prevCtx = ImGui::GetCurrentContext();
            ImGuiContext* snapCtx = ImGui::CreateContext();
            ImGui::SetCurrentContext(snapCtx);
            ImGuiIO& io = ImGui::GetIO();
            io.DisplaySize = ImVec2(static_cast<float>(W), static_cast<float>(H));
            io.DeltaTime = 1.0f / 60.0f;
            unsigned char* fontPixels = nullptr;
            int fontW = 0, fontH = 0;
            io.Fonts->GetTexDataAsRGBA32(&fontPixels, &fontW, &fontH);
            io.Fonts->SetTexID(static_cast<ImTextureID>(0x1234ull));
            ImGui::SetCurrentContext(prevCtx);
#endif

            auto submitAndDrainBatch = [&](uint32_t count, uint64_t baseReqId, bool runSnapshotAndPick) {
                for (uint32_t i = 0; i < count; ++i) {
                    (void)worker.WaitForAvailableSlot(5000u);
                    RenderWorkerResult res{};
                    while (worker.Poll(res)) {
                        ok &= Check(res.Result.Success && res.DidMainView,
                                    std::string(label) + " Subtest2: async frame failed");
                    }

                    RenderWorkerFrame wf{};
                    (void)worker.AcquireRecycledWorld(wf.World);
                    ExtractRenderWorldInto(scene, wf.World, extractOpts);

                    const PerspectiveCamera cam = M30Bench::EvaluateBenchmarkCameraSpline(0.1 * i, static_cast<float>(W) / H);
                    wf.Request.Kind = RenderViewKind::Main;
                    wf.Request.Width = W;
                    wf.Request.Height = H;
                    wf.Request.Camera = cam;
                    wf.Request.ColorTarget = &mainCol;
                    wf.Request.DepthTarget = &mainDep;
                    wf.Request.CameraCut = (i == 0u);
                    wf.Request.ViewInstanceKey = 0x37B2001ull;
                    wf.Request.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
                    wf.Request.Settings.EnableToneMapping = true;
                    wf.Request.Settings.EnableSkybox = false;

                    RenderWorkerAuxView aux{};
                    aux.Request.Kind = RenderViewKind::AssetPreview;
                    aux.Request.Width = AuxW;
                    aux.Request.Height = AuxH;
                    aux.Request.Camera = cam;
                    aux.Request.ColorTarget = &auxCol;
                    aux.Request.DepthTarget = &auxDep;
                    aux.Request.CameraCut = true;
                    aux.Request.ViewInstanceKey = 0x37B2002ull;
                    aux.Request.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
                    aux.Request.Settings.EnableToneMapping = true;
                    aux.Request.Settings.EnableSkybox = false;
                    wf.PreMainViews.push_back(aux);

                    wf.AllowOwnerManagedTargets = true;
                    wf.RequestId = baseReqId + i;

#if defined(KITE_M37B_HAS_EDITOR_UI)
                    std::shared_ptr<ImGuiDrawDataSnapshot> snap;
                    ImGuiViewport* expectedViewport = nullptr;
                    if (runSnapshotAndPick) {
                        ImGuiContext* saved = ImGui::GetCurrentContext();
                        ImGui::SetCurrentContext(snapCtx);
                        ImGui::NewFrame();
                        ImGui::SetNextWindowPos(ImVec2(8.0f, 8.0f), ImGuiCond_Always);
                        ImGui::SetNextWindowSize(ImVec2(180.0f, 80.0f), ImGuiCond_Always);
                        ImGui::Begin("M37B_SnapshotPanel");
                        ImGui::Text("WorkerFrame %u", i);
                        ImGui::End();
                        ImGui::Render();
                        const ImDrawData* srcDrawData = ImGui::GetDrawData();
                        if (srcDrawData && srcDrawData->Valid && srcDrawData->CmdLists.Size > 0) {
                            expectedViewport = srcDrawData->OwnerViewport;
                            snap = std::make_shared<ImGuiDrawDataSnapshot>();
                            std::vector<RHI::RHIResourceLease> pins;
                            if (mainCol.AcquireLease().IsLive()) {
                                pins.push_back(mainCol.AcquireLease());
                            }
                            std::vector<std::function<void()>> releases;
                            releases.push_back([&deferredReleasesFired] {
                                deferredReleasesFired.fetch_add(1u, std::memory_order_relaxed);
                            });
                            snap->Capture(*srcDrawData, std::move(pins), {}, std::move(releases));

                            // Mutate the Main Thread's next ImGui frame immediately to prove deep-copy isolation.
                            ImGui::NewFrame();
                            ImGui::Begin("M37B_Overwritten");
                            ImGui::End();
                            ImGui::EndFrame();
                        }
                        ImGui::SetCurrentContext(saved);
                    }
#endif

                    const bool doPickHere = (runSnapshotAndPick && i == 1u);
                    std::shared_ptr<RenderWorld> pickWorld;
                    if (doPickHere) {
                        pickWorld = std::make_shared<RenderWorld>();
                        ExtractRenderWorldInto(scene, *pickWorld, extractOpts);
                    }

                    wf.PostRenderCallback = [&, expectedViewport, doPickHere, pickWorld
#if defined(KITE_M37B_HAS_EDITOR_UI)
                                             , snap
#endif
                    ](RenderService& postSvc, const RenderResult& mainRes, std::string& outErr) -> bool {
                        if (!mainRes.Success) {
                            outErr = "mainRes failed";
                            return false;
                        }
                        if (worker.IsWorkerThread() && RHI::RHIDevice::Get().IsOwnerThread() && postSvc.IsOwnerThread()) {
                            callbackOnWorkerCount.fetch_add(1u, std::memory_order_relaxed);
                        }
#if defined(KITE_M37B_HAS_EDITOR_UI)
                        if (snap) {
                            const bool validSnap = snap->IsValid() && !snap->ClonedLists.empty() &&
                                                   snap->DrawData.Textures == nullptr &&
                                                   snap->DrawData.OwnerViewport == expectedViewport &&
                                                   !snap->PendingPins.empty() && snap->PendingPins[0].IsLive();
                            if (validSnap) {
                                snapshotChecksPassed.fetch_add(1u, std::memory_order_relaxed);
                            }
                        }
#endif
                        if (doPickHere && pickWorld && postSvc.CanPickEntity()) {
                            pickEntityResult = postSvc.PickEntity(*pickWorld, cam, W, H, W / 2u, H / 2u);
                            pickExecuted = true;
                        }
                        return true;
                    };

                    ok &= Check(worker.Submit(std::move(wf)),
                                std::string(label) + " Subtest2: Submit failed");
                }
                ok &= Check(worker.DrainAndWait(10000u, false),
                            std::string(label) + " Subtest2: DrainAndWait failed");
                RenderWorkerResult res{};
                while (worker.Poll(res)) {
                    ok &= Check(res.Result.Success && res.DidMainView,
                                std::string(label) + " Subtest2: drained result failed");
                }
            };

            if (ok) {
                submitAndDrainBatch(6u, 100ull, true);
                ok &= Check(callbackOnWorkerCount.load() == 6u,
                            std::string(label) + " Subtest2: PostRenderCallback did not run on worker owner thread");
                ok &= Check(pickExecuted,
                            std::string(label) + " Subtest2: async PickEntity inside PostRenderCallback did not execute");
#if defined(KITE_M37B_HAS_EDITOR_UI)
                ok &= Check(snapshotChecksPassed.load() == 6u && deferredReleasesFired.load() == 6u,
                            std::string(label) + " Subtest2: ImGuiDrawDataSnapshot deep-copy/release checks failed (snapshot=" +
                            std::to_string(snapshotChecksPassed.load()) + "/6, released=" +
                            std::to_string(deferredReleasesFired.load()) + "/6)");
#endif
            }

            // Editor AssetPreviewPanel / Studio preview regression check:
            // Main thread constructs/mutates previewScene and extracts RenderWorld via RenderService::ExtractViewWorld,
            // then marshals RenderService::RenderView(RenderWorld&&, ...) to the RenderWorker owner thread.
            if (ok) {
                {
                    Entity sphere = previewScene.CreateEntity("PreviewGlassSphere");
                    auto& mc = sphere.AddComponent<MeshInstance3D>();
                    mc.AssetPath = "builtin://sphere";
                    auto& mat = sphere.AddComponent<MaterialComponent>();
                    mat.SurfaceType = SurfaceType::Transparent;
                    mat.RefractionEnabled = true;
                    mat.RefractionIOR = 1.45f;
                    mat.Roughness = 0.08f;
                    mat.AlbedoColor = { 0.35f, 0.75f, 0.85f, 0.18f };
                    mat.SyncToRHI();

                    Entity backdrop = previewScene.CreateEntity("PreviewBackdropCube");
                    auto& bmc = backdrop.AddComponent<MeshInstance3D>();
                    bmc.AssetPath = "builtin://cube";
                    auto& btr = backdrop.GetComponent<TransformComponent>();
                    btr.Translation = { 0.0f, 0.0f, -1.6f };
                    btr.Scale = { 2.4f, 2.4f, 0.25f };
                    previewScene.MarkTransformDirty(static_cast<entt::entity>(backdrop));
                    auto& bmat = backdrop.AddComponent<MaterialComponent>();
                    bmat.AlbedoColor = { 0.82f, 0.52f, 0.24f, 1.0f };
                    bmat.SyncToRHI();

                    Entity keyLight = previewScene.CreateEntity("PreviewKeyLight");
                    auto& dl = keyLight.AddComponent<DirectionalLightComponent>();
                    dl.Color = { 1.0f, 0.98f, 0.95f };
                    dl.Intensity = 3.2f;
                    keyLight.GetComponent<TransformComponent>().Rotation =
                        glm::quat(glm::radians(glm::vec3{ -35.0f, 30.0f, 0.0f }));
                    previewScene.MarkTransformDirty(static_cast<entt::entity>(keyLight));
                }

                PerspectiveCamera previewCam(45.0f, static_cast<float>(AuxW) / AuxH, 0.1f, 50.0f);
                previewCam.SetViewMatrix(
                    glm::lookAt(glm::vec3(0.0f, 0.35f, 2.8f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                    glm::vec3(0.0f, 0.35f, 2.8f));

                ViewRequest previewReq{};
                previewReq.Kind = RenderViewKind::AssetPreview;
                previewReq.Width = AuxW;
                previewReq.Height = AuxH;
                previewReq.Camera = previewCam;
                previewReq.ColorTarget = &auxCol;
                previewReq.DepthTarget = &auxDep;
                previewReq.CameraCut = true;
                previewReq.ViewInstanceKey = 0x37B2003ull;
                previewReq.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
                previewReq.Settings.EnableToneMapping = true;
                previewReq.Settings.EnableSkybox = false;
                previewReq.Settings.MSAASamples = 1u;

                RenderWorld previewWorld;
                ok &= Check(RenderService::ExtractViewWorld(previewScene, previewReq, previewWorld) &&
                                previewWorld.ErrorMessage.empty(),
                            std::string(label) + " Subtest2: ExtractViewWorld on Main thread failed: " +
                                previewWorld.ErrorMessage);

                RenderResult workerPreviewRes{};
                std::vector<uint8_t> workerPreviewPx;
                bool workerPreviewReadbackOk = false;
                const bool workerPreviewMarshaled = worker.MarshalToOwnerThread([&] {
                    workerPreviewRes = svc.RenderView(std::move(previewWorld), previewReq);
                    if (workerPreviewRes.Success) {
                        workerPreviewReadbackOk = M30Bench::ReadbackTextureRGBA8(
                            device, auxCol, RHI::RHIResourceLayout::ShaderResource, AuxW, AuxH, workerPreviewPx);
                    }
                });
                ok &= Check(workerPreviewMarshaled && workerPreviewRes.Success && workerPreviewRes.ErrorMessage.empty(),
                            std::string(label) + " Subtest2: RenderView(RenderWorld&&) preview on RenderWorker failed: " +
                                workerPreviewRes.ErrorMessage);
                ok &= Check(workerPreviewReadbackOk && M30Bench::HasNonBlackPixels(workerPreviewPx),
                            std::string(label) + " Subtest2: marshaled transparent preview output was blank or readback failed");

                RenderResult directSceneWorkerRes{};
                ok &= Check(worker.MarshalToOwnerThread([&] {
                    directSceneWorkerRes = svc.RenderView(previewScene, previewReq);
                }), std::string(label) + " Subtest2: marshal for owner-boundary regression guard failed");
                ok &= Check(!directSceneWorkerRes.Success &&
                                directSceneWorkerRes.ErrorMessage.find("owner boundary") != std::string::npos,
                            std::string(label) + " Subtest2: expected owner-boundary rejection on direct worker Scene extraction");
            }

            // Always ensure ownership returns cleanly before toggling / leaving scope.
            if (ok) {
                ok &= Check(worker.StopAndReleaseDevice(mainTid),
                            std::string(label) + " Subtest2: StopAndReleaseDevice failed");
                ok &= Check(device.IsOwnerThread() && svc.IsOwnerThread(),
                            std::string(label) + " Subtest2: Main Thread must regain ownership after StopAndReleaseDevice");

                for (uint32_t s = 0; s < 2u; ++s) {
                    RenderWorkerFrame syncF{};
                    ExtractRenderWorldInto(scene, syncF.World, extractOpts);
                    syncF.Request.Kind = RenderViewKind::Main;
                    syncF.Request.Width = W;
                    syncF.Request.Height = H;
                    syncF.Request.Camera = M30Bench::EvaluateBenchmarkCameraSpline(0.25 + 0.05 * s, static_cast<float>(W) / H);
                    syncF.Request.ColorTarget = &mainCol;
                    syncF.Request.DepthTarget = &mainDep;
                    syncF.Request.CameraCut = (s == 0u);
                    syncF.Request.ViewInstanceKey = 0x37B2001ull;
                    syncF.Request.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
                    syncF.Request.Settings.EnableToneMapping = true;
                    syncF.Request.Settings.EnableSkybox = false;
                    syncF.AllowOwnerManagedTargets = true;
                    syncF.RequestId = 200ull + s;
                    RenderWorkerResult syncRes{};
                    ok &= Check(worker.RenderSynchronously(std::move(syncF), syncRes) && syncRes.Result.Success,
                                std::string(label) + " Subtest2: sync toggle RenderSynchronously failed");
                }

                ok &= Check(worker.Start(adoptCfg) && worker.WaitUntilReady(30000u),
                            std::string(label) + " Subtest2: restart AdoptExistingDevice failed");
                submitAndDrainBatch(4u, 300ull, false);
                ok &= Check(worker.StopAndReleaseDevice(mainTid),
                            std::string(label) + " Subtest2: final StopAndReleaseDevice failed");
            } else {
                (void)worker.StopAndReleaseDevice(mainTid);
            }

#if defined(KITE_M37B_HAS_EDITOR_UI)
            if (snapCtx) {
                ImGui::DestroyContext(snapCtx);
            }
#endif
            (void)pickEntityResult;
        }

        ok &= Check(device.IsOwnerThread() && svc.IsOwnerThread(),
                    std::string(label) + " Subtest2: expected Main Thread ownership before shutdown");
        (void)device.WaitIdle();
        svc.Shutdown();
        RHI::RHIBindlessRegistry::Get().Shutdown();
        RHI::RHIPipelineCache::Get().Clear();
        device.Shutdown();
        CleanupGlobalSubsystems();

        ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore,
                    std::string(label) + " Subtest2 must record 0 NRI validation errors");
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label
                  << " Subtest 2 (AdoptExistingDevice Toggle + ImGuiDrawDataSnapshot + AuxView + Worker Pick)\n";
        return ok;
    }

    // Subtest 3 (C37B-05): Resize, 0x0 Minimize/Restore, Live ImGuiLayer/SwapChain + DPI Rebuild,
    // DEVICE_LOST Epoch Recovery, and DrainAndWait(discardQueued=true)
    bool TestCrossThreadLifecycleAndRecovery(RHI::RHIType backend, const char* label, bool enableValidation) {
        MemoryTelemetryRegistry::Get().ResetForTests();
        const uint64_t errBefore = RHI::GetRHIValidationErrorCount();
        bool ok = true;
        uint64_t epoch1 = 0ull;

        {
            WindowProps wprops{};
            wprops.Title = "KiteM37BLiveWorkerWindow";
            wprops.Width = 320u;
            wprops.Height = 180u;
            wprops.Maximized = false;
            wprops.StartHidden = true;
            wprops.CustomTitlebar = false;
            wprops.GraphicsBackend = ToGraphicsApi(backend);

            std::unique_ptr<Window> win;
            try {
                win = std::make_unique<Window>(wprops);
            } catch (...) {
                win.reset();
            }

            if (!win || !win->GetNativeWindow()) {
                std::cout << "[INFO] NOT RUN: " << label
                          << " Subtest3 Part A skipped (native GLFW window unavailable in headless session)\n";
            } else {
                auto& device = RHI::RHIDevice::Get();
                RHI::RHIDeviceDesc devDesc{};
                devDesc.PreferredBackend = backend;
                devDesc.AllowFallback = false;
                devDesc.Headless = false;
                devDesc.EnableValidation = enableValidation;

                if (!device.Init(devDesc)) {
                    std::cerr << "[WARN] Non-headless " << label << " unavailable in Subtest3 Part A; skipping.\n";
                } else {
                    epoch1 = device.GetEpoch();
                    JobSystem::Init();
                    auto& svc = RenderService::Get();
                    ok &= Check(svc.Init(), std::string(label) + " Subtest3: RenderService::Init failed");

                    RHI::RHIPresentationContext presenter;
                    RHI::RHISwapChainDesc scDesc{};
                    scDesc.Width = 320u;
                    scDesc.Height = 180u;
                    scDesc.VSync = false;
                    ok &= Check(presenter.Init(static_cast<GLFWwindow*>(win->GetNativeWindow()), scDesc),
                                std::string(label) + " Subtest3: RHIPresentationContext::Init failed");

#if defined(KITE_M37B_HAS_EDITOR_UI)
                    ImGuiLayer imguiLayer(ToImGuiBackend(ToGraphicsApi(backend)));
                    imguiLayer.Init(static_cast<GLFWwindow*>(win->GetNativeWindow()));
                    imguiLayer.SetComposedPresentation(true);
#endif

                    const std::thread::id mainTid = std::this_thread::get_id();
                    RenderWorker worker;
                    RenderWorkerConfig wcfg{};
                    wcfg.Device = devDesc;
                    wcfg.QueueCapacity = 2u;
                    wcfg.InitializeDevice = false;
                    wcfg.AdoptExistingDevice = true;

                    ok &= Check(worker.Start(wcfg) && worker.WaitUntilReady(30000u),
                                std::string(label) + " Subtest3: AdoptExistingDevice worker Start failed");

#if defined(KITE_M37B_HAS_EDITOR_UI)
                    imguiLayer.SetOwnerThreadExecutor([&worker](std::function<void()> task) {
                        return worker.MarshalToOwnerThread(std::move(task));
                    });
                    imguiLayer.SetDrainCallback([&worker] {
                        (void)worker.DrainAndWait(5000u, false);
                    });
#endif

                    auto scene = std::make_unique<Scene>();
                    SceneExtractionOptions extractOpts{};
                    extractOpts.ResolveResources = false;

                    auto submitGuiFrame = [&](uint32_t presentW, uint32_t presentH, bool expectPresented) -> bool {
                        win->PollEvents();
                        (void)worker.WaitForAvailableSlot(5000u);
                        RenderWorkerResult polled{};
                        while (worker.Poll(polled)) {
                            if (!polled.Result.Success) return false;
                        }

                        std::shared_ptr<ImGuiDrawDataSnapshot> snap;
#if defined(KITE_M37B_HAS_EDITOR_UI)
                        imguiLayer.Begin();
                        ImGui::Begin("M37B_LivePresent");
                        ImGui::Text("Size %ux%u DPI %.2f", presentW, presentH, imguiLayer.GetCurrentDpiScale());
                        ImGui::End();
                        imguiLayer.End();
                        snap = imguiLayer.TakeLastSnapshot();
#endif

                        RenderWorkerFrame wf{};
                        wf.SkipMainView = true;
                        wf.RequestId = presentW * 1000ull + presentH;
                        wf.PostRenderCallback = [&, presentW, presentH, expectPresented, snap](
                                                    RenderService&, const RenderResult&, std::string& outErr) -> bool {
                            RHI::RHIPresentationContext::Recorder prepRec;
                            RHI::RHIPresentationContext::Recorder drawRec;
#if defined(KITE_M37B_HAS_EDITOR_UI)
                            if (snap && snap->IsValid()) {
                                prepRec = [&imguiLayer, snap](RHI::RHICommandBuffer& cmds, nri::Format) {
                                    return imguiLayer.PrepareSnapshotTextures(*snap, &cmds);
                                };
                                drawRec = [&imguiLayer, snap](RHI::RHICommandBuffer& cmds, nri::Format fmt) {
                                    return imguiLayer.RenderSnapshot(*snap, &cmds, fmt);
                                };
                            }
#endif
                            auto outcome = presenter.RenderFrame(presentW, presentH, false, prepRec, drawRec);
                            if (outcome == RHI::RHIPresentOutcome::RebuildRequired) {
                                outcome = presenter.RenderFrame(presentW, presentH, false, prepRec, drawRec);
                            }
                            const bool match = expectPresented
                                ? (outcome == RHI::RHIPresentOutcome::Presented)
                                : (outcome == RHI::RHIPresentOutcome::Skipped);
                            if (!match) {
                                outErr = "unexpected RHIPresentOutcome during lifecycle step";
                            }
                            return match;
                        };

                        if (!worker.Submit(std::move(wf))) return false;
                        if (!worker.DrainAndWait(10000u, false)) return false;
                        bool stepOk = true;
                        while (worker.Poll(polled)) {
                            stepOk &= polled.Result.Success;
                        }
                        return stepOk;
                    };

                    if (ok) {
                        ok &= Check(submitGuiFrame(320u, 180u, true),
                                    std::string(label) + " Subtest3: initial 320x180 present failed");
                        ok &= Check(submitGuiFrame(480u, 270u, true),
                                    std::string(label) + " Subtest3: resized 480x270 present failed");
                        ok &= Check(submitGuiFrame(0u, 0u, false),
                                    std::string(label) + " Subtest3: 0x0 minimize skip failed");
                        ok &= Check(submitGuiFrame(320u, 180u, true),
                                    std::string(label) + " Subtest3: restore 320x180 present failed");
                    }

#if defined(KITE_M37B_HAS_EDITOR_UI)
                    if (ok) {
                        ok &= Check(imguiLayer.RebuildForDpiScale(1.5f) &&
                                    std::abs(imguiLayer.GetCurrentDpiScale() - 1.5f) < 0.01f,
                                    std::string(label) + " Subtest3: RebuildForDpiScale(1.5) failed");
                        ok &= Check(submitGuiFrame(320u, 180u, true),
                                    std::string(label) + " Subtest3: present at DPI 1.5 failed");
                        ok &= Check(submitGuiFrame(320u, 180u, true),
                                    std::string(label) + " Subtest3: second present at DPI 1.5 failed");

                        ok &= Check(imguiLayer.RebuildForDpiScale(1.0f) &&
                                    std::abs(imguiLayer.GetCurrentDpiScale() - 1.0f) < 0.01f,
                                    std::string(label) + " Subtest3: RebuildForDpiScale(1.0) failed");
                        ok &= Check(submitGuiFrame(320u, 180u, true),
                                    std::string(label) + " Subtest3: present at DPI 1.0 failed");
                    }
#endif

                    // Inject DEVICE_LOST on AcquireNextTexture from worker owner thread (prior to any new vkQueueSubmit)
                    // and verify RHIPresentationContext::RenderFrame fails fast + StopAndReleaseDevice & Shutdown succeed.
                    if (ok) {
                        RHI::RHIPresentOutcome lostOutcome = RHI::RHIPresentOutcome::Presented;
                        RHI::RHIPresentOutcome lostGuardOutcome = RHI::RHIPresentOutcome::Presented;
                        bool deviceLostObserved = false;
                        const bool marshaled = worker.MarshalToOwnerThread([&] {
                            (void)device.WaitIdle();
                            {
                                RHI::ScopedRHIFault fault([](std::string_view op) -> std::optional<nri::Result> {
                                    if (op == "AcquireNextTexture") {
                                        return nri::Result::DEVICE_LOST;
                                    }
                                    return std::nullopt;
                                });
                                lostOutcome = presenter.RenderFrame(320u, 180u, false);
                            }
                            deviceLostObserved = (device.GetState() == RHI::RHIDeviceState::Lost);
                            lostGuardOutcome = presenter.RenderFrame(320u, 180u, false);
                        });
                        ok &= Check(marshaled &&
                                    lostOutcome == RHI::RHIPresentOutcome::Failed &&
                                    lostGuardOutcome == RHI::RHIPresentOutcome::Failed &&
                                    deviceLostObserved,
                                    std::string(label) + " Subtest3: swapchain DEVICE_LOST fault check failed");
                    }

                    scene.reset();
#if defined(KITE_M37B_HAS_EDITOR_UI)
                    imguiLayer.SetOwnerThreadExecutor({});
                    imguiLayer.SetDrainCallback({});
#endif
                    ok &= Check(worker.StopAndReleaseDevice(mainTid),
                                std::string(label) + " Subtest3: StopAndReleaseDevice after DEVICE_LOST failed");
                    ok &= Check(presenter.Shutdown(),
                                std::string(label) + " Subtest3: RHIPresentationContext::Shutdown must succeed in Lost state");
#if defined(KITE_M37B_HAS_EDITOR_UI)
                    imguiLayer.Shutdown();
#endif
                    svc.Shutdown();
                    RHI::RHIBindlessRegistry::Get().Shutdown();
                    RHI::RHIPipelineCache::Get().Clear();
                    device.Shutdown();
                    CleanupGlobalSubsystems();
                }
            }
        }

        // Part B: Epoch 2 Recovery + DrainAndWait(discardQueued=true) + Final Capture
        {
            RenderWorker recWorker;
            RenderWorkerConfig recCfg{};
            recCfg.Device.PreferredBackend = backend;
            recCfg.Device.AllowFallback = false;
            recCfg.Device.Headless = true;
            recCfg.Device.EnableValidation = enableValidation;
            recCfg.QueueCapacity = 2u;
            recCfg.InitializeDevice = true;
            recCfg.AdoptExistingDevice = false;

            if (!recWorker.Start(recCfg) || !recWorker.WaitUntilReady(30000u)) {
                recWorker.Stop();
                CleanupGlobalSubsystems();
                std::cerr << "[WARN] Headless " << label << " unavailable in Subtest3 Part B; skipping.\n";
                return ok;
            }

            uint64_t epoch2 = 0ull;
            (void)recWorker.MarshalToOwnerThread([&] { epoch2 = RHI::RHIDevice::Get().GetEpoch(); });
            if (epoch1 > 0ull) {
                ok &= Check(epoch2 > epoch1,
                            std::string(label) + " Subtest3: recovered DeviceEpoch must advance");
            }

            OwnerWorkerMeshBundle recMeshes{};
            ok &= Check(recWorker.MarshalToOwnerThread([&] {
                recMeshes.Plane = M30Bench::BuildPlaneMesh(26.0f, "M37B_RecPlane");
                recMeshes.Box = M30Bench::BuildBoxMesh("M37B_RecBox");
            }), std::string(label) + " Subtest3 PartB: mesh init failed on owner thread");
            ok &= Check(recMeshes.Plane != nullptr && recMeshes.Box != nullptr,
                        std::string(label) + " Subtest3 PartB: worker mesh creation returned null");
            auto recScene = std::make_unique<Scene>();
            PopulateCoreSceneEntities(*recScene, recMeshes, 4u, 6u);
            SceneExtractionOptions extractOpts{};
            extractOpts.ResolveResources = false;

            auto makeFrame = [&](uint32_t w, uint32_t h, uint64_t id, bool capture) {
                RenderWorkerFrame wf{};
                (void)recWorker.AcquireRecycledWorld(wf.World);
                ExtractRenderWorldInto(*recScene, wf.World, extractOpts);
                wf.Request.Kind = RenderViewKind::Main;
                wf.Request.Width = w;
                wf.Request.Height = h;
                wf.Request.Camera = M30Bench::EvaluateBenchmarkCameraSpline(0.18, static_cast<float>(w) / h);
                wf.Request.CameraCut = true;
                wf.Request.ViewInstanceKey = 0x37B3001ull;
                wf.Request.Settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
                wf.Request.Settings.EnableClusteredLighting = true;
                wf.Request.Settings.EnableToneMapping = true;
                wf.Request.Settings.EnableSkybox = false;
                wf.RequestId = id;
                wf.CaptureRgba8 = capture;
                return wf;
            };

            ok &= Check(recWorker.Submit(makeFrame(320u, 180u, 1ull, false)),
                        std::string(label) + " Subtest3 PartB: submit 320x180 failed");
            ok &= Check(recWorker.Submit(makeFrame(480u, 270u, 2ull, false)),
                        std::string(label) + " Subtest3 PartB: submit 480x270 failed");
            ok &= Check(recWorker.DrainAndWait(5000u, true),
                        std::string(label) + " Subtest3 PartB: DrainAndWait(discardQueued=true) failed");
            RenderWorkerResult r{};
            while (recWorker.Poll(r)) {}

            ok &= Check(recWorker.Submit(makeFrame(320u, 180u, 3ull, true)),
                        std::string(label) + " Subtest3 PartB: final 320x180 submit failed");
            ok &= Check(recWorker.DrainAndWait(10000u, false),
                        std::string(label) + " Subtest3 PartB: final DrainAndWait failed");

            bool finalCaptured = false;
            RenderCpuImage finalImg{};
            while (recWorker.Poll(r)) {
                if (r.RequestId == 3ull && r.Result.Success && r.DidMainView) {
                    finalImg = std::move(r.Image);
                    finalCaptured = true;
                }
            }
            ok &= Check(finalCaptured && finalImg.Width == 320u && finalImg.Height == 180u &&
                        M30Bench::HasNonBlackPixels(finalImg.Rgba8),
                        std::string(label) + " Subtest3 PartB: post-recovery capture missing or blank");

            DetachMeshAssetsOnMainThread(*recScene);
            recScene.reset();
            {
                RenderWorld discarded{};
                while (recWorker.AcquireRecycledWorld(discarded)) {}
            }
            (void)recWorker.MarshalToOwnerThread([&] {
                recMeshes.Plane.reset();
                recMeshes.Box.reset();
            });
            recWorker.Stop();
            CleanupGlobalSubsystems();
        }

        ok &= Check(RHI::GetRHIValidationErrorCount() == errBefore,
                    std::string(label) + " Subtest3 must record 0 NRI validation errors");
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label
                  << " Subtest 3 (Resize/Minimize/Restore + Live ImGui DPI Rebuild + DEVICE_LOST Recovery)\n";
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    uint32_t frameCount = 24u;
    std::string backendArg = "all";
    bool enableValidation = true;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--frames" && i + 1 < argc) {
            frameCount = static_cast<uint32_t>(std::max(1, std::atoi(argv[++i])));
        } else if (arg == "--backend" && i + 1 < argc) {
            backendArg = argv[++i];
        } else if (arg == "--no-validation") {
            enableValidation = false;
        }
    }

    const bool runDx12 = (backendArg == "all" || backendArg == "dx12");
    const bool runVulkan = (backendArg == "all" || backendArg == "vulkan");
    if (!runDx12 && !runVulkan) {
        std::cerr << "Invalid --backend value: " << backendArg << "\n";
        return 1;
    }

    bool ok = true;
    if (runDx12) {
        ok &= TestRuntimePipelinedAndSyncParity(RHI::RHIType::Direct3D12, "Direct3D12", frameCount, enableValidation);
        ok &= TestEditorAdoptSnapshotPickAndToggle(RHI::RHIType::Direct3D12, "Direct3D12", enableValidation);
        ok &= TestCrossThreadLifecycleAndRecovery(RHI::RHIType::Direct3D12, "Direct3D12", enableValidation);
    }
    if (runVulkan) {
        ok &= TestRuntimePipelinedAndSyncParity(RHI::RHIType::Vulkan, "Vulkan", frameCount, enableValidation);
        ok &= TestEditorAdoptSnapshotPickAndToggle(RHI::RHIType::Vulkan, "Vulkan", enableValidation);
        ok &= TestCrossThreadLifecycleAndRecovery(RHI::RHIType::Vulkan, "Vulkan", enableValidation);
    }

    if (!ok) {
        std::cerr << "[FAIL] KiteM37BLiveRenderWorkerTests failed.\n";
        return 1;
    }
    std::cout << "[PASS] All KiteM37BLiveRenderWorkerTests checks passed.\n";
    return 0;
}
