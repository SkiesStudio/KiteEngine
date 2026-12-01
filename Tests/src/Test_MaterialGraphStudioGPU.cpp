#include "TestWorkspace.hpp"
#include "MaterialGraphTestDraw.hpp"
#include <Kite/MaterialGraphStudioPanel.hpp>
#include <Kite/Components.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHISlangCompiler.hpp>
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

    using namespace Kite;
    using namespace Kite::RHI;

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
        size_t maxIdx = 0;
        for (size_t i = 0; i < a.size(); ++i) {
            const int d = std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i]));
            totalDiff += static_cast<uint64_t>(d);
            if (d > maxObserved) {
                maxObserved = static_cast<uint8_t>(d);
                maxIdx = i;
            }
        }
        const double meanDiff = static_cast<double>(totalDiff) / static_cast<double>(a.size());
        if (maxObserved > maxChannelDiff || meanDiff > maxMeanDiff) {
            const uint32_t side = static_cast<uint32_t>(std::sqrt(static_cast<double>(a.size() / 4)));
            const size_t c = (side > 0) ? ((static_cast<size_t>(side / 2) * side + (side / 2)) * 4u) : 0u;
            const size_t p = (maxIdx / 4u) * 4u;
            const uint32_t mx = side ? static_cast<uint32_t>((p / 4u) % side) : 0u;
            const uint32_t my = side ? static_cast<uint32_t>((p / 4u) / side) : 0u;
            std::cerr << "Parity mismatch maxDiff=" << static_cast<int>(maxObserved)
                      << " meanDiff=" << meanDiff
                      << " at=(" << mx << "," << my << ")"
                      << " A=(" << int(a[p]) << "," << int(a[p+1]) << "," << int(a[p+2]) << "," << int(a[p+3]) << ")"
                      << " B=(" << int(b[p]) << "," << int(b[p+1]) << "," << int(b[p+2]) << "," << int(b[p+3]) << ")"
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
        const auto assetPath = workspace / "materials" / "M_StudioParity.kiteasset";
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

    bool WriteSolidTGA(const std::filesystem::path& path, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream stream(path, std::ios::binary);
        if (!stream.is_open()) return false;
        uint8_t header[18]{};
        header[2] = 2;
        header[12] = 2;
        header[14] = 2;
        header[16] = 32;
        header[17] = 0x28;
        stream.write(reinterpret_cast<const char*>(header), sizeof(header));
        const uint8_t bgra[4] = {b, g, r, a};
        for (int i = 0; i < 4; ++i) stream.write(reinterpret_cast<const char*>(bgra), 4);
        return stream.good();
    }

    float HalfToFloat(uint16_t h) {
        const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
        uint32_t exp = (h >> 10) & 0x1Fu;
        uint32_t mant = h & 0x03FFu;
        uint32_t bits = sign;
        if (exp == 0) {
            if (mant != 0) {
                exp = 127u - 14u;
                while ((mant & 0x0400u) == 0u) { mant <<= 1; --exp; }
                mant &= 0x03FFu;
                bits |= (exp << 23) | (mant << 13);
            }
        } else if (exp == 31u) {
            bits |= 0x7F800000u | (mant << 13);
        } else {
            bits |= ((exp + (127u - 15u)) << 23) | (mant << 13);
        }
        float out = 0.0f;
        std::memcpy(&out, &bits, sizeof(out));
        return out;
    }

    std::vector<float> ReadTextureRGBA16F(RHITexture* tex, uint32_t width, uint32_t height) {
        if (!tex || !tex->IsValid() || !width || !height) return {};
        auto& device = RHIDevice::Get();
        RHIBuffer readback;
        RHIBufferDesc rbDesc;
        rbDesc.Size = static_cast<size_t>(width) * height * 8u;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        if (!readback.Init(rbDesc)) return {};
        RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin()) return {};
        cmd.TransitionTexture(tex->GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = width * 8u;
        layout.slicePitch = width * height * 8u;
        nri::TextureRegionDesc region{};
        region.width = width;
        region.height = height;
        region.depth = 1;
        cmd.ReadbackTextureToBuffer(*readback.GetNative(), layout, *tex->GetNative(), region);
        cmd.TransitionTexture(tex->GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const void* ptr = readback.Map();
        if (!ptr) return {};
        std::vector<uint16_t> halfs(static_cast<size_t>(width) * height * 4u);
        std::memcpy(halfs.data(), ptr, halfs.size() * sizeof(uint16_t));
        readback.Unmap();
        std::vector<float> floats(halfs.size());
        for (size_t i = 0; i < halfs.size(); ++i) floats[i] = HalfToFloat(halfs[i]);
        return floats;
    }

    bool FloatImagesMatch(const std::vector<float>& a, const std::vector<float>& b,
                          float maxDiff = 0.02f, double maxMeanDiff = 0.002) {
        if (a.size() != b.size() || a.empty()) return false;
        double total = 0.0;
        float maxObs = 0.0f;
        for (size_t i = 0; i < a.size(); ++i) {
            if (!std::isfinite(a[i]) || !std::isfinite(b[i])) return false;
            const float d = std::abs(a[i] - b[i]);
            total += static_cast<double>(d);
            if (d > maxObs) maxObs = d;
        }
        const double meanDiff = total / static_cast<double>(a.size());
        if (maxObs > maxDiff || meanDiff > maxMeanDiff) {
            std::cerr << "Float parity mismatch maxDiff=" << maxObs << " meanDiff=" << meanDiff << "\n";
            return false;
        }
        return true;
    }

    double MeanAbsDiff(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        uint64_t total = 0;
        for (size_t i = 0; i < a.size(); ++i) {
            total += static_cast<uint64_t>(std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i])));
        }
        return static_cast<double>(total) / static_cast<double>(a.size());
    }

    bool RunMatD1ClearcoatAnisotropyParity(RHIType backend, const std::filesystem::path& workspace) {
        ImGuiHeadlessContext ui;
        CHECK(InitStrictDevice(backend));
        RHIMeshRegistry::Get().Init();
        CHECK(RenderService::Get().Init());
        ScopedGpuRuntimeShutdown runtimeGuard;

        constexpr uint32_t W = 128, H = 128;
        const auto coatPath = workspace / "materials" / "M_CoatPaintD1.kiteasset";
        const auto metalPath = workspace / "materials" / "M_BrushedMetalD1.kiteasset";
        const auto ormPath = workspace / "textures" / "brushed_orm_d1.tga";
        const auto flowPath = workspace / "textures" / "brushed_flow_d1.tga";
        std::filesystem::create_directories(coatPath.parent_path());
        CHECK(WriteSolidTGA(ormPath, 217, 56, 255, 255));
        CHECK(WriteSolidTGA(flowPath, 255, 255, 0, 217));

        std::string relCoatPath, relMetalPath;
        CHECK(FileSystem::MakeAssetReference(coatPath, relCoatPath));
        CHECK(FileSystem::MakeAssetReference(metalPath, relMetalPath));

        auto buildScene = [&]() {
            auto scene = std::make_shared<Scene>();
            Entity ent = scene->CreateEntity("ParitySphere");
            ent.AddComponent<MeshInstance3D>().AssetPath = "builtin://sphere";
            ent.GetComponent<MeshInstance3D>().RHIMeshAsset = RHIMeshRegistry::Get().GetSphere();
            ent.AddComponent<MaterialComponent>();

            Entity fillLight = scene->CreateEntity("ParityFillLight");
            auto& flc = fillLight.AddComponent<DirectionalLightComponent>();
            flc.Azimuth = 0.0f;
            flc.Elevation = -90.0f;
            flc.Color = glm::vec3(0.7f);
            flc.Intensity = 1.0f;
            flc.AmbientIntensity = 0.65f;
            flc.CastShadows = false;

            Entity keyLight = scene->CreateEntity("ParityKeyLight");
            auto& dlc = keyLight.AddComponent<DirectionalLightComponent>();
            dlc.Azimuth = 45.0f;
            dlc.Elevation = 35.264f;
            dlc.Color = glm::vec3(1.0f);
            dlc.Intensity = 1.0f;
            dlc.AmbientIntensity = 0.65f;
            dlc.CastShadows = false;
            return std::pair{scene, ent};
        };

        auto syncEntityTransform = [](Entity ent, const glm::mat4& obj) {
            auto& tc = ent.GetComponent<TransformComponent>();
            tc.Translation = glm::vec3(obj[3]);
            const glm::vec3 sx(glm::length(glm::vec3(obj[0])),
                               glm::length(glm::vec3(obj[1])),
                               glm::length(glm::vec3(obj[2])));
            tc.Scale = sx;
            const glm::mat3 rot(glm::vec3(obj[0]) / sx.x, glm::vec3(obj[1]) / sx.y, glm::vec3(obj[2]) / sx.z);
            tc.Rotation = glm::normalize(glm::quat_cast(rot));
        };

        auto renderSceneView = [&](Scene& scene, MaterialGraphStudioPanel& panel, const char* name) {
            SceneRenderSettings settings = panel.GetEffectivePreviewRenderSettings();
            ViewRequest req;
            req.Kind = RenderViewKind::Main;
            req.Width = W;
            req.Height = H;
            req.Camera = panel.BuildPreviewCamera(1.0f);
            req.CameraCut = true;
            req.Settings = settings;
            req.Name = name;
            const auto res = RenderService::Get().RenderView(scene, req);
            if (!res.Success) {
                std::cerr << name << " failed: " << res.ErrorMessage << "\n";
                return std::vector<uint8_t>{};
            }
            return ReadTextureRGBA8(RenderService::Get().GetDefaultMainColorTarget(), W, H);
        };

        // 1) Fixture A: Coated paint roughness sweep (Clearcoat=1.0, ClearcoatRoughness=0.05 vs 0.55)
        auto coatDoc = MaterialGraph::Create("CoatPaintD1");
        coatDoc.CullMode = "Back";
        CHECK(MaterialGraph::Save(coatPath, coatDoc));

        {
            MaterialGraphStudioPanel panel;
            panel.UseActiveDeviceTarget();
            panel.SetAutoCompile(false);
            panel.SetPreviewSize(W, H);
            panel.SetPreviewMeshType(PreviewMeshType::Sphere);
            panel.SetPreviewEnvironmentMode(PreviewEnvironmentMode::Studio);

            std::string openErr;
            CHECK(panel.OpenDocument(coatPath, &openErr));
            // Connect BaseColor/Roughness/Metallic constants and promote PBRMasterOutput via Clearcoat defaults
            const uint64_t albedoId = panel.Session().AddNode("Constant", {180.0f, 120.0f});
            CHECK(panel.Session().SetNodeProperty(albedoId, "value", MaterialValue{MaterialValueType::Float3, {0.65f, 0.06f, 0.08f}}));
            CHECK(panel.Session().ConnectPins({albedoId, "value"}, {1, "BaseColor"}));
            CHECK(panel.Session().SetPinDefault(1, "Roughness", MaterialValue{MaterialValueType::Float, {0.45f}}));
            CHECK(panel.Session().SetPinDefault(1, "Metallic", MaterialValue{MaterialValueType::Float, {0.0f}}));
            CHECK(panel.Session().SetPinDefault(1, "Clearcoat", MaterialValue{MaterialValueType::Float, {1.0f}}));
            CHECK(panel.Session().SetPinDefault(1, "ClearcoatRoughness", MaterialValue{MaterialValueType::Float, {0.05f}}));
            CHECK(panel.SaveDocument());
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            CHECK(panel.Diagnostics().empty());
            CHECK(panel.ActivePreviewGeneration() != nullptr);
            CHECK(panel.RenderPreviewToTarget());
            const auto previewCoatGloss = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);

            auto [graphScene, graphEnt] = buildScene();
            syncEntityTransform(graphEnt, panel.GetPreviewObjectTransform());
            auto& graphMat = graphEnt.GetComponent<MaterialComponent>();
            graphMat.SetMaterialGraphAsset(UUID(coatDoc.Identity), relCoatPath);
            graphMat.CullMode = CullMode::Back;
            const auto sceneGraphCoatGloss = renderSceneView(*graphScene, panel, "D1_GraphCoatGloss");
            CHECK(PixelsMatchWithinTolerance(previewCoatGloss, sceneGraphCoatGloss));

            auto [refScene, refEnt] = buildScene();
            syncEntityTransform(refEnt, panel.GetPreviewObjectTransform());
            auto& refMat = refEnt.GetComponent<MaterialComponent>();
            refMat.AlbedoColor = glm::vec4(0.65f, 0.06f, 0.08f, 1.0f);
            refMat.Roughness = 0.45f;
            refMat.Metallic = 0.0f;
            refMat.ClearcoatStrength = 1.0f;
            refMat.ClearcoatRoughness = 0.05f;
            refMat.CullMode = CullMode::Back;
            const auto sceneRefCoatGloss = renderSceneView(*refScene, panel, "D1_RefCoatGloss");
            CHECK(PixelsMatchWithinTolerance(sceneGraphCoatGloss, sceneRefCoatGloss));

            // Sweep ClearcoatRoughness -> 0.55 and confirm both clearcoat roughness response and ForwardPBR parity
            CHECK(panel.Session().SetPinDefault(1, "ClearcoatRoughness", MaterialValue{MaterialValueType::Float, {0.55f}}));
            CHECK(panel.SaveDocument());
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            CHECK(panel.RenderPreviewToTarget());
            const auto previewCoatRough = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);
            CHECK(MeanAbsDiff(previewCoatGloss, previewCoatRough) > 0.2);

            const auto sceneGraphCoatRough = renderSceneView(*graphScene, panel, "D1_GraphCoatRough");
            CHECK(PixelsMatchWithinTolerance(previewCoatRough, sceneGraphCoatRough));
            refMat.ClearcoatRoughness = 0.55f;
            const auto sceneRefCoatRough = renderSceneView(*refScene, panel, "D1_RefCoatRough");
            CHECK(PixelsMatchWithinTolerance(sceneGraphCoatRough, sceneRefCoatRough));

            // 2) Fixture B: Brushed metal with Packed ORM & Flow/Anisotropy Split + rotation change
            auto metalDoc = MaterialGraph::Create("BrushedMetalD1");
            metalDoc.CullMode = "Back";
            CHECK(MaterialGraph::Save(metalPath, metalDoc));
            CHECK(panel.OpenDocument(metalPath, &openErr));

            CHECK(panel.Session().SetNodeSignature(1, 2)); // Coat & Anisotropy profile
            const uint64_t metalAlbedo = panel.Session().AddNode("Constant", {160.0f, 80.0f});
            CHECK(panel.Session().SetNodeProperty(metalAlbedo, "value", MaterialValue{MaterialValueType::Float3, {0.82f, 0.84f, 0.88f}}));
            CHECK(panel.Session().ConnectPins({metalAlbedo, "value"}, {1, "BaseColor"}));

            const uint64_t uvNode = panel.Session().AddNode("InputUV", {40.0f, 220.0f});
            const uint64_t ormSample = panel.Session().AddNode("SampleTexture2D", {180.0f, 180.0f});
            CHECK(panel.Session().SetNodeProperty(ormSample, "texturePath", std::string("textures/brushed_orm_d1.tga")));
            CHECK(panel.Session().SetNodeProperty(ormSample, "colorSpace", std::string("Linear")));
            const uint64_t ormSplit = panel.Session().AddNode("Split", {360.0f, 180.0f});
            CHECK(panel.Session().ConnectPins({uvNode, "uv"}, {ormSample, "uv"}));
            CHECK(panel.Session().ConnectPins({ormSample, "rgba"}, {ormSplit, "in"}));
            CHECK(panel.Session().ConnectPins({ormSplit, "r"}, {1, "AO"}));
            CHECK(panel.Session().ConnectPins({ormSplit, "g"}, {1, "Roughness"}));
            CHECK(panel.Session().ConnectPins({ormSplit, "b"}, {1, "Metallic"}));

            const uint64_t flowSample = panel.Session().AddNode("SampleTexture2D", {180.0f, 340.0f});
            CHECK(panel.Session().SetNodeProperty(flowSample, "texturePath", std::string("textures/brushed_flow_d1.tga")));
            CHECK(panel.Session().SetNodeProperty(flowSample, "colorSpace", std::string("Linear")));
            const uint64_t flowSplit = panel.Session().AddNode("Split", {360.0f, 340.0f});
            CHECK(panel.Session().ConnectPins({uvNode, "uv"}, {flowSample, "uv"}));
            CHECK(panel.Session().ConnectPins({flowSample, "rgba"}, {flowSplit, "in"}));
            CHECK(panel.Session().ConnectPins({flowSplit, "a"}, {1, "Anisotropy"}));
            CHECK(panel.Session().SetPinDefault(1, "AnisotropyRotation", MaterialValue{MaterialValueType::Float, {0.125f}}));
            CHECK(panel.SaveDocument());
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            if (!panel.Diagnostics().empty()) {
                for (const auto& d : panel.Diagnostics()) {
                    std::cerr << "D1 Metal diag [" << d.Stage << "] " << d.Code << ": " << d.Message << "\n";
                }
            }
            CHECK(panel.Diagnostics().empty());
            CHECK(panel.ActivePreviewGeneration() != nullptr);
            CHECK(panel.RenderPreviewToTarget());
            const auto previewMetal45 = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);

            graphMat.SetMaterialGraphAsset(UUID(metalDoc.Identity), relMetalPath);
            graphMat.CullMode = CullMode::Back;
            const auto sceneGraphMetal45 = renderSceneView(*graphScene, panel, "D1_GraphMetal45");
            CHECK(PixelsMatchWithinTolerance(previewMetal45, sceneGraphMetal45));

            refMat = MaterialComponent{};
            refMat.AlbedoColor = glm::vec4(0.82f, 0.84f, 0.88f, 1.0f);
            refMat.TextureMode = TextureMode::PackedORM;
            refMat.ORMPath = "textures/brushed_orm_d1.tga";
            refMat.UseORMMap = true;
            refMat.Roughness = 1.0f;
            refMat.Metallic = 1.0f;
            refMat.AOStrength = 1.0f;
            refMat.AnisotropyStrength = 1.0f;
            refMat.AnisotropyFlowPath = "textures/brushed_flow_d1.tga";
            refMat.UseAnisotropyFlowMap = true;
            refMat.AnisotropyRotation = 0.0f;
            refMat.CullMode = CullMode::Back;
            const auto sceneRefMetal45 = renderSceneView(*refScene, panel, "D1_RefMetal45");
            CHECK(PixelsMatchWithinTolerance(sceneGraphMetal45, sceneRefMetal45));

            // Rotating AnisotropyRotation alters highlight orientation cleanly
            CHECK(panel.Session().SetPinDefault(1, "AnisotropyRotation", MaterialValue{MaterialValueType::Float, {0.375f}}));
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            CHECK(panel.RenderPreviewToTarget());
            const auto previewMetal135 = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);
            CHECK(MeanAbsDiff(previewMetal45, previewMetal135) > 0.1);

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

    bool RunMatD2SheenAndSSSParity(RHIType backend, const std::filesystem::path& workspace) {
        ImGuiHeadlessContext ui;
        CHECK(InitStrictDevice(backend));
        RHIMeshRegistry::Get().Init();
        CHECK(RenderService::Get().Init());
        ScopedGpuRuntimeShutdown runtimeGuard;

        constexpr uint32_t W = 128, H = 128;
        const auto sheenPath = workspace / "materials" / "M_VelvetSheenD2.kiteasset";
        const auto sssPath = workspace / "materials" / "M_SubsurfaceD2.kiteasset";
        std::filesystem::create_directories(sheenPath.parent_path());

        std::string relSheenPath, relSSSPath;
        CHECK(FileSystem::MakeAssetReference(sheenPath, relSheenPath));
        CHECK(FileSystem::MakeAssetReference(sssPath, relSSSPath));

        auto buildStudioScene = [&]() {
            auto scene = std::make_shared<Scene>();
            Entity ent = scene->CreateEntity("ParitySphere");
            ent.AddComponent<MeshInstance3D>().AssetPath = "builtin://sphere";
            ent.GetComponent<MeshInstance3D>().RHIMeshAsset = RHIMeshRegistry::Get().GetSphere();
            ent.AddComponent<MaterialComponent>();

            Entity fillLight = scene->CreateEntity("ParityFillLight");
            auto& flc = fillLight.AddComponent<DirectionalLightComponent>();
            flc.Azimuth = 0.0f;
            flc.Elevation = -90.0f;
            flc.Color = glm::vec3(0.7f);
            flc.Intensity = 1.0f;
            flc.AmbientIntensity = 0.65f;
            flc.CastShadows = false;

            Entity keyLight = scene->CreateEntity("ParityKeyLight");
            auto& dlc = keyLight.AddComponent<DirectionalLightComponent>();
            dlc.Azimuth = 45.0f;
            dlc.Elevation = 35.264f;
            dlc.Color = glm::vec3(1.0f);
            dlc.Intensity = 1.0f;
            dlc.AmbientIntensity = 0.65f;
            dlc.CastShadows = false;
            return std::pair{scene, ent};
        };

        auto syncEntityTransform = [](Entity ent, const glm::mat4& obj) {
            auto& tc = ent.GetComponent<TransformComponent>();
            tc.Translation = glm::vec3(obj[3]);
            const glm::vec3 sx(glm::length(glm::vec3(obj[0])),
                               glm::length(glm::vec3(obj[1])),
                               glm::length(glm::vec3(obj[2])));
            tc.Scale = sx;
            const glm::mat3 rot(glm::vec3(obj[0]) / sx.x, glm::vec3(obj[1]) / sx.y, glm::vec3(obj[2]) / sx.z);
            tc.Rotation = glm::normalize(glm::quat_cast(rot));
        };

        auto renderSceneWithSettings = [&](Scene& scene, const PerspectiveCamera& cam,
                                           const SceneRenderSettings& settings, const char* name,
                                           std::vector<float>* outReflResp = nullptr,
                                           std::vector<float>* outSSSDiff = nullptr) -> std::vector<uint8_t> {
            ViewRequest req;
            req.Kind = RenderViewKind::Main;
            req.Width = W;
            req.Height = H;
            req.Camera = cam;
            req.CameraCut = true;
            req.Settings = settings;
            req.Name = name;
            std::shared_ptr<RHIViewTargets> explicitTargets;
            RHITexture* readTex = nullptr;
            if (outReflResp || outSSSDiff) {
                RHIViewTargetDesc td;
                td.Width = W;
                td.Height = H;
                td.Samples = std::max<uint8_t>(1u, settings.MSAASamples);
                td.EnableDepth = true;
                td.OwnPrimary = true;
                td.HDR = settings.EnableToneMapping || settings.EnableSSR || settings.EnableSubsurfaceScattering;
                td.FXAA = settings.EnableFXAA;
                td.EnableNormal = settings.EnableSSR || settings.EnableSubsurfaceScattering;
                td.EnableReflectionTerms = settings.EnableSSR;
                td.EnableScreenStorage = settings.EnableSSR;
                td.EnableHiZ = settings.EnableSSR;
                td.EnableSubsurface = settings.EnableSubsurfaceScattering;
                explicitTargets = std::make_shared<RHIViewTargets>();
                if (!explicitTargets->Configure(td, nullptr, nullptr, RHI::FroxelHistoryPolicy::AllowStaticFog)) {
                    std::cerr << name << " target configure failed\n";
                    return {};
                }
                req.ViewTargets = explicitTargets;
                req.ColorTarget = explicitTargets->Get(RHIViewTarget::Color);
                req.DepthTarget = explicitTargets->Get(RHIViewTarget::Depth);
                readTex = req.ColorTarget;
            }
            const auto res = RenderService::Get().RenderView(scene, req);
            if (!res.Success) {
                std::cerr << name << " failed: " << res.ErrorMessage << "\n";
                return std::vector<uint8_t>{};
            }
            if (!readTex) readTex = RenderService::Get().GetDefaultMainColorTarget();
            if (outReflResp && explicitTargets && explicitTargets->Get(RHIViewTarget::ReflectionResponse)) {
                *outReflResp = ReadTextureRGBA16F(explicitTargets->Get(RHIViewTarget::ReflectionResponse), W, H);
            }
            if (outSSSDiff && explicitTargets && explicitTargets->GetSubsurfaceDiffuse()) {
                *outSSSDiff = ReadTextureRGBA16F(explicitTargets->GetSubsurfaceDiffuse(), W, H);
            }
            return ReadTextureRGBA8(readTex, W, H);
        };

        {
            MaterialGraphStudioPanel panel;
            panel.UseActiveDeviceTarget();
            panel.SetAutoCompile(false);
            panel.SetPreviewSize(W, H);
            panel.SetPreviewMeshType(PreviewMeshType::Sphere);
            panel.SetPreviewEnvironmentMode(PreviewEnvironmentMode::Studio);

            // 1) Sheen parity (Studio Preview vs Scene Forward PSMain & PSReflectionMain vs M15 U9 built-in Sheen)
            auto sheenDoc = MaterialGraph::Create("VelvetSheenD2");
            sheenDoc.CullMode = "Back";
            CHECK(MaterialGraph::Save(sheenPath, sheenDoc));
            std::string openErr;
            CHECK(panel.OpenDocument(sheenPath, &openErr));

            CHECK(panel.Session().SetNodeSignature(1, 1)); // Sheen, SSS & Optical (13 pins)
            const uint64_t sheenAlbedo = panel.Session().AddNode("Constant", {180.0f, 100.0f});
            CHECK(panel.Session().SetNodeProperty(sheenAlbedo, "value", MaterialValue{MaterialValueType::Float3, {0.08f, 0.03f, 0.03f}}));
            CHECK(panel.Session().ConnectPins({sheenAlbedo, "value"}, {1, "BaseColor"}));
            CHECK(panel.Session().SetPinDefault(1, "Roughness", MaterialValue{MaterialValueType::Float, {0.85f}}));
            CHECK(panel.Session().SetPinDefault(1, "Metallic", MaterialValue{MaterialValueType::Float, {0.0f}}));
            CHECK(panel.Session().SetPinDefault(1, "SheenColor", MaterialValue{MaterialValueType::Float3, {1.0f, 0.85f, 0.70f}}));
            CHECK(panel.Session().SetPinDefault(1, "SheenRoughness", MaterialValue{MaterialValueType::Float, {0.30f}}));
            CHECK(panel.SaveDocument());
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            CHECK(panel.Diagnostics().empty());
            CHECK(panel.ActivePreviewGeneration() != nullptr);
            CHECK(panel.RenderPreviewToTarget());
            const auto previewSheen = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);

            auto [graphScene, graphEnt] = buildStudioScene();
            syncEntityTransform(graphEnt, panel.GetPreviewObjectTransform());
            auto& graphMat = graphEnt.GetComponent<MaterialComponent>();
            graphMat.SetMaterialGraphAsset(UUID(sheenDoc.Identity), relSheenPath);
            graphMat.CullMode = CullMode::Back;

            auto [refScene, refEnt] = buildStudioScene();
            syncEntityTransform(refEnt, panel.GetPreviewObjectTransform());
            auto& refMat = refEnt.GetComponent<MaterialComponent>();
            refMat.AlbedoColor = glm::vec4(0.08f, 0.03f, 0.03f, 1.0f);
            refMat.Roughness = 0.85f;
            refMat.Metallic = 0.0f;
            refMat.SheenEnabled = true;
            refMat.SheenColor = glm::vec3(1.0f, 0.85f, 0.70f);
            refMat.SheenRoughness = 0.30f;
            refMat.CullMode = CullMode::Back;

            const PerspectiveCamera cam = panel.BuildPreviewCamera(1.0f);
            const SceneRenderSettings previewSettings = panel.GetEffectivePreviewRenderSettings();
            CHECK(PixelsMatchWithinTolerance(previewSheen,
                renderSceneWithSettings(*graphScene, cam, previewSettings, "D2_GraphSheenPreviewParity")));

            // Forward PSMain (no SSS, no SSR) parity
            SceneRenderSettings fwdSettings = previewSettings;
            fwdSettings.EnableSubsurfaceScattering = false;
            fwdSettings.EnableSSR = false;
            fwdSettings.MSAASamples = 1;
            const auto graphSheenFwd = renderSceneWithSettings(*graphScene, cam, fwdSettings, "D2_GraphSheenFwd");
            const auto refSheenFwd = renderSceneWithSettings(*refScene, cam, fwdSettings, "D2_RefSheenFwd");
            CHECK(PixelsMatchWithinTolerance(graphSheenFwd, refSheenFwd));

            // Reflection MRT PSReflectionMain (EnableSSR = true, EnableSubsurfaceScattering = false) parity
            SceneRenderSettings reflSettings = fwdSettings;
            reflSettings.EnableSSR = true;
            std::vector<float> graphReflResp, refReflResp;
            const auto graphSheenRefl = renderSceneWithSettings(*graphScene, cam, reflSettings, "D2_GraphSheenRefl", &graphReflResp, nullptr);
            const auto refSheenRefl = renderSceneWithSettings(*refScene, cam, reflSettings, "D2_RefSheenRefl", &refReflResp, nullptr);
            CHECK(PixelsMatchWithinTolerance(graphSheenRefl, refSheenRefl));
            CHECK(!graphReflResp.empty() && FloatImagesMatch(graphReflResp, refReflResp));

            // Sweep SheenRoughness -> 0.85 alters grazing rim vs 0.08
            CHECK(panel.Session().SetPinDefault(1, "SheenRoughness", MaterialValue{MaterialValueType::Float, {0.08f}}));
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            CHECK(panel.RenderPreviewToTarget());
            const auto sheenTight = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);
            CHECK(panel.Session().SetPinDefault(1, "SheenRoughness", MaterialValue{MaterialValueType::Float, {0.85f}}));
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            CHECK(panel.RenderPreviewToTarget());
            const auto sheenWide = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);
            CHECK(MeanAbsDiff(sheenTight, sheenWide) > 0.15);

            // 2) SSS authoring: Preview EnableSubsurfaceScattering opt-in when SubsurfaceRadius > 0
            //    + Forward PSMain vs PSSSSMain vs PSReflectionSSSMain parity vs built-in M15 U9 SSS
            auto sssDoc = MaterialGraph::Create("SubsurfaceD2");
            sssDoc.CullMode = "Back";
            CHECK(MaterialGraph::Save(sssPath, sssDoc));
            CHECK(panel.OpenDocument(sssPath, &openErr));

            SceneRenderSettings scenePolicyOff;
            scenePolicyOff.EnableToneMapping = true;
            scenePolicyOff.EnableFXAA = true;
            scenePolicyOff.MSAASamples = 4;
            scenePolicyOff.EnableSubsurfaceScattering = false;
            panel.SetSceneRenderSettings(scenePolicyOff);
            panel.SetMatchSceneRenderPolicy(true);

            // Without SubsurfaceRadius > 0, MatchScene keeps SSS disabled & MSAA=4
            CHECK(panel.Session().SetNodeSignature(1, 1));
            const uint64_t skinAlbedo = panel.Session().AddNode("Constant", {180.0f, 100.0f});
            CHECK(panel.Session().SetNodeProperty(skinAlbedo, "value", MaterialValue{MaterialValueType::Float3, {0.65f, 0.62f, 0.60f}}));
            CHECK(panel.Session().ConnectPins({skinAlbedo, "value"}, {1, "BaseColor"}));
            CHECK(panel.Session().SetPinDefault(1, "Roughness", MaterialValue{MaterialValueType::Float, {0.35f}}));
            CHECK(panel.Session().SetPinDefault(1, "SubsurfaceColor", MaterialValue{MaterialValueType::Float3, {1.0f, 0.25f, 0.05f}}));
            CHECK(panel.Session().SetPinDefault(1, "SubsurfaceRadius", MaterialValue{MaterialValueType::Float, {0.0f}}));
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            CHECK(panel.RenderPreviewToTarget());
            CHECK(!panel.GetEffectivePreviewRenderSettings().EnableSubsurfaceScattering);
            CHECK(panel.GetEffectivePreviewRenderSettings().MSAASamples == 4);
            const auto previewSSSZero = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);

            // Setting SubsurfaceRadius > 0 automatically opts Preview into EnableSubsurfaceScattering=true & MSAASamples=1
            CHECK(panel.Session().SetPinDefault(1, "SubsurfaceRadius", MaterialValue{MaterialValueType::Float, {6.0f}}));
            CHECK(panel.SaveDocument());
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            CHECK(panel.Diagnostics().empty());
            CHECK(panel.RenderPreviewToTarget());
            CHECK(panel.GetEffectivePreviewRenderSettings().EnableSubsurfaceScattering);
            CHECK(panel.GetEffectivePreviewRenderSettings().MSAASamples == 1);
            const auto previewSSSOn = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);
            CHECK(MeanAbsDiff(previewSSSZero, previewSSSOn) > 0.2);

            // Match Studio mode cleanly for Preview vs Scene PSSSSMain parity
            panel.SetMatchSceneRenderPolicy(false);
            CHECK(panel.RenderPreviewToTarget());
            const auto studioPreviewSSS = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);
            const SceneRenderSettings studioSSSSettings = panel.GetEffectivePreviewRenderSettings();
            CHECK(studioSSSSettings.EnableSubsurfaceScattering && studioSSSSettings.MSAASamples == 1);

            // Side-lit key light creates a prominent shadow terminator to verify wrapped SSS & Separable blur
            auto setSideLight = [](Scene& s) {
                auto view = s.GetRegistry().view<DirectionalLightComponent>();
                for (auto e : view) {
                    auto& l = view.get<DirectionalLightComponent>(e);
                    if (l.Elevation > 0.0f) {
                        l.Azimuth = 85.0f;
                        l.Elevation = 5.0f;
                        l.Intensity = 3.5f;
                        l.AmbientIntensity = 0.02f;
                    } else {
                        l.Intensity = 0.0f;
                        l.AmbientIntensity = 0.02f;
                    }
                }
            };

            graphMat.SetMaterialGraphAsset(UUID(sssDoc.Identity), relSSSPath);
            graphMat.CullMode = CullMode::Back;
            const auto scenePreviewParitySSS = renderSceneWithSettings(*graphScene, cam, studioSSSSettings, "D2_SceneSSSStudio");
            CHECK(PixelsMatchWithinTolerance(studioPreviewSSS, scenePreviewParitySSS));

            setSideLight(*graphScene);
            setSideLight(*refScene);
            refMat = MaterialComponent{};
            refMat.AlbedoColor = glm::vec4(0.65f, 0.62f, 0.60f, 1.0f);
            refMat.Roughness = 0.35f;
            refMat.Metallic = 0.0f;
            refMat.SubsurfaceEnabled = true;
            refMat.SubsurfaceColor = glm::vec3(1.0f, 0.25f, 0.05f);
            refMat.SubsurfaceRadius = 6.0f;
            refMat.CullMode = CullMode::Back;

            // Forward wrapped SSS (PSMain: EnableSubsurfaceScattering=false)
            SceneRenderSettings sssFwdSettings = fwdSettings;
            const auto graphSSSFwd = renderSceneWithSettings(*graphScene, cam, sssFwdSettings, "D2_GraphSSSFwd");
            const auto refSSSFwd = renderSceneWithSettings(*refScene, cam, sssFwdSettings, "D2_RefSSSFwd");
            CHECK(PixelsMatchWithinTolerance(graphSSSFwd, refSSSFwd));

            // Separable SSS (PSSSSMain: EnableSubsurfaceScattering=true, EnableSSR=false)
            SceneRenderSettings sssPassSettings = fwdSettings;
            sssPassSettings.EnableSubsurfaceScattering = true;
            std::vector<float> graphSSSDiffBuf, refSSSDiffBuf;
            const auto graphSSSMain = renderSceneWithSettings(*graphScene, cam, sssPassSettings, "D2_GraphPSSSSMain", nullptr, &graphSSSDiffBuf);
            const auto refSSSMain = renderSceneWithSettings(*refScene, cam, sssPassSettings, "D2_RefPSSSSMain", nullptr, &refSSSDiffBuf);
            CHECK(PixelsMatchWithinTolerance(graphSSSMain, refSSSMain));
            CHECK(!graphSSSDiffBuf.empty() && FloatImagesMatch(graphSSSDiffBuf, refSSSDiffBuf));
            CHECK(MeanAbsDiff(graphSSSFwd, graphSSSMain) > 0.1);

            // Combined Reflection + SSS (PSReflectionSSSMain: EnableSubsurfaceScattering=true, EnableSSR=true)
            SceneRenderSettings reflSSSSettings = sssPassSettings;
            reflSSSSettings.EnableSSR = true;
            std::vector<float> graphReflSSSEnv, refReflSSSEnv, graphReflSSSDiff, refReflSSSDiff;
            const auto graphReflSSS = renderSceneWithSettings(
                *graphScene, cam, reflSSSSettings, "D2_GraphReflSSS", &graphReflSSSEnv, &graphReflSSSDiff);
            const auto refReflSSS = renderSceneWithSettings(
                *refScene, cam, reflSSSSettings, "D2_RefReflSSS", &refReflSSSEnv, &refReflSSSDiff);
            CHECK(PixelsMatchWithinTolerance(graphReflSSS, refReflSSS));
            CHECK(!graphReflSSSEnv.empty() && FloatImagesMatch(graphReflSSSEnv, refReflSSSEnv));
            CHECK(!graphReflSSSDiff.empty() && FloatImagesMatch(graphReflSSSDiff, refReflSSSDiff));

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

    bool RunMatD3RefractionAndSurfaceTypes(RHIType backend, const std::filesystem::path& workspace) {
        ImGuiHeadlessContext ui;
        CHECK(InitStrictDevice(backend));
        RHIMeshRegistry::Get().Init();
        CHECK(RenderService::Get().Init());
        ScopedGpuRuntimeShutdown runtimeGuard;

        constexpr uint32_t W = 128, H = 128;
        const auto glassPath = workspace / "materials" / "M_GlassD3.kiteasset";
        const auto cutoutPath = workspace / "materials" / "M_CutoutD3.kiteasset";
        const auto addPath = workspace / "materials" / "M_AdditiveD3.kiteasset";
        const auto stripeTexPath = workspace / "textures" / "d3_backdrop_stripes.tga";
        std::filesystem::create_directories(glassPath.parent_path());
        std::filesystem::create_directories(stripeTexPath.parent_path());

        // Write 2x2 high-contrast BGRA TGA backdrop pattern (red & green checkerboard).
        {
            std::ofstream stream(stripeTexPath, std::ios::binary);
            uint8_t header[18]{};
            header[2] = 2; header[12] = 2; header[14] = 2; header[16] = 32; header[17] = 0x28;
            stream.write(reinterpret_cast<const char*>(header), sizeof(header));
            const uint8_t px[16] = {
                0, 0, 255, 255,   0, 255, 0, 255,
                0, 255, 0, 255,   0, 0, 255, 255
            };
            stream.write(reinterpret_cast<const char*>(px), sizeof(px));
        }

        std::string relGlassPath, relCutoutPath, relAddPath;
        CHECK(FileSystem::MakeAssetReference(glassPath, relGlassPath));
        CHECK(FileSystem::MakeAssetReference(cutoutPath, relCutoutPath));
        CHECK(FileSystem::MakeAssetReference(addPath, relAddPath));

        auto buildScene = [&]() {
            auto scene = std::make_shared<Scene>();
            Entity keyLight = scene->CreateEntity("D3KeyLight");
            auto& dlc = keyLight.AddComponent<DirectionalLightComponent>();
            dlc.Azimuth = 30.0f;
            dlc.Elevation = 35.0f;
            dlc.Color = glm::vec3(1.0f);
            dlc.Intensity = 1.5f;
            dlc.AmbientIntensity = 0.25f;
            dlc.CastShadows = false;

            Entity backdrop = scene->CreateEntity("D3Backdrop");
            backdrop.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
            backdrop.GetComponent<MeshInstance3D>().RHIMeshAsset = RHIMeshRegistry::Get().GetCube();
            backdrop.GetComponent<TransformComponent>().Translation = {0.0f, 0.0f, -0.5f};
            backdrop.GetComponent<TransformComponent>().Scale = {4.0f, 4.0f, 0.2f};
            auto& bm = backdrop.AddComponent<MaterialComponent>();
            bm.AlbedoPath = "textures/d3_backdrop_stripes.tga";
            bm.UseAlbedoMap = true;
            bm.AlbedoColor = glm::vec4(1.0f);
            bm.EnableSpecularHighlights = false;
            bm.EnableEnvironmentReflections = false;

            Entity subject = scene->CreateEntity("D3Subject");
            subject.AddComponent<MeshInstance3D>().AssetPath = "builtin://sphere";
            subject.GetComponent<MeshInstance3D>().RHIMeshAsset = RHIMeshRegistry::Get().GetSphere();
            subject.GetComponent<TransformComponent>().Translation = {0.0f, 0.0f, 0.8f};
            subject.GetComponent<TransformComponent>().Scale = glm::vec3(0.7f);
            subject.AddComponent<MaterialComponent>();
            return std::tuple{scene, subject, backdrop};
        };

        PerspectiveCamera cam(45.0f, 1.0f, 0.1f, 50.0f);
        cam.SetPosition({0.0f, 0.0f, 3.0f});
        cam.SetRotation({0.0f, 0.0f, 0.0f});

        SceneRenderSettings baseSettings;
        baseSettings.EnableToneMapping = true;
        baseSettings.EnableFXAA = false;
        baseSettings.MSAASamples = 1;
        baseSettings.EnableShadows = false;
        baseSettings.EnableSkybox = false;

        auto renderScene = [&](Scene& s, const SceneRenderSettings& st, const char* name, RenderResult* outRes = nullptr) {
            ViewRequest req;
            req.Kind = RenderViewKind::Main;
            req.Width = W;
            req.Height = H;
            req.Camera = cam;
            req.CameraCut = true;
            req.Settings = st;
            req.Name = name;
            const auto res = RenderService::Get().RenderView(s, req);
            if (outRes) *outRes = res;
            if (!res.Success) {
                std::cerr << name << " failed: " << res.ErrorMessage << "\n";
                return std::vector<uint8_t>{};
            }
            return ReadTextureRGBA8(RenderService::Get().GetDefaultMainColorTarget(), W, H);
        };

        // 1) Transparent glass refraction, tint, Beer-Lambert absorption, Cauchy dispersion,
        //    neutral IOR=1.0, foreground depth rejection, MSAA>1x fallback & Studio Preview backdrop.
        {
            MaterialGraphStudioPanel panel;
            panel.UseActiveDeviceTarget();
            panel.SetAutoCompile(false);
            panel.SetPreviewSize(W, H);
            panel.SetPreviewMeshType(PreviewMeshType::Sphere);
            panel.SetPreviewEnvironmentMode(PreviewEnvironmentMode::Studio);

            auto glassDoc = MaterialGraph::Create("GlassD3");
            glassDoc.SurfaceType = "Transparent";
            glassDoc.DepthWrite = false;
            glassDoc.CullMode = "Back";
            CHECK(MaterialGraph::Save(glassPath, glassDoc));

            std::string openErr;
            CHECK(panel.OpenDocument(glassPath, &openErr));
            CHECK(panel.IsPreviewBackdropActive());

            CHECK(panel.Session().SetNodeSignature(1, 4));
            const uint64_t glassColor = panel.Session().AddNode("Constant", {180.0f, 80.0f});
            CHECK(panel.Session().SetNodeProperty(glassColor, "value", MaterialValue{MaterialValueType::Float3, {1.0f, 1.0f, 1.0f}}));
            CHECK(panel.Session().ConnectPins({glassColor, "value"}, {1, "BaseColor"}));
            CHECK(panel.Session().SetPinDefault(1, "Roughness", MaterialValue{MaterialValueType::Float, {0.08f}}));
            CHECK(panel.Session().SetPinDefault(1, "Metallic", MaterialValue{MaterialValueType::Float, {0.0f}}));
            CHECK(panel.Session().SetPinDefault(1, "Opacity", MaterialValue{MaterialValueType::Float, {0.1f}}));
            CHECK(panel.Session().SetPinDefault(1, "RefractionStrength", MaterialValue{MaterialValueType::Float, {0.0f}}));
            CHECK(panel.Session().SetPinDefault(1, "Thickness", MaterialValue{MaterialValueType::Float, {1.0f}}));
            CHECK(panel.Session().SetPinDefault(1, "IOR", MaterialValue{MaterialValueType::Float, {1.5f}}));
            CHECK(panel.SaveDocument());
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            CHECK(panel.Diagnostics().empty());
            CHECK(panel.RenderPreviewToTarget());
            CHECK(panel.GetEffectivePreviewRenderSettings().MSAASamples == 1);

            auto [graphScene, graphEnt, graphBg] = buildScene();
            (void)graphBg;
            auto& graphMat = graphEnt.GetComponent<MaterialComponent>();
            graphMat.SetMaterialGraphAsset(UUID(glassDoc.Identity), relGlassPath);

            auto [refScene, refEnt, refBg] = buildScene();
            (void)refBg;
            auto& refMat = refEnt.GetComponent<MaterialComponent>();
            refMat.SurfaceType = SurfaceType::Transparent;
            refMat.DepthWrite = false;
            refMat.CullMode = CullMode::Back;
            refMat.AlbedoColor = glm::vec4(1.0f, 1.0f, 1.0f, 0.1f);
            refMat.Roughness = 0.08f;
            refMat.Metallic = 0.0f;
            refMat.RefractionEnabled = false;
            refMat.RefractionStrength = 0.0f;
            refMat.RefractionIOR = 1.5f;
            refMat.RefractionThickness = 1.0f;

            // a) RefractionStrength=0 (no absorption/dispersion) -> plain alpha blend parity vs ForwardPBR
            RenderResult straightRes;
            const auto graphStraight = renderScene(*graphScene, baseSettings, "D3_GraphStraight", &straightRes);
            const auto refStraight = renderScene(*refScene, baseSettings, "D3_RefStraight");
            auto hasMaterialFallback = [](const RenderResult& r) {
                for (const auto& f : r.Fallbacks) {
                    if (f.find("refraction") != std::string::npos || f.find("Refraction") != std::string::npos ||
                        f.find("MG_") != std::string::npos || f.find("CUSTOM_") != std::string::npos ||
                        f.find("OpenGL") != std::string::npos || f.find("Graph") != std::string::npos) {
                        std::cerr << "Unexpected material/refraction fallback: " << f << "\n";
                        return true;
                    }
                }
                return false;
            };
            CHECK(!hasMaterialFallback(straightRes));
            CHECK(PixelsMatchWithinTolerance(graphStraight, refStraight));

            // b) RefractionStrength=1.0 bends background stripes & matches ForwardPBR
            CHECK(panel.Session().SetPinDefault(1, "RefractionStrength", MaterialValue{MaterialValueType::Float, {1.0f}}));
            CHECK(panel.SaveDocument());
            panel.RequestAsyncCompile(true);
            panel.FlushAsyncCompile();
            CHECK(panel.RenderPreviewToTarget());
            const auto previewBent = ReadTextureRGBA8(panel.GetPreviewColorTexture(), W, H);
            CHECK(!previewBent.empty());

            const auto graphBent = renderScene(*graphScene, baseSettings, "D3_GraphBent");
            refMat.RefractionEnabled = true;
            refMat.RefractionStrength = 1.0f;
            const auto refBent = renderScene(*refScene, baseSettings, "D3_RefBent");
            CHECK(MeanAbsDiff(graphBent, graphStraight) > 2.0);
            CHECK(PixelsMatchWithinTolerance(graphBent, refBent));

            // c) Neutral IOR = 1.0 does not distort background
            auto [plainBgScene, plainBgSubject, plainBgQuad] = buildScene();
            (void)plainBgQuad;
            plainBgScene->DestroyEntity(plainBgSubject);
            const auto backdropOnly = renderScene(*plainBgScene, baseSettings, "D3_BackdropOnly");

            CHECK(panel.Session().SetPinDefault(1, "IOR", MaterialValue{MaterialValueType::Float, {1.0f}}));
            CHECK(panel.SaveDocument());
            const auto graphIOROne = renderScene(*graphScene, baseSettings, "D3_GraphIOR1");
            refMat.RefractionIOR = 1.0f;
            const auto refIOROne = renderScene(*refScene, baseSettings, "D3_RefIOR1");
            CHECK(PixelsMatchWithinTolerance(graphIOROne, refIOROne));
            uint8_t centerIORMaxDiff = 0;
            for (uint32_t y = 48; y < 80; ++y) {
                for (uint32_t x = 48; x < 80; ++x) {
                    const size_t idx = (static_cast<size_t>(y) * W + x) * 4u;
                    for (uint32_t ch = 0; ch < 3; ++ch) {
                        const uint8_t d = static_cast<uint8_t>(std::abs(
                            static_cast<int>(graphIOROne[idx + ch]) - static_cast<int>(backdropOnly[idx + ch])));
                        if (d > centerIORMaxDiff) centerIORMaxDiff = d;
                    }
                }
            }
            CHECK(centerIORMaxDiff <= 2);
            CHECK(MeanAbsDiff(graphBent, backdropOnly) > 2.0);

            // d) Tinted glass attenuates transmitted red & matches ForwardPBR
            CHECK(panel.Session().SetPinDefault(1, "IOR", MaterialValue{MaterialValueType::Float, {1.5f}}));
            CHECK(panel.Session().SetPinDefault(1, "RefractionTint", MaterialValue{MaterialValueType::Float3, {0.1f, 1.0f, 0.1f}}));
            CHECK(panel.SaveDocument());
            const auto graphTinted = renderScene(*graphScene, baseSettings, "D3_GraphTinted");
            refMat.RefractionIOR = 1.5f;
            refMat.RefractionTint = {0.1f, 1.0f, 0.1f};
            const auto refTinted = renderScene(*refScene, baseSettings, "D3_RefTinted");
            CHECK(PixelsMatchWithinTolerance(graphTinted, refTinted));
            CHECK(SumCenterPatch(graphTinted, W, H, 0) < SumCenterPatch(graphBent, W, H, 0));

            // e) Beer-Lambert AbsorptionColor + Cauchy Dispersion parity
            CHECK(panel.Session().SetPinDefault(1, "RefractionTint", MaterialValue{MaterialValueType::Float3, {1.0f, 1.0f, 1.0f}}));
            CHECK(panel.Session().SetPinDefault(1, "AbsorptionColor", MaterialValue{MaterialValueType::Float3, {2.0f, 0.2f, 0.2f}}));
            CHECK(panel.Session().SetPinDefault(1, "Dispersion", MaterialValue{MaterialValueType::Float, {0.8f}}));
            CHECK(panel.SaveDocument());
            const auto graphAbsDisp = renderScene(*graphScene, baseSettings, "D3_GraphAbsDisp");
            refMat.RefractionTint = {1.0f, 1.0f, 1.0f};
            refMat.AbsorptionEnabled = true;
            refMat.AbsorptionColor = {2.0f, 0.2f, 0.2f};
            refMat.Dispersion = 0.8f;
            const auto refAbsDisp = renderScene(*refScene, baseSettings, "D3_RefAbsDisp");
            CHECK(PixelsMatchWithinTolerance(graphAbsDisp, refAbsDisp));
            CHECK(MeanAbsDiff(graphAbsDisp, graphBent) > 2.0);

            // f) Foreground occluder depth rejection parity
            auto addFrontOccluder = [&](Scene& s) {
                Entity occ = s.CreateEntity("D3ForegroundOccluder");
                occ.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
                occ.GetComponent<MeshInstance3D>().RHIMeshAsset = RHIMeshRegistry::Get().GetCube();
                occ.GetComponent<TransformComponent>().Translation = {0.32f, 0.0f, 1.55f};
                occ.GetComponent<TransformComponent>().Scale = {0.18f, 0.8f, 0.12f};
                auto& om = occ.AddComponent<MaterialComponent>();
                om.AlbedoColor = {0.0f, 0.0f, 1.0f, 1.0f};
                om.EnableSpecularHighlights = false;
                om.EnableEnvironmentReflections = false;
            };
            addFrontOccluder(*graphScene);
            addFrontOccluder(*refScene);
            const auto graphOccluded = renderScene(*graphScene, baseSettings, "D3_GraphDepthReject");
            const auto refOccluded = renderScene(*refScene, baseSettings, "D3_RefDepthReject");
            CHECK(PixelsMatchWithinTolerance(graphOccluded, refOccluded));

            // g) MSAA > 1x fallback: emits diagnostic & falls back cleanly to alpha blending
            SceneRenderSettings msaaSettings = baseSettings;
            msaaSettings.MSAASamples = 4;
            RenderResult msaaRes;
            const auto graphMSAA = renderScene(*graphScene, msaaSettings, "D3_GraphMSAAFallback", &msaaRes);
            const auto refMSAA = renderScene(*refScene, msaaSettings, "D3_RefMSAAFallback");
            CHECK(msaaRes.UsedFallback);
            bool hasRefractFallbackDiag = false;
            for (const auto& f : msaaRes.Fallbacks) {
                if (f.find("refraction") != std::string::npos || f.find("Refraction") != std::string::npos) {
                    hasRefractFallbackDiag = true;
                }
            }
            CHECK(hasRefractFallbackDiag);
            CHECK(PixelsMatchWithinTolerance(graphMSAA, refMSAA));

            // 2) Cutout discard + Additive blend parity
            auto cutoutDoc = MaterialGraph::Create("CutoutD3");
            cutoutDoc.SurfaceType = "Cutout";
            cutoutDoc.CullMode = "None";
            CHECK(MaterialGraph::Save(cutoutPath, cutoutDoc));
            CHECK(panel.OpenDocument(cutoutPath, &openErr));
            const uint64_t cutColor = panel.Session().AddNode("Constant", {180.0f, 80.0f});
            CHECK(panel.Session().SetNodeProperty(cutColor, "value", MaterialValue{MaterialValueType::Float3, {0.1f, 0.2f, 0.9f}}));
            CHECK(panel.Session().ConnectPins({cutColor, "value"}, {1, "BaseColor"}));
            CHECK(panel.Session().SetPinDefault(1, "Opacity", MaterialValue{MaterialValueType::Float, {0.2f}}));
            CHECK(panel.SaveDocument());

            auto [stScene, stEnt, stBg] = buildScene();
            (void)stBg;
            auto& stMat = stEnt.GetComponent<MaterialComponent>();
            stMat.SetMaterialGraphAsset(UUID(cutoutDoc.Identity), relCutoutPath);
            const auto bgOnly = renderScene(*stScene, baseSettings, "D3_CutoutDiscarded");

            CHECK(panel.Session().SetPinDefault(1, "Opacity", MaterialValue{MaterialValueType::Float, {0.85f}}));
            CHECK(panel.SaveDocument());
            const auto cutoutOpaque = renderScene(*stScene, baseSettings, "D3_CutoutPassed");
            CHECK(SumCenterPatch(cutoutOpaque, W, H, 2) > SumCenterPatch(bgOnly, W, H, 2) + 5000);

            auto addDoc = MaterialGraph::Create("AdditiveD3");
            addDoc.SurfaceType = "Additive";
            addDoc.DepthWrite = false;
            addDoc.CullMode = "Back";
            CHECK(MaterialGraph::Save(addPath, addDoc));
            CHECK(panel.OpenDocument(addPath, &openErr));
            const uint64_t addEmit = panel.Session().AddNode("Constant", {180.0f, 120.0f});
            CHECK(panel.Session().SetNodeProperty(addEmit, "value", MaterialValue{MaterialValueType::Float3, {0.0f, 0.8f, 0.0f}}));
            CHECK(panel.Session().ConnectPins({addEmit, "value"}, {1, "Emission"}));
            CHECK(panel.Session().SetPinDefault(1, "Opacity", MaterialValue{MaterialValueType::Float, {0.5f}}));
            CHECK(panel.SaveDocument());

            stMat.SetMaterialGraphAsset(UUID(addDoc.Identity), relAddPath);
            const auto graphAdditive = renderScene(*stScene, baseSettings, "D3_GraphAdditive");

            auto [addRefScene, addRefEnt, addRefBg] = buildScene();
            (void)addRefBg;
            auto& addRefMat = addRefEnt.GetComponent<MaterialComponent>();
            addRefMat.SurfaceType = SurfaceType::Additive;
            addRefMat.DepthWrite = false;
            addRefMat.AlbedoColor = glm::vec4(1.0f, 1.0f, 1.0f, 0.5f);
            addRefMat.EmissionColor = glm::vec3(0.0f, 0.8f, 0.0f);
            addRefMat.EmissionIntensity = 1.0f;
            const auto refAdditive = renderScene(*addRefScene, baseSettings, "D3_RefAdditive");
            CHECK(PixelsMatchWithinTolerance(graphAdditive, refAdditive));
            CHECK(SumCenterPatch(graphAdditive, W, H, 1) > SumCenterPatch(bgOnly, W, H, 1) + 2000);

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
        std::cerr << "Usage: KiteMaterialGraphStudioGPUTests <dx12|vulkan> [all|mat-c1|mat-c2|mat-d1|mat-d2|mat-d3]\n";
        return 2;
    }
    Kite::Tests::InitializeWorkspace();
    const std::string backendArg = argv[1];
    const std::string mode = (argc >= 3) ? argv[2] : "all";
    RHIType backend = RHIType::Direct3D12;
    if (backendArg == "vulkan") backend = RHIType::Vulkan;
    else if (backendArg != "dx12") {
        std::cerr << "Unknown backend: " << backendArg << "\n";
        return 2;
    }

    const auto workspace = std::filesystem::temp_directory_path() /
        ("kite_mg_studio_gpu_" + backendArg + "_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(workspace);
    Kite::FileSystem::SetAssetDirectory(workspace);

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
        if (ok && (mode == "all" || mode == "mat-d1")) {
            ok = RunMatD1ClearcoatAnisotropyParity(backend, workspace);
            std::cout << (ok ? "PASS " : "FAIL ") << "MAT-D1 GPU Clearcoat & Anisotropy parity (" << backendArg << ")\n";
        }
        if (ok && (mode == "all" || mode == "mat-d2")) {
            ok = RunMatD2SheenAndSSSParity(backend, workspace);
            std::cout << (ok ? "PASS " : "FAIL ") << "MAT-D2 GPU Sheen & SSS parity (" << backendArg << ")\n";
        }
        if (ok && (mode == "all" || mode == "mat-d3")) {
            ok = RunMatD3RefractionAndSurfaceTypes(backend, workspace);
            std::cout << (ok ? "PASS " : "FAIL ") << "MAT-D3 GPU Refraction, Cutout & Additive parity (" << backendArg << ")\n";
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
