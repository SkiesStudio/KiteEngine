#include "TestWorkspace.hpp"
#include "MaterialGraphTestDraw.hpp"
#include <Axle/MaterialGraphStudioPanel.hpp>
#include <Axle/Components.hpp>
#include <Axle/Entity.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/RHIMeshRegistry.hpp>
#include <Axle/RenderContracts.hpp>
#include <Axle/RenderService.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIDiagnostics.hpp>
#include <Axle/RHI/RHIMaterial.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <Axle/RHI/RHISlangCompiler.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <imgui.h>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL " << __LINE__ << ": " #expr "\n"; return false; } } while (0)

namespace {

    using namespace Axle;
    using namespace Axle::RHI;

    struct ImGuiHeadlessContext {
        ImGuiContext* Previous = nullptr;
        ImGuiContext* Context = nullptr;
        ImGuiHeadlessContext() {
            Previous = ImGui::GetCurrentContext();
            Context = ImGui::CreateContext();
            auto& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.LogFilename = nullptr;
            io.DisplaySize = ImVec2(1600.0f, 1000.0f);
            unsigned char* pixels = nullptr;
            int width = 0, height = 0;
            io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
            io.Fonts->SetTexID((ImTextureID)1);
        }
        ~ImGuiHeadlessContext() {
            ImGui::DestroyContext(Context);
            ImGui::SetCurrentContext(Previous);
        }
    };

    bool InitStrictDevice(RHIType backend) {
        RHIDeviceDesc desc;
        desc.PreferredBackend = backend;
        desc.AllowFallback = false;
        desc.EnableValidation = true;
        desc.EnableNRIValidation = true;
        desc.Headless = true;
        return RHIDevice::Get().Init(desc) && RHIDevice::Get().IsNativeReady() &&
               RHIDevice::Get().GetBackend() == backend;
    }

    uint64_t ChannelSum(const std::vector<uint8_t>& rgba, uint32_t channel) {
        uint64_t total = 0;
        for (size_t i = channel; i < rgba.size(); i += 4) total += rgba[i];
        return total;
    }

