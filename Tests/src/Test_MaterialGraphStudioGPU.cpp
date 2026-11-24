#include "TestWorkspace.hpp"
#include "MaterialGraphTestDraw.hpp"
#include <Axle/MaterialGraphStudioPanel.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIDiagnostics.hpp>
#include <Axle/RHI/RHIMaterial.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <Axle/RHI/RHISlangCompiler.hpp>
#include <imgui.h>
#include <chrono>
#include <filesystem>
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

}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: AxleMaterialGraphStudioGPUTests <dx12|vulkan> [mat-c1]\n";
        return 2;
    }
    Axle::Tests::InitializeWorkspace();
    const std::string backendArg = argv[1];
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

    bool ok = false;
    try {
        ok = RunMatC1Native(backend, workspace);
    } catch (const std::exception& ex) {
        std::cerr << "FAIL exception: " << ex.what() << "\n";
        ok = false;
    }

    RHIShaderCompiler::Get().Shutdown();
    std::error_code ec;
    std::filesystem::remove_all(workspace, ec);
    std::cout << (ok ? "PASS " : "FAIL ") << "MAT-C1 GPU Studio async/native (" << backendArg << ")\n";
    return ok ? 0 : 1;
}
