#include <Kite/AssetManager.hpp>
#include <Kite/Components.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneUISystem.hpp>
#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/UI/UIInstance.hpp>
#include <Kite/UI/UIParser.hpp>

#include <cmath>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#define CHECK(cond, msg)                                                                   \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::cerr << "[FAIL] " << msg << " (" << __FILE__ << ":" << __LINE__ << ")\n"; \
            return false;                                                                  \
        }                                                                                  \
    } while (0)

namespace {

    class TelemetryUIScript final : public Kite::ScriptableEntity {
    public:
        int HP = 85;
        std::string Callsign = "Valkyrie";

        static void RegisterFields(Kite::ScriptFieldRegistry& reg) {
            reg.AddField("Player.HP", &TelemetryUIScript::HP);
            reg.AddField("Player.Callsign", &TelemetryUIScript::Callsign);
        }

        void OnCreate() override {
            auto& fields = GetEntity().GetComponent<Kite::ScriptStackComponent>().Slots.front();
            (void)fields;
        }
    };

    bool TestInterpolatedDefaultsLayoutInvalidationAndTernary() {
        using namespace Kite;

        const char* src = R"KITE(
            Canvas {
                id: "hud"
                referenceResolution: [1920, 1080]

                Text {
                    id: "hp_text"
                    text: "HP: {Player.HP ?? 100}/{Player.MaxHP ?? 100} ({Player.Name ?? Guest})"
                    autoSize: true
                }

                ProgressBar {
                    id: "xp_bar"
                    value: "{Player.XP ?? 0.25}"
                }

                Panel {
                    id: "banner"
                    visible: "{HUD.ShowBanner ? true : false}"
                    sizeDelta: [200, 80]
                }

                Image {
                    id: "state_badge"
                    tintColor: "{Player.Downed ? #FF0000FF : #00FF00FF}"
                }
            }
        )KITE";

        UIDocumentDef def;
        UIValidationDiagnostic diag;
        CHECK(UIParser::ParseDefinition(src, def, &diag), "Parse binding fixture: " + diag.Format());
        UIInstance inst(std::make_shared<const UIDocumentDef>(def));
        inst.UpdateLayout({ 1920.0f, 1080.0f }, true);

        // 1. Missing keys resolve explicit defaults cleanly
        UIDataContext emptyCtx;
        inst.EvaluateBindings(emptyCtx);
        const auto* hpTxt = inst.FindNodeByID("hp_text");
        const auto* xpBar = inst.FindNodeByID("xp_bar");
        const auto* banner = inst.FindNodeByID("banner");
        const auto* badge = inst.FindNodeByID("state_badge");
        CHECK(hpTxt && hpTxt->Text == "HP: 100/100 (Guest)",
              "Multi-placeholder interpolated fallback resolves cleanly: got '" + (hpTxt ? hpTxt->Text : "") + "'");
        CHECK(xpBar && std::abs(xpBar->ProgressValue - 0.25f) < 1e-4f, "Typed float fallback resolved");
        CHECK(banner && !banner->Visible, "Ternary defaults to false branch when condition missing");
        CHECK(badge && std::abs(badge->TintColor.g - 1.0f) < 1e-3f && badge->TintColor.r < 0.05f,
              "Ternary color fallback resolves green false branch");
        inst.UpdateLayout({ 1920.0f, 1080.0f });
        CHECK(!inst.IsLayoutDirty(), "Layout clean after initial UpdateLayout");

        // 2. Partial key override triggers auto-size text + visibility layout invalidation
        UIDataContext liveCtx;
        liveCtx.SetInt("Player.HP", 42);
        liveCtx.SetBool("HUD.ShowBanner", true);
        liveCtx.SetBool("Player.Downed", true);
        liveCtx.SetFloat("Player.XP", 0.8f);
        inst.EvaluateBindings(liveCtx);

