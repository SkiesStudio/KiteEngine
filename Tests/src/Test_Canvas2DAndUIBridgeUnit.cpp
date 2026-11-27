#include <Axle/Log.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/PhysicsEngine.hpp>
#include <Axle/Scene.hpp>
#include <Axle/Entity.hpp>
#include <Axle/Components.hpp>
#include <Axle/ScriptComponents.hpp>
#include <Axle/UIComponents.hpp>
#include <Axle/ScriptableEntity.hpp>
#include <Axle/ScriptRegistry.hpp>
#include <Axle/UI/Canvas2D.hpp>
#include <Axle/UI/UIDataContext.hpp>
#include <Axle/UI/UIDocument.hpp>
#include <Axle/UI/UINode.hpp>
#include <Axle/UI/UIParser.hpp>
#include <Axle/UICanvasDesignerPanel.hpp>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#define CHECK(cond, msg) \
    do { \
        if (!(cond)) { \
            std::cerr << "[FAIL] " << msg << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            return false; \
        } \
    } while (0)

namespace {

    bool TestOwnerScopedUIDataContextActions() {
        Axle::UIDataContext ctx;
        Axle::UUID ownerA(101);
        Axle::UUID ownerB(202);
        int aCalls = 0;
        int bCalls = 0;
        int unownedCalls = 0;

        ctx.RegisterAction("Host.Action", [&]() { ++unownedCalls; });
        ctx.RegisterAction("A.SelfRemove", [&]() {
            ++aCalls;
            ctx.UnregisterActionsByOwner(ownerA);
        }, ownerA);
        ctx.RegisterAction("A.Other", [&]() { ++aCalls; }, ownerA);
        ctx.RegisterAction("B.Action", [&]() { ++bCalls; }, ownerB);

        // Unregistering UUID(0) must never erase host/unowned actions
        CHECK(ctx.UnregisterActionsByOwner(Axle::UUID(0)) == 0, "Zero UUID must not remove unowned actions");

        // Trigger re-entrant ownerA action
        CHECK(ctx.TriggerAction("A.SelfRemove"), "Owner A action must trigger");
        CHECK(aCalls == 1, "Owner A callback ran once");
        CHECK(!ctx.TriggerAction("A.SelfRemove"), "Owner A self-remove cleared A.SelfRemove");
        CHECK(!ctx.TriggerAction("A.Other"), "Owner A self-remove cleared A.Other");

        // Owner B and unowned host actions must remain intact
        CHECK(ctx.TriggerAction("B.Action") && bCalls == 1, "Owner B action unaffected");
        CHECK(ctx.TriggerAction("Host.Action") && unownedCalls == 1, "Unowned action unaffected");

        CHECK(ctx.UnregisterActionsByOwner(ownerB) == 1, "Unregistering owner B removes 1 action");
        CHECK(!ctx.TriggerAction("B.Action"), "Owner B action removed");
        CHECK(ctx.TriggerAction("Host.Action") && unownedCalls == 2, "Unowned action still intact");
        return true;
    }

    class BridgeTestScript final : public Axle::ScriptableEntity {
    public:
        int ActionHits = 0;
        void OnCreate() override {
            SetUI("Player.Score", 42);
            SetUI("Player.Name", std::string("Axle"));
            RegisterUIAction("UI.ScoreUp", [this]() {
                ++ActionHits;
                SetUI("Player.Score", 100);
            });
            RegisterUIAction("UI.Pause", [this]() { RequestPause(true); });
            RegisterUIAction("UI.Quit", [this]() { RequestQuit(); });
        }
    };

