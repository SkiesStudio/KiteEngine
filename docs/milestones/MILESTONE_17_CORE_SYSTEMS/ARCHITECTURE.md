# Milestone 17 — Core Systems Overhaul: Scripting, Canvas2D, Actor & Camera Architecture

**Status** — Proposed target for **Phase 46** (Standalone Clean-Slate System Completion track; developed on dedicated parallel worktree `AxleEngine-m17-core` / branch `feat/m17-core-systems` and released checkpoint-by-checkpoint per explicit user authorization). [Execution and acceptance](PLAN.md).

**Primary Specification** — [`CAMERA_AND_ACTOR_ARCHITECTURE.md`](../../design/CAMERA_AND_ACTOR_ARCHITECTURE.md).

---

## 1. Clean-Slate Policy (No Backward Compatibility)

Milestone 17 applies a **strict zero-legacy cutover**:
- **Zero Deprecated Shims:** No single-script `NativeScriptComponent:` YAML compatibility bridge, no `OnImGuiRender()` compatibility hooks in `ScriptableEntity` or `Scene`, no `Axle_SetImGuiContext` shim in `AxleScripts.dll`, no legacy `UICanvasImGuiRenderer` dual path, and no `AssetManager::GetOrCreateMetadata(...)` stubs.
- **Complete Legacy `<Axle/Vehicle.hpp>` Purge:** Delete all broken fixture scripts importing the retired header (`Tests/Fixtures/Assets/scripts/RacingHUD.hpp`, `CarController.hpp`, `VehicleChaseCamera.hpp`), delete the `EXCLUDE REGEX` workaround in `Tests/CMakeLists.txt`, and update legacy scenes/tests to clean plugin-agnostic Canvas2D/Actor fixtures (preserving modular `Plugins/Vehicle/` completely intact).
- **Complete Canvas Hardcode Purge:** Strip all legacy Vehicle mock state from `UICanvasDesignerPanel`, strip hardcoded 16-tick redline RPM marks from `RadialGauge` & `UIPalettePanel`, remove fake `Engine.FPS = 60` injection from `EditorLayer`, and extract hardcoded `"OnResumeGame"` / `"OnQuitGame"` / `"Game.IsPaused"` pause menu assumptions out of `RuntimeLayer`.

---

## 2. Boundary, Ownership & Decoupling Policy

| Layer / Module | Owns in M17 | Must Exclude |
| --- | --- | --- |
| `Engine/Core` (`L0`) | `CameraBlendCurve` easing math, generic utilities | Scene, Physics, Input, RHI, ImGui |
| `Engine/Platform` (`L1`) | `InputActionMap` (named Actions & 1D/2D Axes, focus-suppression handshake with `M20`) | ECS, Physics, Renderer |
| `Engine/Project` (`L2`) | `ProjectConfig::ScriptDirectory` (`"Scripts"`) persisted in `.axleproj` | Compiler/build processes |
| `Engine/SceneData` (`L3`) | Pure CPU data & propagation: `EntityStateComponent`, `LayerComponent`, `GameplayTagComponent`, `PrefabInstanceComponent`, serialized slot overrides, `SceneCommandBuffer` mutation safety | Jolt headers, NRI/OpenGL/Renderer, ImGui |
| `Engine/Physics` (`L3`) | `PhysicsScene::SphereCast` / `Raycast` layer-filtered sweeps and thread-safe contact/trigger queue collection | `SceneData`, `Renderer`, `ScriptableEntity` |
| `Engine/Renderer` (`L3`) | `PerspectiveCamera` Roll-preserving `SetWorldTransform`, aspect-aware `SceneExtraction`, Frustum wireframe debug geometry, per-camera `ViewRequest` overrides, GPU `Canvas2D` / `CanvasRenderer` | Gameplay rig state, `SpringArm`, scripting |
| `Engine/Scene` (`L4`) | Type-safe `ScriptFieldAccessor` (zero UB), copy-safe `ScriptRuntimeHandle`, multi-script `ScriptStackComponent` + `ExecutionOrder`, bumped `AXLE_SCRIPT_ABI_VERSION` (`5`), ImGui-free `ScriptableEntity` + `SetUI`/`RegisterUIAction`, full YAML & UUID remap codecs, project-aware `ScriptCompiler` / `ScriptHotReloadManager`, `OnEnable`/`OnCollision*`/`OnTrigger*`, `PlayerControllerComponent`, `SpringArmComponent`, `CameraDirector` | `<imgui.h>`, Dear ImGui calls, legacy `<Axle/Vehicle.hpp>`, `Axle_SetImGuiContext` |
| `Engine/UI` & `Editor` (`L4`/`L7`) | Clean generic `UICanvasDesignerPanel` (auto-detected binding mock editor), generic `UIRadialGaugeNode` GPU rendering, live `UIDocument::ProcessInput` in Play & Runtime, `ScriptStack` & `EntityState`/`Layer`/`Tag` Inspector cards, Camera Frustum gizmo, PiP Preview, Pilot Camera, `F` Focus, `Alt+Orbit`, Scroll Fly Speed HUD; `AxleScripts` stripped of ImGui & `Axle::UI` | `UICanvasImGuiRenderer`, `m_Scene->OnImGuiRender()`, Vehicle UI mock fields |