    bool RunMatC1Native(RHIType backend, const std::filesystem::path& workspace) {
        ImGuiHeadlessContext ui;
        CHECK(InitStrictDevice(backend));
        const uint64_t epoch1 = RHIDevice::Get().GetEpoch();

        {
            MaterialGraphStudioPanel panel;
            panel.UseActiveDeviceTarget();
            panel.SetAutoCompile(false);
            CHECK(panel.Session().SetDocumentSettings({"StudioAsyncGPU", "DefaultLit", "Opaque", "None", true}));

            const uint64_t constID = panel.Session().AddNode("Constant", {220.0f, 180.0f});
            CHECK(panel.Session().SetNodeProperty(constID, "value", MaterialValue{MaterialValueType::Float3, {1.0f, 0.05f, 0.05f}}));
            CHECK(panel.Session().ConnectPins({constID, "value"}, {1, "Emission"}));

            CHECK(panel.RequestAsyncCompile(true) != 0);
            panel.FlushAsyncCompile();

            auto gen1 = panel.ActivePreviewGeneration();
            CHECK(gen1 != nullptr);
            CHECK(gen1->Target.Native);
            CHECK(gen1->Target.Backend == backend);
            CHECK(gen1->DeviceEpoch == epoch1);
            CHECK(gen1->Native && gen1->Native->PipelineLayout->IsValid());
            CHECK(MaterialGraphRuntime::GetPipeline(*gen1) != nullptr);

            const auto pxRed = Tests::DrawMaterialGraph(gen1);
            CHECK(!pxRed.empty());
            CHECK(ChannelSum(pxRed, 0) > ChannelSum(pxRed, 2) * 3 + 1000);
            panel.StampPreviewCompletionToken(RHIDevice::Get().GetLastSubmittedToken());

            // Compile rev 2 while tracking weak_ptr lifetime of gen1 through deferred RHI retirement.
            std::weak_ptr<const MaterialGraphReadyGeneration> weakGen1 = gen1;
            gen1.reset();

            CHECK(panel.Session().SetNodeProperty(constID, "value", MaterialValue{MaterialValueType::Float3, {0.05f, 1.0f, 0.05f}}));
            const uint64_t greenRev = panel.Session().WorkingRevision();
            CHECK(panel.RequestAsyncCompile(true) != 0);
            panel.FlushAsyncCompile();

            auto gen2 = panel.ActivePreviewGeneration();
            CHECK(gen2 != nullptr && gen2->DeviceEpoch == epoch1);
            CHECK(panel.ActivePreviewRevision() == greenRev);

            // Force GPU idle + poll prune -> replaced generation released cleanly.
            CHECK(RHIDevice::Get().WaitIdle());
            panel.PruneRetiredGenerations();
            CHECK(panel.PendingRetirementCount() == 0);
            CHECK(weakGen1.expired());

            const auto pxGreen = Tests::DrawMaterialGraph(gen2);
            CHECK(!pxGreen.empty());
            CHECK(ChannelSum(pxGreen, 1) > ChannelSum(pxGreen, 0) * 3 + 1000);

            // Unavailable compiler route failure retains native gen2 cleanly.
            if (!RHISlangCompiler::IsEnabled()) {
                panel.SetCompilerBackend(MaterialGraphCompilerBackend::Slang);
                panel.FlushAsyncCompile();
                CHECK(!panel.Diagnostics().empty());
                CHECK(panel.Diagnostics().front().Stage == "Route");
                CHECK(panel.ActivePreviewGeneration() == gen2);
                panel.SetCompilerBackend(MaterialGraphCompilerBackend::DXC);
                panel.FlushAsyncCompile();
                CHECK(panel.Diagnostics().empty());
            }

            // Enqueue compile on Epoch 1, switch/reset device mid-compile -> stale E1 completion discarded, E1 gen invalidated!
            CHECK(panel.Session().SetNodeProperty(constID, "value", MaterialValue{MaterialValueType::Float3, {0.05f, 0.05f, 1.0f}}));
            const uint64_t blueRev = panel.Session().WorkingRevision();
            CHECK(panel.RequestAsyncCompile(true) != 0);

            gen2.reset();
            CHECK(RHIDevice::Get().WaitIdle());
            RHIPipelineCache::Get().Clear();
            RHIMaterial::ReleaseDefaultTextures();
            CHECK(RHIDevice::Get().Shutdown());
            CHECK(InitStrictDevice(backend));
            const uint64_t epoch2 = RHIDevice::Get().GetEpoch();
            CHECK(epoch2 > epoch1);

            // Poll after Epoch 1 job settles -> must discard stale E1 result and NOT retain stale E1 Native generation.
            panel.FlushAsyncCompile();
            CHECK(panel.DiscardedStaleCount() >= 1);
            CHECK(panel.ActivePreviewGeneration() == nullptr || panel.ActivePreviewGeneration()->DeviceEpoch == epoch2);

            // Re-compile against Epoch 2 cleanly!
            CHECK(panel.RequestAsyncCompile(true) != 0);
            panel.FlushAsyncCompile();
            auto genEpoch2 = panel.ActivePreviewGeneration();
            CHECK(genEpoch2 != nullptr);
            CHECK(genEpoch2->DeviceEpoch == epoch2);
            CHECK(panel.ActivePreviewRevision() == blueRev);
            const auto pxBlue = Tests::DrawMaterialGraph(genEpoch2);
            CHECK(!pxBlue.empty());
            CHECK(ChannelSum(pxBlue, 2) > ChannelSum(pxBlue, 0) * 3 + 1000);
            genEpoch2.reset();

            // Close / Shutdown panel mid-compile while native RHI is active.
            CHECK(panel.Session().SetNodeProperty(constID, "value", MaterialValue{MaterialValueType::Float3, {0.8f, 0.8f, 0.2f}}));
            CHECK(panel.RequestAsyncCompile(true) != 0);
            panel.Shutdown();
        }

        CHECK(RHIDevice::Get().WaitIdle());
        RHIPipelineCache::Get().Clear();
        RHIMaterial::ReleaseDefaultTextures();
        CHECK(RHIDevice::Get().Shutdown());
        (void)workspace;
        return GetRHIValidationErrorCount() == 0;
    }