    bool TestScriptUIBridgeAndLifecycleCleanup() {
        auto scene = std::make_shared<Axle::Scene>();
        bool paused = false;
        bool quitRequested = false;

        scene->SetRuntimeControl(Axle::SceneRuntimeControl{
            [&](bool p) { paused = p; },
            [&]() { return paused; },
            [&]() { quitRequested = true; }
        });

        Axle::ScriptRegistry::Register<BridgeTestScript>("BridgeTestScript");
        auto entity1 = scene->CreateEntity("BridgeEntity1");
        entity1.AddComponent<Axle::ScriptStackComponent>("BridgeTestScript");
        auto entity2 = scene->CreateEntity("BridgeEntity2");
        entity2.AddComponent<Axle::ScriptStackComponent>("BridgeTestScript");

        scene->OnRuntimeStart();

        const auto* scoreVal = scene->GetUIDataContext().Get("Player.Score");
        CHECK(scoreVal != nullptr && std::get<int32_t>(*scoreVal) == 42, "Script SetUI published int");
        const auto* nameVal = scene->GetUIDataContext().Get("Player.Name");
        CHECK(nameVal != nullptr && std::get<std::string>(*nameVal) == "Axle", "Script SetUI published string");

        // Trigger actions and runtime control
        CHECK(scene->GetUIDataContext().TriggerAction("UI.ScoreUp"), "UI.ScoreUp triggered");
        scoreVal = scene->GetUIDataContext().Get("Player.Score");
        CHECK(scoreVal != nullptr && std::get<int32_t>(*scoreVal) == 100, "UI action updated score");
        CHECK(scene->GetUIDataContext().TriggerAction("UI.Pause") && paused && scene->IsPaused(), "RequestPause routed via SceneRuntimeControl");
        CHECK(scene->GetUIDataContext().TriggerAction("UI.Quit") && quitRequested, "RequestQuit routed via SceneRuntimeControl");

        // Verify DestroyEntity removes entity2's owned actions (register distinct action on entity2)
        auto* inst1 = entity1.GetComponent<Axle::ScriptStackComponent>().GetScript<BridgeTestScript>();
        auto* inst2 = entity2.GetComponent<Axle::ScriptStackComponent>().GetScript<BridgeTestScript>();
        CHECK(inst1 != nullptr && inst2 != nullptr, "Both script instances created");
        bool ent2Hit = false;
        inst2->RegisterUIAction("UI.Entity2Only", [&]() { ent2Hit = true; });
        scene->DestroyEntity(entity2);
        CHECK(!scene->GetUIDataContext().TriggerAction("UI.Entity2Only") && !ent2Hit, "DestroyEntity auto-unregisters entity UI actions");

        // Verify OnPreScriptReload cleans up entity1 actions
        scene->OnPreScriptReload();
        CHECK(!scene->GetUIDataContext().TriggerAction("UI.ScoreUp"), "OnPreScriptReload auto-unregisters remaining entity UI actions");

        // Re-bind and verify OnRuntimeStop cleans up actions
        scene->OnPostScriptReload(true);
        CHECK(scene->GetUIDataContext().TriggerAction("UI.ScoreUp"), "Reloaded script re-registered UI.ScoreUp");
        scene->OnRuntimeStop();
        CHECK(!scene->GetUIDataContext().TriggerAction("UI.ScoreUp"), "OnRuntimeStop auto-unregisters UI actions");

        scene->Clear();
        CHECK(!scene->IsPaused(), "Scene::Clear clears SceneRuntimeControl");
        Axle::ScriptRegistry::UnregisterMetadata("BridgeTestScript");
        return true;
    }

    bool TestUIDocumentProcessInputAncestorVisibility() {
        Axle::UIDocument doc;
        auto* canvas = doc.CreateNode<Axle::UICanvasNode>(nullptr);
        canvas->ReferenceResolution = { 1280.0f, 720.0f };

        auto* parentPanel = doc.CreateNode<Axle::UIRectangleNode>(canvas);
        parentPanel->Transform.AnchoredPosition = { 100.0f, 100.0f };
        parentPanel->Transform.SizeDelta = { 300.0f, 200.0f };
        parentPanel->Visible = false;

        auto* childBtn = doc.CreateNode<Axle::UIButtonNode>(parentPanel);
        childBtn->ID = "ChildBtn";
        childBtn->Transform.AnchoredPosition = { 120.0f, 120.0f };
        childBtn->Transform.SizeDelta = { 160.0f, 48.0f };
        childBtn->Visible = true;
        childBtn->OnClickAction = "Btn.Click";

        doc.UpdateLayout({ 1280.0f, 720.0f });

        // Compute visible button center first while temporarily visible, then test hidden ancestor
        parentPanel->Visible = true;
        doc.UpdateLayout({ 1280.0f, 720.0f }, true);
        const glm::vec2 btnCenter(childBtn->ComputedRect.X + childBtn->ComputedRect.Width * 0.5f,
                                  childBtn->ComputedRect.Y + childBtn->ComputedRect.Height * 0.5f);
        parentPanel->Visible = false;
        doc.UpdateLayout({ 1280.0f, 720.0f }, true);

        int clicks = 0;
        Axle::UIDataContext ctx;
        ctx.RegisterAction("Btn.Click", [&]() { ++clicks; });

        // Hidden ancestor must prevent hover, press, click, and focus navigation
        CHECK(!doc.ProcessInput(btnCenter, true, true, ctx), "Hidden parent must block child button hit-testing");
        CHECK(clicks == 0 && !childBtn->IsHovered && !childBtn->IsPressed, "Hidden parent must not fire action or hover");
        CHECK(!doc.NavigateFocus("Down"), "Hidden parent must exclude child button from focus navigation");

        // Making ancestor visible restores interactive input
        parentPanel->Visible = true;
        doc.UpdateLayout({ 1280.0f, 720.0f }, true);
        CHECK(doc.ProcessInput(btnCenter, true, true, ctx), "Visible parent allows child button hit-testing");
        CHECK(clicks == 1 && childBtn->IsHovered && childBtn->IsPressed, "Visible parent triggers action and sets hover/press");
        return true;
    }