---

## 3. Unified Script SDK & Canvas2D Pipeline

```mermaid
flowchart TB
    subgraph DevAndShip["Identical Script Surface (Editor Hot-Reload & Shipping Static)"]
        SDK["Gameplay SDK: Scene + SceneData + Physics + Audio + UI2D + Platform"]
        PROJ["&lt;ProjectRoot&gt;/Scripts/*.hpp,.cpp (ProjectConfig::ScriptDirectory)"]
        PROJ --> SDK
    end

    subgraph EditorTools["Editor Authoring (ImGui Isolated Here Only)"]
        BLD["Dynamic ScriptCompiler (Matches Host Debug/Release + Build Dir)"] --> RELOAD["ScriptHotReloadManager (Per-Slot UUID State + ABI v5)"]
        DES["UICanvasDesignerPanel (Generic Auto-Detected Binding Preview)"] --> DOC["UIDocument (.axleui / .axleasset)"]
        VP["Editor Scene Viewport: PiP + Frustum + Pilot + GPU Canvas2D Overlay"]
    end

    subgraph RuntimePath["Runtime & Execution Flow"]
        ACT["Entity = Actor (Enabled/Visible, LayerMask, Tags, ScriptStack, Events)"] --> BRG["Script <-> UIDataContext (SetUI + Scoped ActionToken)"]
        CAM["3-Layer Camera (CameraComponent + SpringArm + CameraDirector Blend)"] --> RND["RenderService + GPU Canvas2D/CanvasRenderer"]
        BRG --> RND
    end

    SDK --> RELOAD
    ACT --> VP
```

---

## 4. Cross-Milestone Integration Contracts

1. **Retired Sample Cleanup:** Removing legacy `<Axle/Vehicle.hpp>` test scripts (`RacingHUD.hpp`, `CarController.hpp`, `VehicleChaseCamera.hpp`) leaves the modular [`Plugins/Vehicle/`](../../../Plugins/Vehicle/) architecture untouched and independent.
2. **Superseding Archived Script/Canvas Draft:** Deferred [`SCRIPTING_AND_CANVAS_ARCHITECTURE_PLAN.md`](../../archive/design/deferred/SCRIPTING_AND_CANVAS_ARCHITECTURE_PLAN.md) (`SC-01..SC-04`) is absorbed and completed cleanly in `M17-A1`–`M17-B2`.
3. **Skeletal Socket Alignment ([M18](../MILESTONE_18_ANIMATION/ARCHITECTURE.md)):** `SpringArmComponent`, `CameraComponent`, and attached `PrefabInstance` subtrees evaluate after `FramePhase::AnimationVFX` in `FramePhase::LatePresentation` so sockets read posed transforms in the same frame.
4. **Canvas2D Alignment ([M20](../MILESTONE_20_CANVAS2D/ARCHITECTURE.md)):** `M17-A2` (`M17-02`, `M17-03`) delivers scoped `UIDataContext` actions, non-paused `ProcessInput`, Editor Play GPU `Canvas2D` parity, and UI focus suppression aligned directly with M20 authoring documents.
5. **Cooker & EditorOnly Stripping ([M21](../MILESTONE_21_COOKER/ARCHITECTURE.md)):** `EntityStateComponent::EditorOnly == true` strips editor-only markers during shipping `.axlepak` packaging and dependency traversal.
6. **Simulation Scale & Dormancy ([M23](../MILESTONE_23_SIMULATION_SCALE/ARCHITECTURE.md)):** `EntityStateComponent::EnabledInHierarchy` integrates cleanly ahead of `M23` significance throttling and body hibernation.
7. **Prefab Variant Continuity ([M24-05](../MILESTONE_24_MATERIAL_GRAPH_TOOLING/ARCHITECTURE.md#2-scene-tools)):** `PrefabInstanceComponent` provides the baseline identity anchor consumed by `M24-05` nested prefab variants.