    std::vector<uint8_t> ReadTextureRGBA8(RHITexture* tex, uint32_t width, uint32_t height) {
        if (!tex || !tex->IsValid() || !width || !height) return {};
        auto& device = RHIDevice::Get();
        RHIBuffer readback;
        RHIBufferDesc rbDesc;
        rbDesc.Size = static_cast<size_t>(width) * height * 4u;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        if (!readback.Init(rbDesc)) return {};
        RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) return {};
        cmd.TransitionTexture(tex->GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = width * 4u;
        layout.slicePitch = width * height * 4u;
        nri::TextureRegionDesc region{};
        region.width = width;
        region.height = height;
        region.depth = 1;
        cmd.ReadbackTextureToBuffer(*readback.GetNative(), layout, *tex->GetNative(), region);
        cmd.TransitionTexture(tex->GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const void* ptr = readback.Map();
        if (!ptr) return {};
        std::vector<uint8_t> pixels(rbDesc.Size);
        std::memcpy(pixels.data(), ptr, pixels.size());
        readback.Unmap();
        return pixels;
    }

    bool PixelsMatchWithinTolerance(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b,
                                    uint8_t maxChannelDiff = 2, double maxMeanDiff = 0.25) {
        if (a.size() != b.size() || a.empty()) return false;
        uint64_t totalDiff = 0;
        uint8_t maxObserved = 0;
        for (size_t i = 0; i < a.size(); ++i) {
            const int d = std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i]));
            totalDiff += static_cast<uint64_t>(d);
            if (d > maxObserved) maxObserved = static_cast<uint8_t>(d);
        }
        const double meanDiff = static_cast<double>(totalDiff) / static_cast<double>(a.size());
        if (maxObserved > maxChannelDiff || meanDiff > maxMeanDiff) {
            const uint32_t side = static_cast<uint32_t>(std::sqrt(static_cast<double>(a.size() / 4)));
            const size_t c = (side > 0) ? ((static_cast<size_t>(side / 2) * side + (side / 2)) * 4u) : 0u;
            std::cerr << "Parity mismatch maxDiff=" << static_cast<int>(maxObserved)
                      << " meanDiff=" << meanDiff
                      << " centerA=(" << int(a[c]) << "," << int(a[c+1]) << "," << int(a[c+2]) << "," << int(a[c+3]) << ")"
                      << " centerB=(" << int(b[c]) << "," << int(b[c+1]) << "," << int(b[c+2]) << "," << int(b[c+3]) << ")\n";
            return false;
        }
        return true;
    }

    uint64_t SumCenterPatch(const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h, uint32_t channel) {
        uint64_t total = 0;
        const uint32_t x0 = w / 3, x1 = (w * 2) / 3;
        const uint32_t y0 = h / 3, y1 = (h * 2) / 3;
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x < x1; ++x) {
                total += rgba[(static_cast<size_t>(y) * w + x) * 4u + channel];
            }
        }
        return total;
    }

    struct ScopedGpuRuntimeShutdown {
        bool Active = true;
        void ReleaseNow() {
            if (!Active) return;
            Active = false;
            RenderService::Get().Shutdown();
            RHIMeshRegistry::Get().Shutdown();
            RHIPipelineCache::Get().Clear();
            RHIMaterial::ReleaseDefaultTextures();
            RHIDevice::Get().Shutdown();
        }
        ~ScopedGpuRuntimeShutdown() { ReleaseNow(); }
    };

    bool RunMatC2PreviewParity(RHIType backend, const std::filesystem::path& workspace) {
        ImGuiHeadlessContext ui;
        CHECK(InitStrictDevice(backend));
        RHIMeshRegistry::Get().Init();
        CHECK(RenderService::Get().Init());
        ScopedGpuRuntimeShutdown runtimeGuard;

        constexpr uint32_t W = 128, H = 128;
        const auto assetPath = workspace / "materials" / "M_StudioParity.axleasset";
        std::filesystem::create_directories(assetPath.parent_path());

        auto greenDoc = MaterialGraph::Create("StudioParityMat");
        greenDoc.CullMode = "None";
        const uint64_t constID = 2;
        greenDoc.Nodes.push_back({constID, "Constant", {220.0f, 180.0f}, {},
            {{"value", MaterialValue{MaterialValueType::Float3, {0.04f, 0.90f, 0.08f}}, {}}},
            {}, {{"value", MaterialValueType::Float3, std::nullopt, {}}}, {}});
        greenDoc.Connections.push_back({{constID, "value"}, {1, "BaseColor"}, {}});
        greenDoc.Connections.push_back({{constID, "value"}, {1, "Emission"}, {}});
        CHECK(MaterialGraph::Save(assetPath, greenDoc));
        const std::string savedDiskGreen = FileSystem::ReadTextFile(assetPath);

        std::string relAssetPath;
        CHECK(FileSystem::MakeAssetReference(assetPath, relAssetPath));

        {
            MaterialGraphStudioPanel panel;
            panel.UseActiveDeviceTarget();
            panel.SetAutoCompile(false);
            panel.SetPreviewSize(W, H);
            panel.SetPreviewMeshType(PreviewMeshType::Sphere);
            panel.SetPreviewEnvironmentMode(PreviewEnvironmentMode::Studio);

            // Scene matching Preview framing, lighting & mesh to verify Preview-vs-Scene parity.
            auto mainScene = std::make_shared<Scene>();
            Entity sceneEnt = mainScene->CreateEntity("ParitySphere");
            sceneEnt.AddComponent<MeshInstance3D>().AssetPath = "builtin://sphere";
            sceneEnt.GetComponent<MeshInstance3D>().RHIMeshAsset = RHIMeshRegistry::Get().GetSphere();
            auto& sceneMat = sceneEnt.AddComponent<MaterialComponent>();
            sceneMat.SetMaterialGraphAsset(UUID(greenDoc.Identity), relAssetPath);

            Entity keyLight = mainScene->CreateEntity("ParityKeyLight");
            auto& dlc = keyLight.AddComponent<DirectionalLightComponent>();
            dlc.Azimuth = 45.0f;
            dlc.Elevation = 35.264f;
            dlc.Color = glm::vec3(1.0f);
            dlc.Intensity = 1.0f;
            dlc.AmbientIntensity = 0.65f;
            dlc.CastShadows = false;

            Entity fillLight = mainScene->CreateEntity("ParityFillLight");
            auto& flc = fillLight.AddComponent<DirectionalLightComponent>();
            flc.Azimuth = 0.0f;
            flc.Elevation = -90.0f;
            flc.Color = glm::vec3(0.7f);
            flc.Intensity = 1.0f;
            flc.AmbientIntensity = 0.65f;
            flc.CastShadows = false;

            auto renderMainScene = [&]() -> std::vector<uint8_t> {
                const glm::mat4 obj = panel.GetPreviewObjectTransform();
                auto& tc = sceneEnt.GetComponent<TransformComponent>();
                tc.Translation = glm::vec3(obj[3]);
                const glm::vec3 sx(glm::length(glm::vec3(obj[0])),
                                   glm::length(glm::vec3(obj[1])),
                                   glm::length(glm::vec3(obj[2])));
                tc.Scale = sx;
                const glm::mat3 rot(glm::vec3(obj[0]) / sx.x, glm::vec3(obj[1]) / sx.y, glm::vec3(obj[2]) / sx.z);
                tc.Rotation = glm::normalize(glm::quat_cast(rot));

                SceneRenderSettings settings = panel.GetEffectivePreviewRenderSettings();
                ViewRequest req;
                req.Kind = RenderViewKind::Main;
                req.Width = W;
                req.Height = H;
                req.Camera = panel.BuildPreviewCamera(1.0f);
                req.CameraCut = true;
                req.Settings = settings;
                req.Name = "MainSceneParityView";
                const auto res = RenderService::Get().RenderView(*mainScene, req);
                if (!res.Success) {
                    std::cerr << "MainSceneParityView failed: " << res.ErrorMessage << "\n";
                    return {};
                }
                return ReadTextureRGBA8(RenderService::Get().GetDefaultMainColorTarget(), W, H);
            };

            // 1) Baseline Open -> Preview-vs-Scene pixel parity (both Green)
            std::string openErr;
            CHECK(panel.OpenDocument(assetPath, &openErr));
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            CHECK(panel.ActivePreviewGeneration() != nullptr);
            CHECK(panel.RenderPreviewToTarget());
            const auto previewGreen = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);
            CHECK(!previewGreen.empty());
            CHECK(SumCenterPatch(previewGreen, W, H, 1) > SumCenterPatch(previewGreen, W, H, 0) * 2 + 500);

            const auto sceneGreen = renderMainScene();
            CHECK(PixelsMatchWithinTolerance(previewGreen, sceneGreen));

            // 2) Unapplied working edit (Red) updates ONLY Preview; Disk & Scene remain untouched Green!
            CHECK(panel.Session().SetNodeProperty(constID, "value", MaterialValue{MaterialValueType::Float3, {0.92f, 0.04f, 0.04f}}));
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            CHECK(panel.IsDirty());
            CHECK(panel.RenderPreviewToTarget());
            const auto previewRed = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);
            CHECK(!previewRed.empty());
            CHECK(SumCenterPatch(previewRed, W, H, 0) > SumCenterPatch(previewRed, W, H, 1) * 2 + 500);

            CHECK(FileSystem::ReadTextFile(assetPath) == savedDiskGreen);
            const auto sceneIsolated = renderMainScene();
            CHECK(PixelsMatchWithinTolerance(sceneGreen, sceneIsolated));
            CHECK(SumCenterPatch(sceneIsolated, W, H, 1) > SumCenterPatch(sceneIsolated, W, H, 0) * 2 + 500);

            // 3) Invalid candidate revision retains last-compatible Red preview cleanly!
            const uint64_t badTexID = panel.Session().AddNode("SampleTexture2D", {360.0f, 240.0f});
            CHECK(panel.Session().SetNodeProperty(badTexID, "texturePath", std::string("textures/missing_c2.png")));
            CHECK(panel.Session().ConnectPins({badTexID, "rgb"}, {1, "BaseColor"}));
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            CHECK(panel.LastFailedRevision().has_value());
            CHECK(panel.RenderPreviewToTarget());
            const auto previewRetainedRed = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);
            CHECK(PixelsMatchWithinTolerance(previewRed, previewRetainedRed));
            CHECK(panel.Session().RemoveNodes(std::span<const uint64_t>(&badTexID, 1)));
            CHECK(panel.Session().ConnectPins({constID, "value"}, {1, "BaseColor"}));
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            CHECK(panel.RenderPreviewToTarget());
            CHECK(PixelsMatchWithinTolerance(previewRed, ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H)));

            // 4) Explicit Apply publishes Red to Scene in-memory WITHOUT overwriting disk file!
            CHECK(panel.Apply(panel.CompileTarget().Format));
            CHECK(panel.IsDirty());
            CHECK(FileSystem::ReadTextFile(assetPath) == savedDiskGreen);
            const auto sceneAfterApply = renderMainScene();
            CHECK(PixelsMatchWithinTolerance(previewRed, sceneAfterApply));

            // 5) Discard reverts both Preview and Scene to disk Green; Save persists Blue across parity!
            CHECK(panel.DiscardChanges());
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            CHECK(panel.RenderPreviewToTarget());
            const auto previewReverted = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);
            const auto sceneReverted = renderMainScene();
            CHECK(PixelsMatchWithinTolerance(previewGreen, previewReverted));
            CHECK(PixelsMatchWithinTolerance(sceneGreen, sceneReverted));

            CHECK(panel.Session().SetNodeProperty(constID, "value", MaterialValue{MaterialValueType::Float3, {0.06f, 0.12f, 0.94f}}));
            CHECK(panel.SaveDocument());
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            CHECK(!panel.IsDirty());
            CHECK(FileSystem::ReadTextFile(assetPath) != savedDiskGreen);
            CHECK(panel.RenderPreviewToTarget());
            const auto previewBlue = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);
            CHECK(SumCenterPatch(previewBlue, W, H, 2) > SumCenterPatch(previewBlue, W, H, 0) * 2 + 500);
            const auto sceneAfterSave = renderMainScene();
            CHECK(PixelsMatchWithinTolerance(previewBlue, sceneAfterSave));

            // 6) Mesh variants (Cube, Plane), Sky/HDRI Environment, and Opaque Backdrop verification
            panel.SetPreviewMeshType(PreviewMeshType::Cube);
            CHECK(panel.RenderPreviewToTarget());
            CHECK(panel.GetLastPreviewRenderResult().Success);

            panel.SetPreviewMeshType(PreviewMeshType::Plane);
            CHECK(panel.RenderPreviewToTarget());
            CHECK(panel.GetLastPreviewRenderResult().Success);

            panel.SetPreviewMeshType(PreviewMeshType::Sphere);
            panel.SetPreviewUseHDRISkybox(true);
            CHECK(panel.RenderPreviewToTarget());
            CHECK(panel.GetLastPreviewRenderResult().Success);
            const auto previewSky = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);
            CHECK(previewSky[0] > 0 || previewSky[1] > 0 || previewSky[2] > 0); // corner has sky background, not transparent black!

            panel.SetPreviewUseHDRISkybox(false);
            panel.SetPreviewBackdropOverride(true);
            CHECK(panel.RenderPreviewToTarget());
            CHECK(panel.GetLastPreviewRenderResult().Success);
            const auto previewBackdrop = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);
            CHECK(previewBackdrop[0] > 5 || previewBackdrop[1] > 5 || previewBackdrop[2] > 5); // opaque backdrop draws visible corner luminance!

            panel.Shutdown();
        }

        runtimeGuard.Active = false;
        RenderService::Get().Shutdown();
        RHIMeshRegistry::Get().Shutdown();
        RHIPipelineCache::Get().Clear();
        RHIMaterial::ReleaseDefaultTextures();
        CHECK(RHIDevice::Get().Shutdown());
        return GetRHIValidationErrorCount() == 0;
    }

}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: AxleMaterialGraphStudioGPUTests <dx12|vulkan> [all|mat-c1|mat-c2]\n";
        return 2;
    }
    Axle::Tests::InitializeWorkspace();
    const std::string backendArg = argv[1];
    const std::string mode = (argc >= 3) ? argv[2] : "all";
    RHIType backend = RHIType::Direct3D12;
    if (backendArg == "vulkan") backend = RHIType::Vulkan;
    else if (backendArg != "dx12") {
        std::cerr << "Unknown backend: " << backendArg << "\n";
        return 2;
    }

    const auto workspace = std::filesystem::temp_directory_path() /
        ("axle_mg_studio_gpu_" + backendArg + "_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(workspace);
    Axle::FileSystem::SetAssetDirectory(workspace);

    bool ok = true;
    try {
        if (mode == "all" || mode == "mat-c1") {
            ok = RunMatC1Native(backend, workspace);
            std::cout << (ok ? "PASS " : "FAIL ") << "MAT-C1 GPU Studio async/native (" << backendArg << ")\n";
        }
        if (ok && (mode == "all" || mode == "mat-c2")) {
            ok = RunMatC2PreviewParity(backend, workspace);
            std::cout << (ok ? "PASS " : "FAIL ") << "MAT-C2 GPU Studio 3D Preview & Scene parity (" << backendArg << ")\n";
        }
    } catch (const std::exception& ex) {
        std::cerr << "FAIL exception: " << ex.what() << "\n";
        ok = false;
    }

    RHIShaderCompiler::Get().Shutdown();
    std::error_code ec;
    std::filesystem::remove_all(workspace, ec);
    return ok ? 0 : 1;
}