    bool TestGenericRadialGaugeAndParserRoundTrip() {
        Axle::UIRadialGaugeNode defaults;
        CHECK(!defaults.ShowTicks, "RadialGauge ShowTicks must default OFF");
        CHECK(std::abs(defaults.ThresholdValue - 1.0f) < 1e-5f, "RadialGauge ThresholdValue must default to 1.0f");

        const std::string src = R"(
Canvas {
    referenceResolution: [1920, 1080]
    RadialGauge {
        id: "generic_gauge"
        anchorMin: [0, 0]
        anchorMax: [0, 0]
        pivot: [0, 0]
        anchoredPosition: [100, 100]
        sizeDelta: [180, 180]
        value: 0.85
        showTicks: true
        tickCount: 12
        thresholdValue: 0.8
        thresholdColor: "#FF3344FF"
    }
}
)";
        Axle::UIDocument doc;
        std::string err;
        CHECK(Axle::UIParser::ParseSource(src, doc, &err), "Parse generic RadialGauge");
        auto* gauge = dynamic_cast<Axle::UIRadialGaugeNode*>(doc.FindNodeByID("generic_gauge"));
        CHECK(gauge != nullptr, "Find parsed RadialGauge");
        CHECK(gauge->ShowTicks && gauge->TickCount == 12, "Parsed opt-in ShowTicks and TickCount");
        CHECK(std::abs(gauge->ThresholdValue - 0.8f) < 1e-4f, "Parsed ThresholdValue");

        const std::string serialized = doc.Serialize();
        CHECK(serialized.find("showTicks: true") != std::string::npos, "Serialized showTicks");
        CHECK(serialized.find("tickCount: 12") != std::string::npos, "Serialized tickCount");
        CHECK(serialized.find("thresholdValue: 0.8") != std::string::npos, "Serialized thresholdValue");

        doc.UpdateLayout({ 1920.0f, 1080.0f });

        // With ShowTicks = true (12 divisions -> 13 tick quads + 1 arc quad = 14 quads)
        Axle::Canvas2D canvas;
        canvas.Init();
        canvas.BeginCanvas({ 1920.0f, 1080.0f });
        doc.Render(canvas);
        canvas.EndCanvas();
        CHECK(canvas.GetStats().QuadCount == 14, "ShowTicks=true emits arc + tick quads");

        // With ShowTicks = false -> strictly 1 arc quad
        gauge->ShowTicks = false;
        canvas.BeginCanvas({ 1920.0f, 1080.0f });
        doc.Render(canvas);
        canvas.EndCanvas();
        CHECK(canvas.GetStats().QuadCount == 1, "ShowTicks=false emits only 1 arc quad");
        return true;
    }

    bool TestCanvasDesignerAutoDetectedBindings() {
        Axle::UICanvasDesignerPanel panel;
        CHECK(panel.GetDetectedBindingKeys().empty(), "Empty designer starts with zero mock keys");
        CHECK(!panel.GetPreviewDataContext().Has("Vehicle.SpeedKmh"), "Legacy Vehicle mocks must not exist");
        CHECK(!panel.GetPreviewDataContext().Has("Engine.FPS"), "Unreferenced Engine.FPS must not be injected");

        const std::string docSrc = R"(
Canvas {
    referenceResolution: [1920, 1080]
    Text {
        id: "score_lbl"
        text: "Score: {Player.Score}"
    }
    ProgressBar {
        id: "hp_bar"
        value: "{Player.Health}"
    }
    Rectangle {
        id: "status_dot"
        color: "{Status.Alert ? #FF0000FF : #00FF00FF}"
    }
}
)";
        CHECK(panel.SetSourceForTesting(docSrc), "SetSourceForTesting compiled document");
        const auto& keys = panel.GetDetectedBindingKeys();
        CHECK(keys.size() == 3, "Detected all 3 unique binding keys");
        CHECK(keys[0] == "Player.Score" && keys[1] == "Player.Health" && keys[2] == "Status.Alert",
              "Auto-detected keys match document order");
        CHECK(panel.GetPreviewDataContext().Has("Player.Score") &&
              panel.GetPreviewDataContext().Has("Player.Health") &&
              panel.GetPreviewDataContext().Has("Status.Alert"),
              "Preview UIDataContext populated dynamically for detected keys");
        CHECK(!panel.GetPreviewDataContext().Has("Vehicle.SpeedKmh"), "Zero Vehicle mocks injected");
        return true;
    }

} // namespace

int main() {
    Axle::Log::Init();
    Axle::JobSystem::Init(2);
    Axle::PhysicsEngine::Init();

    bool ok = true;
    ok = ok && TestOwnerScopedUIDataContextActions();
    ok = ok && TestScriptUIBridgeAndLifecycleCleanup();
    ok = ok && TestUIDocumentProcessInputAncestorVisibility();
    ok = ok && TestGenericRadialGaugeAndParserRoundTrip();
    ok = ok && TestCanvasDesignerAutoDetectedBindings();

    Axle::PhysicsEngine::Shutdown();
    Axle::JobSystem::Shutdown();

    std::cout << "AxleCanvas2DAndUIBridgeTests: " << (ok ? "PASS" : "FAIL") << "\n";
    return ok ? 0 : 1;
}
