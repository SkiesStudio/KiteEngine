#include "Test_AssetInspectorLifetimeGPU.hpp"
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHITexture.hpp>
#include <Axle/RHI/RHIBuffer.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/Scene.hpp>
#include <Axle/ImGuiLayer.hpp>
#include <Axle/AssetThumbnailManager.hpp>
#include <Axle/SceneHierarchyPanel.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <cstring>
#include <iostream>
#include <memory>
#include <vector>

namespace Axle {

    bool VerifyAssetInspectorTextureLifetimeD3D12(const std::string& redTexturePath,
                                                  const std::string& greenTexturePath,
                                                  ImGuiLayer* existingUi) {
        using namespace Axle::RHI;

        auto& device = RHIDevice::Get();
        if (!device.IsInitialized() || device.GetBackend() != RHIType::Direct3D12) {
            std::cout << "  [AssetInspector GPU] FAIL: Active D3D12 RHIDevice required.\n";
            return false;
        }

        auto check = [](bool ok, const char* message) {
            std::cout << "  [AssetInspector GPU] " << (ok ? "PASS: " : "FAIL: ") << message << std::endl;
            return ok;
        };

        std::unique_ptr<ImGuiLayer> ownedUi;
        ImGuiLayer* uiPtr = existingUi;
        if (!uiPtr) {
            ownedUi = std::make_unique<ImGuiLayer>(ImGuiBackendType::Direct3D12);
            ownedUi->Init(nullptr);
            uiPtr = ownedUi.get();
        }
        ImGuiLayer& ui = *uiPtr;

        AssetThumbnailManager thumbnails;
        thumbnails.SetImGuiLayer(&ui);
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().DisplaySize = ImVec2(128, 128);
        ImGui::GetIO().DeltaTime = 1.0f / 60.0f;

        ui.Begin();
        auto oldHandle = thumbnails.GetOrCreateThumbnail(redTexturePath);
        if (!check(oldHandle != 0, "Real D3D12 ImGui thumbnail registration")) return false;
        ImGui::GetForegroundDrawList()->AddImage((ImTextureID)oldHandle, ImVec2(0, 0), ImVec2(128, 128));
        // Right-click Create calls RefreshThumbnails after the images above are queued.
        thumbnails.Clear();
        auto replacement = thumbnails.GetOrCreateThumbnail(greenTexturePath);
        if (!check(replacement != 0 && replacement != oldHandle,
                   "Create refresh cannot recycle a thumbnail descriptor still in the current draw list"))
            return false;

        auto drawQueuedThumbnail = [&](uint32_t expectedChannel) {
            ImGui::Render();
            const auto size = ImGui::GetDrawData()->DisplaySize;
            const uint32_t width = static_cast<uint32_t>(size.x), height = static_cast<uint32_t>(size.y);
            const uint32_t rawRowPitch = width * 4u;
            const uint32_t rowPitch = (rawRowPitch + 255u) & ~255u;
            const uint64_t slicePitch = static_cast<uint64_t>(rowPitch) * height;
            RHITexture guiColor;
            RHIBuffer guiReadback;
            RHICommandBuffer guiCommand;
            RHIBufferDesc rbDesc;
            rbDesc.Size = slicePitch;
            rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
            if (!guiColor.Init(RHITextureDesc::RenderTarget2D(width, height)) ||
                !guiReadback.Init(rbDesc) || !guiCommand.Init() || !guiCommand.Begin())
                return false;
            guiCommand.TransitionTexture(guiColor.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);
            nri::AttachmentDesc attachment{};
            attachment.descriptor = guiColor.GetRTV();
            attachment.loadOp = nri::LoadOp::CLEAR;
            attachment.storeOp = nri::StoreOp::STORE;
            nri::RenderingDesc rendering{};
            rendering.colors = &attachment;
            rendering.colorNum = 1;
            guiCommand.BeginRendering(rendering);
            ui.Render(&guiCommand);
            guiCommand.EndRendering();
            guiCommand.TransitionTexture(guiColor.GetNative(), RHIResourceLayout::ColorAttachment, RHIResourceLayout::CopySource);
            nri::TextureDataLayoutDesc data{};
            data.rowPitch = rowPitch;
            data.slicePitch = rbDesc.Size;
            nri::TextureRegionDesc region{};
            region.width = width;
            region.height = height;
            region.depth = 1;
            guiCommand.ReadbackTextureToBuffer(*guiReadback.GetNative(), data, *guiColor.GetNative(), region);
            if (!guiCommand.End() || !guiCommand.Submit()) return false;
            device.WaitIdle();
            auto* pixel = static_cast<const uint8_t*>(guiReadback.Map());
            if (!pixel) return false;
            const auto center = (height / 2) * rowPitch + (width / 2) * 4;
            bool visible = pixel[center + expectedChannel] > 200 && pixel[center + (1 - expectedChannel)] < 20;
            guiReadback.Unmap();
            ui.End(); // The normal UI submission boundary finally retires old resources.
            return visible;
        };

        if (!check(drawQueuedThumbnail(0), "Cleared thumbnail still renders original red pixels through ImGui on D3D12"))
            return false;
        ui.Begin();
        ImGui::GetForegroundDrawList()->AddImage((ImTextureID)replacement, ImVec2(0, 0), ImVec2(128, 128));
        thumbnails.InvalidateThumbnail(greenTexturePath);
        auto nextHandle = thumbnails.GetOrCreateThumbnail(redTexturePath);
        if (!check(nextHandle != 0 && nextHandle != replacement && drawQueuedThumbnail(1),
                   "Single-thumbnail invalidation preserves queued green pixels until UI submission"))
            return false;

        // Selecting another texture can happen after Inspector has queued the old image.
        // Exercise the real Inspector; probe for descriptor reuse BEFORE submitting the GPU work.
        // A broken lifetime therefore fails deterministically without sampling a freed resource.
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().DisplaySize = ImVec2(1280, 780);
        {
            auto scene = std::make_shared<Scene>();
            auto inspector = std::make_unique<SceneHierarchyPanel>(scene.get());
            inspector->SetImGuiLayer(&ui);
            const auto drawInspector = [&] {
                bool hierarchyOpen = false, propertiesOpen = true;
                ImGui::SetNextWindowPos(ImVec2(0, 0));
                ImGui::SetNextWindowSize(ImVec2(500, 700));
                inspector->OnImGuiRender(&hierarchyOpen, &propertiesOpen);
            };
            for (int action = 0; action < 4; ++action) {
                const auto& path = (action % 2 == 0) ? redTexturePath : greenTexturePath;
                inspector->SetContext(scene.get());
                inspector->SetSelectedAsset(path);
                ui.Begin(); drawInspector(); ui.End(); // Warm up the new child layout.
                ui.Begin(); drawInspector();
                ImTextureID image = 0;
                const auto font = ImGui::GetIO().Fonts->TexRef.GetTexID();
                for (auto* window : ImGui::GetCurrentContext()->Windows) {
                    if (!window->Active || !std::strstr(window->Name, "TexturePreviewViewport")) continue;
                    for (const auto& command : window->DrawList->CmdBuffer)
                        if (command.ElemCount && command.GetTexID() && command.GetTexID() != font)
                            image = command.GetTexID();
                }
                if (!check(image != 0, "Real Inspector queues the selected texture image")) return false;
                ImGui::GetForegroundDrawList()->AddImage(image, ImVec2(0, 0), ImGui::GetIO().DisplaySize);
                if (action == 0) inspector->SetSelectedAsset(greenTexturePath);
                else if (action == 1) inspector->ClearSelectedAsset();
                else if (action == 2) inspector->SetContext(nullptr);
                else inspector.reset();
                RHITexture probe;
                if (!probe.Init(RHITextureDesc::RenderTarget2D(1, 1))) return false;
                const auto probeHandle = ui.RegisterTextureDescriptor(probe.GetNativeSRVHandle());
                if (!check(probeHandle != 0 && probeHandle != image,
                           "Selection, clear, context detach and destruction retain queued Inspector descriptors")) {
                    if (probeHandle) ui.UnregisterTextureDescriptor(probeHandle);
                    ImGui::EndFrame();
                    return false;
                }
                if (!check(drawQueuedThumbnail(action % 2),
                           "Retired Inspector texture still renders its original GPU pixels"))
                    return false;
                ui.UnregisterTextureDescriptor(probeHandle);
            }
        }

        RHITexture descriptorFixture;
        if (!descriptorFixture.Init(RHITextureDesc::RenderTarget2D(1, 1))) return false;
        std::vector<uint64_t> registrations;
        bool full = false;
        for (int i = 0; i < 1025; ++i) {
            auto handle = ui.RegisterTextureDescriptor(descriptorFixture.GetNativeSRVHandle());
            if (!handle) { full = true; break; }
            registrations.push_back(handle);
        }
        if (!check(full && ui.GetAllocatedDescriptorCount() == 1024,
                   "ImGui descriptor exhaustion returns no handle instead of writing outside its heap"))
            return false;
        for (auto handle : registrations) ui.UnregisterTextureDescriptor(handle);

        return true;
    }

} // namespace Axle