        CHECK(hpTxt->Text == "HP: 42/100 (Guest)", "Partial multi-key interpolation retains fallback on missing MaxHP/Name");
        CHECK(banner->Visible, "Ternary switches banner visibility true");
        CHECK(badge->TintColor.r > 0.95f && badge->TintColor.g < 0.05f, "Ternary switches badge tint to red");
        CHECK(std::abs(xpBar->ProgressValue - 0.8f) < 1e-4f, "ProgressBar updated from float binding");
        CHECK(inst.IsLayoutDirty(), "Changing AutoSize Text or Visible marks layout dirty");

        return true;
    }

    bool TestPointerCaptureRaycastBlockingScrollAndKeyboardFocus() {
        using namespace Kite;

        const char* src = R"(
            Canvas {
                id: "root"
                referenceResolution: [1280, 720]

                Button {
                    id: "under_btn"
                    anchorMin: [0, 0]
                    anchorMax: [0, 0]
                    pivot: [0, 0]
                    anchoredPosition: [50, 50]
                    sizeDelta: [200, 60]
                    zIndex: 1
                    onClick: "Under.Action"
                    navDown: "btn_2"
                }

                Panel {
                    id: "blocker_panel"
                    anchorMin: [0, 0]
                    anchorMax: [0, 0]
                    pivot: [0, 0]
                    anchoredPosition: [50, 50]
                    sizeDelta: [100, 60]
                    zIndex: 5
                    raycastTarget: true
                    visible: "{UI.ShowBlocker ? true : false}"
                }

                Text {
                    id: "passthrough_lbl"
                    anchorMin: [0, 0]
                    anchorMax: [0, 0]
                    pivot: [0, 0]
                    anchoredPosition: [160, 50]
                    sizeDelta: [80, 60]
                    text: "Label"
                    zIndex: 6
                    raycastTarget: false
                }

                Button {
                    id: "btn_2"
                    anchorMin: [0, 0]
                    anchorMax: [0, 0]
                    pivot: [0, 0]
                    anchoredPosition: [50, 150]
                    sizeDelta: [200, 60]
                    zIndex: 2
                    onClick: "Second.Action"
                    navUp: "under_btn"
                    navDown: "btn_disabled"
                }

                Button {
                    id: "btn_disabled"
                    anchorMin: [0, 0]
                    anchorMax: [0, 0]
                    pivot: [0, 0]
                    anchoredPosition: [50, 240]
                    sizeDelta: [200, 60]
                    enabled: false
                    onClick: "Disabled.Action"
                }

                ScrollView {
                    id: "feed"
                    anchorMin: [0, 0]
                    anchorMax: [0, 0]
                    pivot: [0, 0]
                    anchoredPosition: [400, 50]
                    sizeDelta: [260, 150]
                    clipChildren: true
                    scrollSensitivity: 30
                    zIndex: 3

                    Panel {
                        id: "feed_tall_item"
                        anchorMin: [0, 0]
                        anchorMax: [0, 0]
                        pivot: [0, 0]
                        anchoredPosition: [0, 0]
                        sizeDelta: [240, 400]
                        raycastTarget: true
                    }
                }
            }
        )";

        UIDocumentDef def;
        UIValidationDiagnostic diag;
        CHECK(UIParser::ParseDefinition(src, def, &diag), "Parse input test fixture: " + diag.Format());
        UIInstance inst(std::make_shared<const UIDocumentDef>(def));
        inst.UpdateLayout({ 1280.0f, 720.0f }, true);

        UIDataContext ctx;
        ctx.SetBool("UI.ShowBlocker", true);
        inst.EvaluateBindings(ctx);
        inst.UpdateLayout({ 1280.0f, 720.0f });

        // 1. RaycastTarget panel blocks click onto under_btn at x=80; non-raycast Label at x=190 passes through
        std::vector<QueuedUIAction> actions;
        CHECK(inst.ProcessPointer({ { 80.0f, 75.0f }, true, true, false, 0.0f }, &actions),
              "RaycastTarget blocker absorbs pointer press");
        CHECK(inst.ProcessPointer({ { 80.0f, 75.0f }, false, false, true, 0.0f }, &actions),
              "Release over blocker still consumed by blocker");
        CHECK(actions.empty(), "Under button must NOT fire behind RaycastTarget panel");
        CHECK(!inst.FindNodeByID("under_btn")->IsPressed, "Blocked button not pressed");

        // Click at x=190 (under non-raycast Label) hits under_btn:
        // Verify press-capture + release-outside cancels vs press + drag-off + drag-back + release-inside fires!
        CHECK(inst.ProcessPointer({ { 190.0f, 75.0f }, true, true, false, 0.0f }, &actions), "Press inside unblocked portion captures under_btn");
        CHECK(inst.GetCapturedNodeUID() == inst.FindNodeByID("under_btn")->UID, "Captured UID tracked");
        CHECK(inst.FindNodeByID("under_btn")->IsPressed, "Pressed state active while cursor inside");
        CHECK(actions.empty(), "Press alone does NOT fire onClick");

        // Drag outside while held -> IsPressed false visually, still captured
        CHECK(inst.ProcessPointer({ { 900.0f, 500.0f }, true, false, false, 0.0f }, &actions), "Hold outside still consumed by capture");
        CHECK(!inst.FindNodeByID("under_btn")->IsPressed && inst.GetCapturedNodeUID() != kInvalidNodeUID,
              "Dragging outside unpresses visuals while retaining capture");

        // Drag back inside -> release -> triggers click cleanly
        inst.ProcessPointer({ { 190.0f, 75.0f }, true, false, false, 0.0f }, &actions);
        CHECK(inst.FindNodeByID("under_btn")->IsPressed, "Dragging back inside restores pressed visual");
        inst.ProcessPointer({ { 190.0f, 75.0f }, false, false, true, 0.0f }, &actions);
        CHECK(actions.size() == 1 && actions[0].ActionName == "Under.Action",
              "Release-inside after re-entry emits single Under.Action");
        CHECK(inst.GetCapturedNodeUID() == kInvalidNodeUID && !inst.FindNodeByID("under_btn")->IsPressed,
              "Capture cleared after release");
        actions.clear();

        // Press inside then release outside cancels
        inst.ProcessPointer({ { 190.0f, 75.0f }, true, true, false, 0.0f }, &actions);
        inst.ProcessPointer({ { 900.0f, 500.0f }, false, false, true, 0.0f }, &actions);
        CHECK(actions.empty() && inst.GetCapturedNodeUID() == kInvalidNodeUID,
              "Release outside cancels click cleanly");

        // Disabled button cannot be pressed or hovered
        CHECK(!inst.ProcessPointer({ { 100.0f, 260.0f }, true, true, false, 0.0f }, &actions) ||
              (!inst.FindNodeByID("btn_disabled")->IsHovered && !inst.FindNodeByID("btn_disabled")->IsPressed),
              "Disabled button ignores hover and press");

        // ScrollView wheel via child panel & clamping
        CHECK(inst.ProcessPointer({ { 450.0f, 100.0f }, false, false, false, -2.0f }, &actions),
              "Wheel event scrolls enclosing ScrollView");
        CHECK(std::abs(inst.FindNodeByID("feed")->ScrollOffset.y - 60.0f) < 1e-3f,
              "ScrollView scrolled by 2 * 30 = 60 logical px");

        // Keyboard focus navigation & skip disabled button + activation
        inst.SetFocusedNodeUID(inst.FindNodeByID("under_btn")->UID);
        CHECK(inst.NavigateFocus("down") && inst.GetFocusedNodeUID() == inst.FindNodeByID("btn_2")->UID,
              "NavigateFocus moves down from under_btn to btn_2");
        CHECK(!inst.NavigateFocus("down") && inst.GetFocusedNodeUID() == inst.FindNodeByID("btn_2")->UID,
              "NavigateFocus refuses disabled target and keeps valid focus");
        CHECK(inst.ActivateFocusedButton(&actions) && actions.size() == 1 && actions[0].ActionName == "Second.Action",
              "ActivateFocusedButton queues Second.Action");

        // Capture auto-resets if captured button becomes invisible during binding update
        const std::string srcTogglable = R"(
            Canvas {
                id: "c"
                referenceResolution: [800, 600]
                Button {
                    id: "vanish_btn"
                    visible: "{HideMe ? false : true}"
                    anchoredPosition: [10, 10]
                    sizeDelta: [120, 40]
                    onClick: "ShouldNotFire"
                }
            }
        )";
        UIDocumentDef vanishDef;
        CHECK(UIParser::ParseDefinition(srcTogglable, vanishDef), "Parse vanish def");
        UIInstance vanishInst(std::make_shared<const UIDocumentDef>(vanishDef));
        vanishInst.UpdateLayout({ 800.0f, 600.0f }, true);
        actions.clear();
        vanishInst.ProcessPointer({ { 50.0f, 25.0f }, true, true, false, 0.0f }, &actions);
        CHECK(vanishInst.GetCapturedNodeUID() != kInvalidNodeUID && vanishInst.GetFocusedNodeUID() != kInvalidNodeUID,
              "Captured and focused while visible");
        UIDataContext hideCtx;
        hideCtx.SetBool("HideMe", true);
        vanishInst.EvaluateBindings(hideCtx);
        CHECK(vanishInst.GetCapturedNodeUID() == kInvalidNodeUID && vanishInst.GetFocusedNodeUID() == kInvalidNodeUID,
              "Invisible node clears both capture and focus automatically");

        return true;
    }

    bool TestSceneUISystemArbitrationScriptBridgeAndGenerationValidation() {
        using namespace Kite;

        ScriptRegistry::Register<TelemetryUIScript>("TelemetryUIScript");

        auto scene = std::make_shared<Scene>();
        int modalClicks = 0;
        int lowClicks = 0;
        scene->GetUIDataContext().RegisterAction("Modal.OK", [&]() { ++modalClicks; });
        scene->GetUIDataContext().RegisterAction("Low.BG", [&]() { ++lowClicks; });

        // Entity supplying script fields
        Entity playerEnt = scene->CreateEntity("PlayerActor");
        playerEnt.AddComponent<ScriptStackComponent>("TelemetryUIScript");
        playerEnt.GetComponent<ScriptStackComponent>().Slots.front().Bind("TelemetryUIScript", true);

        // Low SortOrder Canvas bound via DataSourceEntityID to PlayerActor
        const char* lowSrc = R"(
            Canvas {
                id: "low_canvas"
                referenceResolution: [1280, 720]
                Text {
                    id: "telemetry_txt"
                    text: "{Player.Callsign}: {Player.HP}"
                }
                Button {
                    id: "low_btn"
                    anchoredPosition: [100, 100]
                    sizeDelta: [300, 120]
                    onClick: "Low.BG"
                }
            }
        )";
        UIDocumentDef lowDef;
        CHECK(UIParser::ParseDefinition(lowSrc, lowDef), "Parse low HUD");
        Entity lowEnt = scene->CreateEntity("LowHUD");
        auto& lowComp = lowEnt.AddComponent<UICanvasComponent>();
        lowComp.SortOrder = 1;
        lowComp.DataSourceEntityID = playerEnt.GetUUID();
        lowComp.Definition = std::make_shared<const UIDocumentDef>(lowDef);
        lowComp.Instance = std::make_shared<UIInstance>(lowComp.Definition);

        // High SortOrder Modal Canvas overlapping [100..250, 100..200]
        const char* highSrc = R"(
            Canvas {
                id: "modal_canvas"
                referenceResolution: [1280, 720]
                Button {
                    id: "modal_btn"
                    anchoredPosition: [100, 100]
                    sizeDelta: [150, 80]
                    onClick: "Modal.OK"
                }
            }
        )";
        UIDocumentDef highDef;
        CHECK(UIParser::ParseDefinition(highSrc, highDef), "Parse high modal");
        Entity highEnt = scene->CreateEntity("ModalHUD");
        auto& highComp = highEnt.AddComponent<UICanvasComponent>();
        highComp.SortOrder = 10;
        highComp.Definition = std::make_shared<const UIDocumentDef>(highDef);
        highComp.Instance = std::make_shared<UIInstance>(highComp.Definition);

        std::vector<PendingSceneUIAction> queue;
        SceneUIPointerState ptr;
        ptr.ViewportPos = { 150.0f, 130.0f };
        ptr.PointerInsideViewport = true;

        // Press inside overlapping area -> hits ModalHUD (SortOrder=10), blocks LowHUD (SortOrder=1)
        ptr.MouseDown = true; ptr.MouseJustPressed = true; ptr.MouseJustReleased = false;
        auto resPress = SceneUISystem::ProcessInputAndQueueActions(*scene, ptr, { 1280.0f, 720.0f }, 1.0f, queue);
        CHECK(resPress.ConsumedPointer && queue.empty(), "Modal SortOrder=10 consumes press before LowHUD");

        // Verify ScriptStackComponent fields synced into lowComp Instance
        const auto* telNode = lowComp.Instance->FindNodeByID("telemetry_txt");
        CHECK(telNode && telNode->Text == "Valkyrie: 85",
              "SceneUISystem bridged ScriptStackComponent fields via DataSourceEntityID: got '" + (telNode ? telNode->Text : "") + "'");

        // Release inside Modal -> queues Modal.OK -> DrainUIActions fires Modal.OK and NOT Low.BG
        ptr.MouseDown = false; ptr.MouseJustPressed = false; ptr.MouseJustReleased = true;
        SceneUISystem::ProcessInputAndQueueActions(*scene, ptr, { 1280.0f, 720.0f }, 1.0f, queue);
        CHECK(queue.size() == 1 && queue[0].ActionName == "Modal.OK", "Modal.OK queued cleanly");
        CHECK(SceneUISystem::DrainUIActions(*scene, queue) == 1 && modalClicks == 1 && lowClicks == 0,
              "DrainUIActions dispatched Modal.OK and arbitration blocked Low.BG");

        // Generation / Destroy validation: queued action for destroyed canvas OR cleared scene MUST be dropped safely
        ptr.MouseDown = true; ptr.MouseJustPressed = true; ptr.MouseJustReleased = false;
        SceneUISystem::ProcessInputAndQueueActions(*scene, ptr, { 1280.0f, 720.0f }, 1.0f, queue);
        ptr.ViewportPos = { 150.0f, 130.0f };
        ptr.MouseDown = false; ptr.MouseJustPressed = false; ptr.MouseJustReleased = true;
        SceneUISystem::ProcessInputAndQueueActions(*scene, ptr, { 1280.0f, 720.0f }, 1.0f, queue);
        CHECK(queue.size() == 1, "Action queued before mutation");
        scene->DestroyEntity(highEnt);
        CHECK(SceneUISystem::DrainUIActions(*scene, queue) == 0 && modalClicks == 1,
              "Stale action referencing destroyed entity/generation dropped by DrainUIActions");

        // Queue Low.BG click -> Clear scene -> DrainUIActions drops cleanly across epoch reset
        ptr.ViewportPos = { 300.0f, 150.0f };
        ptr.MouseDown = true; ptr.MouseJustPressed = true; ptr.MouseJustReleased = false;
        SceneUISystem::ProcessInputAndQueueActions(*scene, ptr, { 1280.0f, 720.0f }, 1.0f, queue);
        ptr.MouseDown = false; ptr.MouseJustPressed = false; ptr.MouseJustReleased = true;
        SceneUISystem::ProcessInputAndQueueActions(*scene, ptr, { 1280.0f, 720.0f }, 1.0f, queue);
        CHECK(queue.size() == 1 && queue[0].ActionName == "Low.BG", "Low.BG queued after ModalHUD removal");
        scene->Clear();
        CHECK(SceneUISystem::DrainUIActions(*scene, queue) == 0 && lowClicks == 0,
              "Cleared scene epoch/generation drops stale UI action safely");

        return true;
    }

} // namespace

int main() {
    Kite::Log::Init();
    Kite::JobSystem::Init(2);
    Kite::PhysicsEngine::Init();

    bool ok = true;
    ok = ok && TestInterpolatedDefaultsLayoutInvalidationAndTernary();
    ok = ok && TestPointerCaptureRaycastBlockingScrollAndKeyboardFocus();
    ok = ok && TestSceneUISystemArbitrationScriptBridgeAndGenerationValidation();

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();

    std::cout << "KiteCanvas2DInputAndBindingTests: " << (ok ? "PASS" : "FAIL") << "\n";
    return ok ? 0 : 1;
}
