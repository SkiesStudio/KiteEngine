#include "VFXTestHarness.hpp"
#include "TestWorkspace.hpp"

#include <Axle/VFXStudioPanel.hpp>
#include <Axle/VFXEditorPanel.hpp>
#include <Axle/SceneHierarchyPanel.hpp>
#include <Axle/VFXAssetCodec.hpp>
#include <Axle/ParticleEffectDefinition.hpp>
#include <Axle/ParticleModules.hpp>
#include <Axle/Scene.hpp>
#include <Axle/Entity.hpp>
#include <Axle/VFXComponents.hpp>
#include <Axle/SceneVFXSystem.hpp>
#include <Axle/ImGuiLayer.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/RenderService.hpp>
#include <Axle/RHIMeshRegistry.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHITexture.hpp>
#include <Axle/RHI/RHIBuffer.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <Axle/RHI/RHIDiagnostics.hpp>

#include <imgui.h>
#include <imgui_internal.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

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
            io.DeltaTime = 1.0f / 60.0f;
            unsigned char* pixels = nullptr;
            int width = 0;
            int height = 0;
            io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
            io.Fonts->SetTexID((ImTextureID)1);
        }

        ~ImGuiHeadlessContext() {
            ImGui::DestroyContext(Context);
            ImGui::SetCurrentContext(Previous);
        }
    };

    bool TestStudioModesAndWorkspaceRender() {
        static_assert(std::is_same_v<VFXEditorPanel, VFXStudioPanel>,
                      "VFXEditorPanel compatibility alias must resolve to VFXStudioPanel");

        ImGuiHeadlessContext ui;
        VFXStudioPanel panel;
        panel.NewDocument("StudioModeTest");
        panel.AddEmitterStack("PrimaryEmitter");

        const VFXStudioMode modes[] = {
            VFXStudioMode::Stack,
            VFXStudioMode::Graph,
            VFXStudioMode::Diagnostics
        };

        for (VFXStudioMode mode : modes) {
            panel.SetMode(mode);
            VFX_TEST_CHECK(panel.GetMode() == mode, "SetMode updates VFXStudioMode");
            for (int f = 0; f < 2; ++f) {
                ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
                ImGui::NewFrame();
                panel.RenderWorkspaceView(ImVec2(0.0f, 0.0f), ImVec2(1400.0f, 900.0f), "TestStudioTab1");
                ImGui::Render();
                VFX_TEST_CHECK(ui.Context->ErrorCountCurrentFrame == 0,
                               "VFXStudioPanel RenderWorkspaceView produces zero ImGui frame errors");
            }
        }
        panel.Shutdown();
        return true;
    }

    bool TestDocumentLifecycleSaveRelocateDiscard() {
        VFXTests::ScopedTempDir temp("axle_vfx_studio_doc");
        const auto firstPath = temp.Path / "studio_effect.axleasset";
        const auto relocatedPath = temp.Path / "studio_effect_moved.axleasset";

        VFXStudioPanel panel;
        panel.NewDocument("StudioDoc");
        panel.AddEmitterStack("MainBurst");
        auto cfg = panel.GetConfig();
        cfg.EmissionRate = 35.0f;
        cfg.StartSize = {2.5f, 2.5f};
        panel.SetEmitterConfig(cfg);

        VFX_TEST_CHECK(panel.IsDirty(), "Authoring edits mark VFXStudioPanel dirty");
        VFX_TEST_CHECK(!panel.GetCurrentPath().has_value(), "Unsaved doc has no file path");
        VFX_TEST_CHECK(panel.GetWorkspaceTitle().find("StudioDoc") != std::string::npos,
                       "Workspace title reflects document name");

        std::string saveErr;
        VFX_TEST_CHECK(panel.SaveDocumentAs(firstPath, &saveErr), "SaveDocumentAs succeeds: " + saveErr);
        VFX_TEST_CHECK(!panel.IsDirty(), "Save clears dirty state");
        VFX_TEST_CHECK(panel.GetCurrentPath().has_value() && *panel.GetCurrentPath() == firstPath,
                       "GetCurrentPath returns saved file path");

        ParticleEffectDefinition diskDef;
        uint64_t diskUUID = 0;
        VFX_TEST_CHECK(VFXAssetCodec::LoadFromFile(firstPath.string(), diskDef, &diskUUID, nullptr, true),
                       "Saved VFX asset loads with persistent UUID");
        VFX_TEST_CHECK(diskUUID != 0, "Saved VFX asset has non-zero UUID");
        VFX_TEST_CHECK(diskDef.Emitters.size() == 1 && diskDef.Emitters[0].Config.EmissionRate == 35.0f,
                       "Saved VFX asset preserves emitter config");

        std::error_code ec;
        std::filesystem::rename(firstPath, relocatedPath, ec);
        VFX_TEST_CHECK(!ec, "Rename saved asset on disk for RelocateCleanDocument");
        panel.RelocateCleanDocument(relocatedPath);
        VFX_TEST_CHECK(panel.GetCurrentPath().has_value() && *panel.GetCurrentPath() == relocatedPath,
                       "Clean document relocates to updated path");
        VFX_TEST_CHECK(!panel.IsDirty(), "RelocateCleanDocument keeps clean state");

        auto dirtyCfg = panel.GetConfig();
        dirtyCfg.EmissionRate = 99.0f;
        panel.SetEmitterConfig(dirtyCfg);
        VFX_TEST_CHECK(panel.IsDirty(), "Editing after save marks document dirty again");
        panel.RelocateCleanDocument(firstPath);
        VFX_TEST_CHECK(panel.GetCurrentPath().has_value() && *panel.GetCurrentPath() == relocatedPath,
                       "Dirty document ignores RelocateCleanDocument");

        std::string discardErr;
        VFX_TEST_CHECK(panel.DiscardChanges(&discardErr), "DiscardChanges succeeds: " + discardErr);
        VFX_TEST_CHECK(!panel.IsDirty(), "DiscardChanges clears dirty flag");
        VFX_TEST_CHECK(panel.GetConfig().EmissionRate == 35.0f,
                       "DiscardChanges reloads authored values from disk");

        panel.Shutdown();
        return true;
    }

    bool TestPreviewTelemetryParityWithScene() {
        VFXStudioPanel panel;
        panel.NewDocument("TelemetryParity");
        panel.AddEmitterStack("ParityBurst");
        auto cfg = ParticleEmitterConfig::CreateNeutral();
        cfg.EmissionRate = 0.0f;
        cfg.Lifetime = {5.0f, 5.0f};
        cfg.InitialSpeed = {1.0f, 1.0f};
        cfg.StartSize = {1.0f, 1.0f};
        panel.SetEmitterConfig(cfg);
        panel.TriggerBurst(12);
        panel.PlayPreview();
        panel.OnUpdate(1.0f / 60.0f);

        const VFXRuntimeTelemetry previewTel = panel.GetPreviewTelemetry();
        VFX_TEST_CHECK(previewTel.AliveParticles == 12,
                       "Preview telemetry reports exact 12 alive burst particles");
        VFX_TEST_CHECK(previewTel.ActiveInstances >= 1,
                       "Preview telemetry reports active instance count");

        Scene scene;
        Entity entity = scene.CreateEntity("SceneParityVFX");
        auto& comp = entity.AddComponent<VFXComponent>();
        comp.BindingMode = VFXBindingMode::Inline;
        comp.InlineDefinition = panel.GetDocument().GetDefinition();
        comp.AutoPlay = true;

        const auto handle = scene.GetVFXSystem().EnsureInstance(scene, static_cast<entt::entity>(entity));
        VFX_TEST_CHECK(handle.IsValid(), "Scene VFX instance handle valid");
        scene.GetVFXSystem().EmitBurst(handle, 12);
        scene.GetVFXSystem().TickFixed(scene, 1.0f / 60.0f, nullptr);

        const VFXRuntimeTelemetry& sceneTel = scene.GetVFXSystem().GetTelemetry();
        VFX_TEST_CHECK(sceneTel.AliveParticles == previewTel.AliveParticles,
                       "Studio preview and scene VFX telemetry report matching AliveParticles");

        panel.Shutdown();
        return true;
    }

    bool TestMultiTabIsolationAndBackgroundTick() {
        ImGuiHeadlessContext ui;
        Scene scene;
        Entity sceneEnt = scene.CreateEntity("SceneIsolationCheck");
        auto& comp = sceneEnt.AddComponent<VFXComponent>();
        comp.BindingMode = VFXBindingMode::Inline;
        EmitterDefinition ed;
        ed.Id = "scene_em";
        ed.Name = "SceneEmitter";
        ed.Config = ParticleEmitterConfig::CreateNeutral();
        ed.Config.EmissionRate = 0.0f;
        comp.InlineDefinition.Emitters.push_back(ed);
        const auto sceneHandle = scene.GetVFXSystem().EnsureInstance(scene, static_cast<entt::entity>(sceneEnt));
        scene.GetVFXSystem().EmitBurst(sceneHandle, 5);

        VFXStudioPanel tabA;
        VFXStudioPanel tabB;
        tabA.SetSceneContext(&scene);
        tabB.SetSceneContext(&scene);

        tabA.NewDocument("EffectA");
        tabA.AddEmitterStack("TabAEmitter");
        auto cfgA = ParticleEmitterConfig::CreateNeutral();
        cfgA.EmissionRate = 0.0f;
        cfgA.Lifetime = {5.0f, 5.0f};
        tabA.SetEmitterConfig(cfgA);
        tabA.TriggerBurst(3);

        tabB.NewDocument("EffectB");
        tabB.AddEmitterStack("TabBEmitter");
        auto cfgB = ParticleEmitterConfig::CreateNeutral();
        cfgB.EmissionRate = 10.0f;
        cfgB.Lifetime = {5.0f, 5.0f};
        tabB.SetEmitterConfig(cfgB);

        ImGui::NewFrame();
        tabA.RenderWorkspaceView(ImVec2(0.0f, 0.0f), ImVec2(700.0f, 800.0f), "VFX_Tab_A");
        tabB.RenderWorkspaceView(ImVec2(710.0f, 0.0f), ImVec2(700.0f, 800.0f), "VFX_Tab_B");
        ImGui::Render();
        VFX_TEST_CHECK(ui.Context->ErrorCountCurrentFrame == 0,
                       "Two VFXStudioPanel tabs render simultaneously with zero ImGui errors");
        VFX_TEST_CHECK(tabA.GetCurrentEmitterStack()->Name == "TabAEmitter" &&
                       tabB.GetCurrentEmitterStack()->Name == "TabBEmitter",
                       "Simultaneous studio tabs isolate emitter stacks cleanly");

        tabB.PausePreview();
        for (int i = 0; i < 4; ++i) tabB.TickBackground();
        VFX_TEST_CHECK(tabB.GetBackgroundTickCount() == 0,
                       "Paused background VFX tab performs zero simulation ticks");

        tabB.PlayPreview();
        tabB.TickBackground();
        const uint64_t ticksAfterFirst = tabB.GetBackgroundTickCount();
        VFX_TEST_CHECK(ticksAfterFirst == 1, "Playing background tab advances first throttled tick");
        // Calling immediately again should be throttled (well below 100ms threshold)
        tabB.TickBackground();
        VFX_TEST_CHECK(tabB.GetBackgroundTickCount() == ticksAfterFirst,
                       "Rapid consecutive background ticks are throttled");

        std::this_thread::sleep_for(std::chrono::milliseconds(115));
        tabB.TickBackground();
        VFX_TEST_CHECK(tabB.GetBackgroundTickCount() == 2,
                       "Background tab resumes throttled tick after cooldown");
        VFX_TEST_CHECK(tabA.GetPreviewTelemetry().AliveParticles == 3,
                       "Background ticks in Tab B never touch Tab A preview state");
        VFX_TEST_CHECK(scene.GetVFXSystem().GetActiveParticleCount(sceneHandle) == 5,
                       "Background ticks in Tab B never touch Scene VFX pools");

        tabA.Shutdown();
        tabB.Shutdown();
        return true;
    }

    bool TestEntityInspectorAndAssetInspectorVFXCard() {
        VFXTests::ScopedTempDir temp("axle_vfx_inspector_card");
        const auto assetPath = temp.Path / "inspected_effect.axleasset";

        ParticleEffectDefinition authored;
        authored.SchemaVersion = 3;
        authored.Name = "InspectedEffect";
        EmitterDefinition em;
        em.Id = "em_main";
        em.Name = "CardEmitter";
        em.RequestedRoute = VFXExecutionRoute::CPU;
        em.OutputKind = VFXOutputKind::Billboard;
        em.Config = ParticleEmitterConfig::CreateNeutral();
        em.Config.EmissionRate = 22.0f;
        authored.Emitters.push_back(em);
        VFX_TEST_CHECK(VFXAssetCodec::SaveToFile(assetPath.string(), authored),
                       "Save inspected VFX .axleasset");

        Scene scene;
        Entity fxEntity = scene.CreateEntity("VFXTestEntity");
        auto& comp = fxEntity.AddComponent<VFXComponent>();
        comp.BindingMode = VFXBindingMode::Inline;
        comp.InlineDefinition = authored;
        comp.AutoPlay = false;
        comp.Visible = true;
        comp.MaxRenderDistance = 42.0f;
        comp.Priority = 5;
        comp.OffscreenPolicy = VFXOffscreenPolicy::SleepAfterDrain;

        VFXStudioPanel studio;
        studio.SetSceneContext(&scene);
        studio.OpenEntityEffect(fxEntity);
        auto edited = studio.GetConfig();
        edited.EmissionRate = 48.0f;
        studio.SetEmitterConfig(edited);
        VFX_TEST_CHECK(studio.ApplyToSelectedEntity(), "ApplyToSelectedEntity updates VFXComponent");

        const auto& updatedComp = fxEntity.GetComponent<VFXComponent>();
        VFX_TEST_CHECK(!updatedComp.InlineDefinition.Emitters.empty() &&
                       updatedComp.InlineDefinition.Emitters[0].Config.EmissionRate == 48.0f,
                       "ApplyToSelectedEntity pushes edited emitter rate to component");
        VFX_TEST_CHECK(updatedComp.MaxRenderDistance == 42.0f &&
                       updatedComp.Priority == 5 &&
                       updatedComp.OffscreenPolicy == VFXOffscreenPolicy::SleepAfterDrain,
                       "ApplyToSelectedEntity preserves component scalability policy fields");

        ImGuiHeadlessContext ui;
        SceneHierarchyPanel inspector(&scene);
        bool openAssetCallbackWired = false;
        inspector.SetOpenVFXAssetCallback([&](const std::filesystem::path& p) {
            openAssetCallbackWired = (p == assetPath);
        });
        inspector.SetSelectedAsset(assetPath);
        for (int f = 0; f < 3; ++f) {
            ImGui::NewFrame();
            inspector.OnImGuiRender();
            ImGui::Render();
            VFX_TEST_CHECK(ui.Context->ErrorCountCurrentFrame == 0,
                           "AssetInspector VFX card renders cleanly with zero ImGui errors");
        }
        (void)openAssetCallbackWired;

        inspector.SetSelectedEntity(fxEntity);
        for (int f = 0; f < 2; ++f) {
            ImGui::NewFrame();
            inspector.OnImGuiRender();
            ImGui::Render();
            VFX_TEST_CHECK(ui.Context->ErrorCountCurrentFrame == 0,
                           "EntityInspector VFX component UI renders cleanly with zero ImGui errors");
        }

        studio.Shutdown();
        return true;
    }

    bool TestGPUStudioWorkspaceRender(RHIType backend) {
        RHIDeviceDesc desc;
        desc.PreferredBackend = backend;
        desc.AllowFallback = false;
        desc.EnableValidation = true;
        desc.EnableNRIValidation = true;
        desc.Headless = true;
        VFX_TEST_CHECK(RHIDevice::Get().Init(desc) &&
                       RHIDevice::Get().IsNativeReady() &&
                       RHIDevice::Get().GetBackend() == backend,
                       "Strict headless RHI device initializes for VFXStudio GPU test");

        bool ok = true;
        {
            ImGuiLayer ui(backend == RHIType::Vulkan ? ImGuiBackendType::Vulkan : ImGuiBackendType::Direct3D12);
            ui.Init(nullptr);
            auto& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.DisplaySize = ImVec2(1280.0f, 780.0f);
            io.DeltaTime = 1.0f / 60.0f;

            VFXStudioPanel panel;
            panel.InitRHI(&ui);
            panel.NewDocument("StudioGPUBurst");
            panel.AddEmitterStack("RedBurst");
            auto cfg = ParticleEmitterConfig::CreateNeutral();
            cfg.EmissionRate = 0.0f;
            cfg.InitialSpeed = {0.0f, 0.0f};
            cfg.StartSize = {2.0f, 2.0f};
            cfg.StartColor = {1.0f, 0.0f, 0.0f, 1.0f};
            cfg.Lifetime = {5.0f, 5.0f};
            panel.SetEmitterConfig(cfg);
            panel.TriggerBurst(2);
            panel.FramePreview();

            auto readTexture = [&](RHITexture& texture) {
                const uint32_t w = texture.GetWidth();
                const uint32_t h = texture.GetHeight();
                const uint32_t rowPitch = ((w * 4u) + 255u) & ~255u;
                const uint64_t slicePitch = static_cast<uint64_t>(rowPitch) * h;
                RHIBuffer buffer;
                RHIBufferDesc bdesc;
                bdesc.Size = slicePitch;
                bdesc.MemoryLocation = RHIMemoryLocation::HostReadback;
                RHICommandBuffer cmd;
                if (!buffer.Init(bdesc) || !cmd.Init() || !cmd.Begin()) return std::vector<uint8_t>{};
                cmd.TransitionTexture(texture.GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
                nri::TextureDataLayoutDesc data{};
                data.rowPitch = rowPitch;
                data.slicePitch = slicePitch;
                nri::TextureRegionDesc region{};
                region.width = w;
                region.height = h;
                region.depth = 1;
                cmd.ReadbackTextureToBuffer(*buffer.GetNative(), data, *texture.GetNative(), region);
                cmd.TransitionTexture(texture.GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
                if (!cmd.End() || !cmd.Submit()) return std::vector<uint8_t>{};
                RHIDevice::Get().WaitIdle();
                auto* mapped = static_cast<const uint8_t*>(buffer.Map());
                if (!mapped) return std::vector<uint8_t>{};
                std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4);
                for (uint32_t y = 0; y < h; ++y) {
                    std::memcpy(pixels.data() + static_cast<size_t>(y) * w * 4,
                                mapped + static_cast<size_t>(y) * rowPitch,
                                static_cast<size_t>(w) * 4);
                }
                buffer.Unmap();
                return pixels;
            };

            size_t redPixels = 0;
            const VFXStudioMode frameModes[] = {
                VFXStudioMode::Stack,
                VFXStudioMode::Stack,
                VFXStudioMode::Stack,
                VFXStudioMode::Diagnostics,
                VFXStudioMode::Graph
            };

            for (int f = 0; f < 5; ++f) {
                panel.SetMode(frameModes[f]);
                ui.Begin();
                panel.RenderWorkspaceView(ImVec2(0.0f, 0.0f), ImVec2(1280.0f, 780.0f), "GPUStudioTab");
                ImGui::Render();

                RHITexture canvas;
                RHICommandBuffer cmd;
                if (!canvas.Init(RHITextureDesc::RenderTarget2D(1280, 780)) || !cmd.Init() || !cmd.Begin()) {
                    ok = false;
                    break;
                }
                cmd.TransitionTexture(canvas.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);
                nri::AttachmentDesc attachment{};
                attachment.descriptor = canvas.GetRTV();
                attachment.loadOp = nri::LoadOp::CLEAR;
                attachment.storeOp = nri::StoreOp::STORE;
                nri::RenderingDesc rendering{};
                rendering.colors = &attachment;
                rendering.colorNum = 1;
                cmd.BeginRendering(rendering);
                ui.Render(&cmd);
                cmd.EndRendering();
                cmd.TransitionTexture(canvas.GetNative(), RHIResourceLayout::ColorAttachment, RHIResourceLayout::ShaderResource);
                if (!cmd.End() || !cmd.Submit()) {
                    ok = false;
                    break;
                }
                RHIDevice::Get().WaitIdle();

                if (f == 2) {
                    auto* vp = panel.GetRHIViewport();
                    if (!vp || !vp->IsValid() || !vp->GetColorTexture()) {
                        std::cerr << "  [CHECK FAILED] Invalid RHI viewport in VFXStudioPanel GPU test\n";
                        ok = false;
                        break;
                    }
                    const auto px = readTexture(*vp->GetColorTexture());
                    for (size_t i = 0; i + 3 < px.size(); i += 4) {
                        if (px[i] > 180 && px[i + 1] < 80 && px[i + 2] < 80) ++redPixels;
                    }
                }
                ui.End();
            }

            if (ok && redPixels < 100) {
                std::cerr << "  [CHECK FAILED] Expected > 100 red particle pixels in VFXStudioPanel GPU viewport, got "
                          << redPixels << "\n";
                ok = false;
            }

            panel.Shutdown();
            ui.Shutdown();
        }

        RHIDevice::Get().WaitIdle();
        RenderService::Get().Shutdown();
        RHIMeshRegistry::Get().Shutdown();
        RHIShaderCompiler::Get().Shutdown();
        RHIDevice::Get().Shutdown();
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    Axle::Tests::InitializeWorkspace();

    bool runGPU = false;
    Axle::RHI::RHIType gpuBackend = Axle::RHI::RHIType::Direct3D12;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--headless" || arg == "cpu") {
            runGPU = false;
        } else if (arg == "dx12") {
            runGPU = true;
            gpuBackend = Axle::RHI::RHIType::Direct3D12;
        } else if (arg == "vulkan") {
            runGPU = true;
            gpuBackend = Axle::RHI::RHIType::Vulkan;
        }
    }

    std::cout << "Running AxleVFXStudioTests (CPU/ImGui)...\n";
    if (!TestStudioModesAndWorkspaceRender()) return 1;
    std::cout << "  PASS: TestStudioModesAndWorkspaceRender\n";
    if (!TestDocumentLifecycleSaveRelocateDiscard()) return 1;
    std::cout << "  PASS: TestDocumentLifecycleSaveRelocateDiscard\n";
    if (!TestPreviewTelemetryParityWithScene()) return 1;
    std::cout << "  PASS: TestPreviewTelemetryParityWithScene\n";
    if (!TestMultiTabIsolationAndBackgroundTick()) return 1;
    std::cout << "  PASS: TestMultiTabIsolationAndBackgroundTick\n";
    if (!TestEntityInspectorAndAssetInspectorVFXCard()) return 1;
    std::cout << "  PASS: TestEntityInspectorAndAssetInspectorVFXCard\n";

    if (runGPU) {
        std::cout << "Running AxleVFXStudioTests (GPU "
                  << (gpuBackend == Axle::RHI::RHIType::Vulkan ? "Vulkan" : "D3D12") << ")...\n";
        if (!TestGPUStudioWorkspaceRender(gpuBackend)) return 1;
        std::cout << "  PASS: TestGPUStudioWorkspaceRender\n";
    }

    std::cout << "AxleVFXStudioTests ALL PASSED\n";
    return 0;
}
