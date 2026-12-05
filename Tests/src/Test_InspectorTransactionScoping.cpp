#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneHierarchyPanel.hpp>
#include <Kite/SceneTransactionHistory.hpp>

#include <imgui.h>

#include <cstdint>
#include <iostream>
#include <string>

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << "\n";
        return false;
    }
    return true;
}

} // namespace

int main() {
    Kite::RegisterCoreEngineSubsystems();
    auto& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll: " << dagErr << "\n";
        return 1;
    }

    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280.0f, 720.0f);
    io.DeltaTime = 1.0f / 60.0f;
    unsigned char* pixels = nullptr;
    int fontW = 0;
    int fontH = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &fontW, &fontH);
    io.Fonts->SetTexID(static_cast<ImTextureID>(1));

    bool ok = true;
    {
        Kite::Scene scene;
        Kite::Entity entity = scene.CreateEntity("TerrainTestEntity");
        Kite::SceneTransactionHistory history;

        Kite::SceneHierarchyPanel panel(&scene, nullptr);
        panel.SetSelectedEntity(entity);
        panel.SetSceneTransactionCallbacks(
            [&](const std::string& label, const std::string& coalesceKey, Kite::Entity targetEntity) {
                if (targetEntity) {
                    history.BeginEntityTransaction(scene, targetEntity, label, coalesceKey);
                } else {
                    history.BeginTransaction(scene, label, coalesceKey);
                }
            },
            [&](bool allowCoalesce) {
                history.CommitTransaction(scene, nullptr, nullptr, allowCoalesce);
            },
            [&]() {
                history.CancelTransaction();
            });

        bool hierarchyOpen = false;
        bool propsOpen = true;

        auto renderFrame = [&](ImVec2 mousePos, bool leftDown, bool renderInspector = true) {
            io.MousePos = mousePos;
            io.MouseDown[0] = leftDown;
            ImGui::NewFrame();

            ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(800.0f, 720.0f), ImGuiCond_Always);
            if (ImGui::Begin("Scene", nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize)) {
                ImGui::Dummy(ImVec2(760.0f, 680.0f));
            }
            ImGui::End();

            if (renderInspector) {
                ImGui::SetNextWindowPos(ImVec2(820.0f, 0.0f), ImGuiCond_Always);
                ImGui::SetNextWindowSize(ImVec2(440.0f, 720.0f), ImGuiCond_Always);
                panel.OnImGuiRender(&hierarchyOpen, &propsOpen);
            }

            ImGui::Render();
        };

        // 1. Warm-up frame so Scene and Inspector window bounds/focus are initialized
        renderFrame(ImVec2(200.0f, 200.0f), false);
        ok &= Check(!history.IsTransactionOpen(), "Warm-up frame must not leave an Inspector transaction open");

        // 2. Click, drag, and release LMB inside Scene viewport (simulating Terrain Raise sculpt stroke)
        renderFrame(ImVec2(200.0f, 200.0f), true);
        ok &= Check(!history.IsTransactionOpen(), "LMB press in Scene viewport must not open an Inspector transaction");

        renderFrame(ImVec2(220.0f, 210.0f), true);
        ok &= Check(!history.IsTransactionOpen(), "LMB drag in Scene viewport must not open an Inspector transaction");

        renderFrame(ImVec2(220.0f, 210.0f), false);
        ok &= Check(!history.IsTransactionOpen(), "LMB release in Scene viewport must not open an Inspector transaction");

        // On release frame, plugin viewport tool calls PushCustomCommand during Scene rendering before Inspector runs.
        io.MousePos = ImVec2(220.0f, 210.0f);
        io.MouseDown[0] = false;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(800.0f, 720.0f), ImGuiCond_Always);
        if (ImGui::Begin("Scene", nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize)) {
            ok &= Check(history.PushCustomCommand("Terrain Sculpt Stroke",
                                                  []() { return true; },
                                                  []() { return true; },
                                                  256u),
                        "PushCustomCommand must succeed on Scene viewport LMB release");
        }
        ImGui::End();
        ImGui::SetNextWindowPos(ImVec2(820.0f, 0.0f), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(440.0f, 720.0f), ImGuiCond_Always);
        panel.OnImGuiRender(&hierarchyOpen, &propsOpen);
        ImGui::Render();

        // 3. Click LMB on a non-text widget inside Inspector (e.g. header checkbox/Transform region) -> opens on press, commits on release
        renderFrame(ImVec2(860.0f, 70.0f), true);
        ok &= Check(history.IsTransactionOpen(), "LMB press inside Inspector must open an Inspector transaction");

        renderFrame(ImVec2(860.0f, 70.0f), false);
        ok &= Check(!history.IsTransactionOpen(), "LMB release inside Inspector must commit and close transaction");

        // 4. Activate an InputText inside Inspector (stays active across release), then click in Scene viewport -> must commit/close
        renderFrame(ImVec2(900.0f, 120.0f), true);
        ok &= Check(history.IsTransactionOpen(), "LMB press on Inspector InputText must open transaction");
        renderFrame(ImVec2(900.0f, 120.0f), false);
        ok &= Check(history.IsTransactionOpen(), "Inspector InputText stays open across mouse release while editing text");

        renderFrame(ImVec2(200.0f, 200.0f), true);
        ok &= Check(!history.IsTransactionOpen(),
                    "Clicking Scene viewport while Inspector InputText was active must close Inspector transaction");
        renderFrame(ImVec2(200.0f, 200.0f), false);
        ok &= Check(!history.IsTransactionOpen(), "Releasing in Scene viewport keeps Inspector transaction closed");

        // 5. Open transaction in Inspector, then close Inspector window -> must commit/close transaction
        renderFrame(ImVec2(900.0f, 120.0f), true);
        ok &= Check(history.IsTransactionOpen(), "LMB press inside Inspector must open transaction before hide");

        propsOpen = false;
        renderFrame(ImVec2(900.0f, 120.0f), false);
        ok &= Check(!history.IsTransactionOpen(), "Closing Inspector panel must close any open Inspector transaction");
    }

    ImGui::DestroyContext();
    subsystems.ShutdownAll();
    if (!ok) return 1;
    std::cout << "KiteInspectorTransactionScopingTests PASSED\n";
    return 0;
}
