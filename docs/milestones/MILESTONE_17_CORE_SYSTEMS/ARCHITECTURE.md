# Milestone 17 — Core Systems Overhaul: Scripting, Canvas2D, Actor & Camera Architecture

**Status** — Active target for **Phase 46** (Standalone Clean-Slate System Completion track; 5-Batch / 11-Checkpoint schedule `M17-A`..`M17-E` developed on dedicated parallel worktree `AxleEngine-m17-core` / branch `feat/m17-core-systems` and released checkpoint-by-checkpoint per explicit user authorization). [Execution and acceptance](PLAN.md).

**Primary Specification** — [`CAMERA_AND_ACTOR_ARCHITECTURE.md`](../../design/CAMERA_AND_ACTOR_ARCHITECTURE.md).

---

## 1. Clean-Slate Policy (No Backward Compatibility)

Milestone 17 applies a **strict zero-legacy cutover**:
- **Zero Deprecated Shims:** No `NativeScriptComponent` single-script YAML bridge, no `AssemblyComponent` duplicate alongside `PrefabInstanceComponent`, no `OnImGuiRender()` hooks in `ScriptableEntity` or `Scene`, no `Axle_SetImGuiContext` shim in `AxleScripts.dll`, and no legacy `UICanvasImGuiRenderer` dual rendering path.
- **Complete Legacy `<Axle/Vehicle.hpp>` Purge:** Delete all dead fixture scripts importing the retired header (`Tests/Fixtures/Assets/scripts/RacingHUD.hpp`, `CarController.hpp`, `VehicleChaseCamera.hpp`), drop the `EXCLUDE REGEX` workaround in `Tests/CMakeLists.txt`, and migrate affected legacy tests onto clean plugin-agnostic fixtures (preserving modular `Plugins/Vehicle/` completely intact).
- **Complete Canvas & Runtime Hardcode Purge:** Remove the 8 dead Vehicle mock fields in `UICanvasDesignerPanel.hpp`, delete `UICanvasImGuiRenderer` (including its hardcoded 16-tick redline RPM strokes) across **all three** Editor surfaces (Play overlay, Edit/2D overlay, Designer preview), strip racing copy from `UIPalettePanel.cpp`, remove fake `Engine.FPS = 60` injection from `EditorLayer`, and remove hardcoded `SetupPauseMenu()` + hardcoded `KeyCode::Escape -> m_IsPaused` from `RuntimeLayer`.
- **Correct Asset Metadata Boundary:** Keep `AssetManager::GetOrCreateMetadata` for native assets inside `assets/` (AF-01 embedded-UUID contract), while stopping `ContentBrowserPanel::CreateNewScript` / `CreateNewClass` from invoking it on C++ source files inside `<ProjectRoot>/Scripts/`.

---

## 2. Boundary, Ownership & Decoupling Policy (`architecture_rules.json`)

Module ownership maps 1-to-1 to the 6 enforced levels in [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json):

| Layer / Module | Owns in M17 | Must Exclude |
| --- | --- | --- |
| `Level 0` · `Engine/Core` | `CameraBlendCurve` easing math, generic utilities | Scene, Physics, Input, RHI, ImGui |
| `Level 0` · `Engine/SceneData` | Pure CPU data & hierarchical propagation: `EntityStateComponent` (auto-attached in `CreateEntity`, propagated in `SetParent`), `LayerComponent` (0–31), `GameplayTagComponent`, `PrefabInstanceComponent` (replacing `AssemblyComponent`), `PawnControlInputComponent`, `SceneCommandBuffer` (including deferred `InstantiatePrefab`), lightweight typed `SceneEventBus` event payloads | Platform, Jolt, NRI/OpenGL/Renderer, UI/ImGui |
| `Level 1` · `Engine/Platform` | Extended `InputContext` (`GetMouseDeltaFn` with cursor-lock spike guard, `IsMouseButtonJustReleasedFn`, DLL-bridged `InputActionMap` queries, UI focus suppression handshake) | ECS, Physics, Renderer, ImGui |
| `Level 1` · `Engine/Physics` | 64-layer Jolt `ObjectLayer` encoding `(isMoving << 5) \| layer` + 32×32 `LayerCollisionMatrix`; `SetBodyInSimulation` (`RemoveBody`/`AddBody`, never sleep-only `DeactivateBody`); `mIsSensor` wiring; layer-filtered `CastRay` & `SphereCast`; thread-safe `PhysicsContactCollector` fed by both `JPH::ContactListener` and `JPH::CharacterContactListener` | `SceneData`, `Scene`, `Renderer`, `ScriptableEntity`, ImGui |
| `Level 2` · `Engine/Project` | `ProjectConfig::ScriptDirectory` (`"Scripts"`), optional `LayerNames`/`LayerCollisionMatrix` & `InputBindings` in `.axleproj` | Compiler/build processes, Scene |
| `Level 2` · `Engine/Renderer` | Scale-safe/Roll-preserving `PerspectiveCamera::SetWorldTransform`; `ViewRequest` (`ViewportRect`, `ViewClearMode`, `CullingMask`, `IsGameplayView`, `ViewInstanceKey`, `CameraPiP`/`SecondaryCamera`); `RuntimeRenderTargetRegistry` (explicit resolution/format descriptors, `DeviceEpoch`/scene retirement, consumed by `MaterialTextureCache` & `CanvasRenderer`); GPU `CanvasRenderer` fixes (Vulkan `ShaderResource -> ColorAttachment` transition, GL offscreen `Framebuffer*`, reusable upload buffers, opt-in `RadialGauge` ticks/threshold) | Gameplay rig state, `SpringArm`, scripting, ImGui |
| `Level 2` · `Engine/UI` (`UI2D` slice) | Shared `UICanvasMapping` (single letterbox/DPI coordinate transform), ancestor-aware & post-iteration-safe `UIDocument::ProcessInput`, owner-scoped `UIDataContext` (`RegisterAction`/`UnregisterActionsByOwner`/`CopyValuesOnly`), generic opt-in `UIRadialGaugeNode` properties | `<imgui.h>`, Editor panels, `Scene` |
| `Level 3` · `Engine/Scene` | UB-free `ScriptFieldAccessor` + static `DefaultValue`, copy-safe `ScriptRuntimeHandle` + `ScriptStackComponent` + `ExecutionOrder` + late-spawn `OnCreate`/`OnEnable`, `RuntimeComponentCodec` & full YAML/UUID-remap persistence, `AXLE_SCRIPT_ABI_VERSION = 5`, ImGui-free `ScriptableEntity` (`SetUI`/`RegisterUIAction`/`GetCommandBuffer`/`GetScript<T>`/`GetPhysicsScene`/`DestroySelf`), deferred `SceneRuntimeControl` (`RequestPause`/`SetTimeScale`/`RequestQuit`/`RequestSceneLoad`), owner-scoped `SceneEventBus` dispatch (auto-cleared on reload so `M19`/`M20` emit events without ABI breaks), strict pre-`FreeLibrary` hot-reload & project-switch teardown barrier, isolated per-project `ScriptCompiler` (paths passed via `CompileRequest`, zero `Scene -> Project` link), O(1) `BodyID -> Entity` & `PostStepSync` contact/trigger dispatch, `PlayerControllerComponent`, `SpringArmComponent`, `CameraFollowComponent`, `CameraShakeComponent`, `CameraDirector`, `EntityState` sync across all bridges/`SceneExtraction`/`RHIObjectPicker`, multi-view `RenderService`/`RHISceneRenderer`/GL support | `<imgui.h>`, Dear ImGui calls, `Axle::Project`, `Axle::UI`, `Plugins/*`, legacy `<Axle/Vehicle.hpp>`, `Axle_SetImGuiContext` |
| `Level 5` · `Engine/UI` (Editor), `Editor`, `Runtime` | **Editor/UI:** Auto-detected binding inspector & GPU offscreen preview in `UICanvasDesignerPanel`; GPU `Canvas2D` Play & Edit/2D overlays (`RectTransformGizmo` aligned via `UICanvasMapping`); `ScriptStack`/`EntityState`/`Layer`/`Tag`/`PrefabInstance` Inspector cards; Play Mode wired to `CameraDirector`, `SceneRuntimeControl` (`RequestQuit` stops Play without closing Editor), cursor-lock recovery on Eject/Stop, and project-switch DLL isolation; Camera Frustum gizmo, dedicated `CameraPiP` preview, child-aware Pilot Camera, `F` Focus, `Alt+LMB` Orbit, `MMB` Pan, RMB+Scroll Fly Speed HUD; `RuntimeBuild.cpp` & `OpenScriptsDirectory` using `ProjectConfig::ScriptDirectory`. **Runtime:** Zero-ImGui player, explicit shipping script registration (`InitializeCompiledScripts`), `CameraDirector` cutover (replacing manual `GetPrimaryCameraEntity`), unpaused `UIDocument::ProcessInput` (without shipping `CheckAndHotReload`), `SceneRuntimeControl` host draining (`RequestPause`/`SetTimeScale`/`RequestQuit`/`RequestSceneLoad`), `VerifySimulationContract` migrated to `ScriptStackComponent`. **Policy:** `architecture_rules.json` forbids `"imgui.h"` in `Scene`, `UI2D`, `Runtime`; `check_architecture.py` enforces an ImGui-free policy on `AxleScripts`/`AxleTestScripts`. | `UICanvasImGuiRenderer`, `m_Scene->OnImGuiRender()`, hardcoded `SetupPauseMenu`/`Escape`, Vehicle mock fields, shipping `CheckAndHotReload()` |

---

## 3. Unified Script SDK, Hot-Reload & GPU Canvas2D Pipeline

```mermaid
flowchart TB
    subgraph DevAndShip["Identical ImGui-Free Script Surface (Editor DLL & Shipping Static)"]
        SDK["Gameplay SDK: Core + Platform + SceneData + Scene + Physics + Audio + UI2D + Renderer"]
        PROJ["&lt;ProjectRoot&gt;/&lt;ScriptDirectory&gt;/**/*.{hpp,cpp} (default: Scripts/)"]
        PROJ --> SDK
    end

    subgraph EditorTools["Editor Authoring (ImGui Isolated to Level 5 UI/Editor Only)"]
        BLD["Isolated Per-Project ScriptCompiler (&lt;ProjectRoot&gt;/Intermediate/Scripts)"] --> RELOAD["ScriptHotReloadManager (Pre-FreeLibrary Teardown + ABI v5 + InputAction Bridge)"]
        DES["UICanvasDesignerPanel (Auto-Detected Bindings + Offscreen GPU Canvas2D)"] --> DOC["UIDocument (.axleui) + Shared UICanvasMapping"]
        VP["Editor Scene Viewport: CameraPiP + Frustum + Child-Aware Pilot + GPU Canvas2D (Play & Edit/2D)"]
    end

    subgraph RuntimePath["Unified SimulationDriver & Multi-View Execution"]
        ACT["Entity = Actor (EntityState + Jolt Remove/Add, 64-Layer Jolt, Tags, ScriptStack, Contact/Character Events)"] --> BRG["Script <-> UIDataContext (SetUI + Scoped SlotID Actions)"]
        CAM["3-Layer Camera (CameraComponent + SpringArm SphereCast + CameraDirector Blend)"] --> RND["RenderService (Main + ViewportRect + RuntimeRenderTargetRegistry) + GPU CanvasRenderer"]
        BRG --> RND
    end

    SDK --> RELOAD
    ACT --> VP
```

---

## 4. Critical Architectural Invariants

1. **Exact `SimulationPhase` & Host Frame Ordering:** M17 integrates strictly with [`SimulationDriver.cpp`](../../../Engine/Scene/src/SimulationDriver.cpp#L55-L72) (`FrameScripts` -> `0..N` ticks of `FixedControls -> Physics -> PostStepSync -> AnimationVFX` -> `LatePresentation`). `PostStepSync` flushes `SceneCommandBuffer` (including deferred `InstantiatePrefab`) after collision/trigger dispatch; late-spawned script slots initialize (`OnCreate` -> `OnEnable`) on the next `SceneScriptBridge` boundary before ticking; `LatePresentation` evaluates `SpringArm`/`CameraDirector` safely even when `ticks == 0` or `dt == 0`; deferred `SceneRuntimeControl` requests (`RequestPause`, `SetTimeScale`, `RequestQuit`, `RequestSceneLoad`) drain at end-of-frame outside `AdvanceFrame` so a script never destroys its own active `Scene` mid-iteration.
2. **Static-Library / DLL & Project-Switch Boundary Safety:** Because `Axle::Platform` and `Axle::Scene` link statically into both Host and `AxleScripts.dll`, `InputActionMap` and `MouseDelta` queries cross `InputContext` via `Axle_SetInputContext` (suppressing first-frame `CursorMode::Locked` warp spikes and restoring `CursorMode::Normal` on Eject/Stop), and `ScriptHotReloadManager` tears down every `ScriptRuntimeHandle`, dynamic `UIDataContext` action, `SceneEventBus` script listener, and `ScriptFieldAccessor` thunk before `FreeLibrary` — on both F9 reload and Editor project switches (`Open Project` / `New Project`). `Scene::Copy` copies `UIDataContext` values only (`CopyValuesOnly`), never live action lambdas or runtime listeners.
3. **Jolt Physics Correctness:** Disabling an entity removes its body from simulation (`RemoveBody`/`AddBody`), never sleep-only `DeactivateBody()`. Contact collection captures both rigid/sensor bodies (`JPH::ContactListener`) and `CharacterVirtual` (`JPH::CharacterContactListener`) without locking `BodyInterface` on Jolt workers, backed by O(1) `BodyID -> Entity` resolution and active-pair exit synthesis.
4. **Multi-Backend GPU Parity & RT Pass Order:** `CanvasRenderer::Submit` uses explicit layout transitions (no `Undefined` + `LoadOp::LOAD` Vulkan UB) and supports offscreen GL `Framebuffer*` targets; `RHISceneRenderer` isolates `CameraPiP` and `SecondaryCamera` views from `AssetPreview` and Main temporal history; `RuntimeRenderTargetRegistry` renders all `TargetTextureId` cameras **before** the Main camera and `Canvas2D` overlay (with `DeviceEpoch`/scene retirement and self-feedback cycle guards) and both `EditorLayer` Play Mode and `RuntimeLayer::OnUpdate` execute through `CameraDirector`.

---

## 5. Cross-Milestone Integration Contracts

1. **Retired Sample Cleanup:** Deleting legacy `<Axle/Vehicle.hpp>` fixture scripts leaves modular [`Plugins/Vehicle/`](../../../Plugins/Vehicle/) untouched; `PawnControlInputComponent` gives `Plugins/Vehicle` a clean SDK-friendly input sink without coupling `Scene -> Vehicle`.
2. **Superseding Archived Script/Canvas Draft:** Deferred [`SCRIPTING_AND_CANVAS_ARCHITECTURE_PLAN.md`](../../archive/design/deferred/SCRIPTING_AND_CANVAS_ARCHITECTURE_PLAN.md) (`SC-01..SC-04`) is fully absorbed and completed in `M17-A1`–`M17-B2`.
3. **Canvas2D Authoring Boundary ([M18](../MILESTONE_18_CANVAS2D/ARCHITECTURE.md)):** `M17-A2` closes the runtime GPU `Canvas2D` path (Play, Edit/2D, Designer preview, Runtime), unified `UICanvasMapping`, ancestor-aware `ProcessInput`, owner-scoped `UIDataContext` actions, and UI focus suppression; `M18` immediately builds visual Canvas authoring transactions, handles, undo/redo, responsive layout/scroll/keyboard nav, and font/image packaging cleanly on top (with zero dependency on M16 RT, Animation, or VFX).
4. **Skeletal Animation & Physics/Event Contracts ([M19](../MILESTONE_19_ANIMATION/ARCHITECTURE.md)):** `SpringArmComponent`, `CameraComponent`, and attached `PrefabInstanceComponent` subtrees evaluate in `SimulationPhase::LatePresentation` after `SimulationPhase::AnimationVFX` so sockets read posed transforms in the same frame. `M19` directly reuses M17's layer/trigger/ignore-body-filtered `PhysicsScene::CastRay`/`SphereCast` for foot-IK/ground queries (`M19-06.3`) and publishes animation notify markers through M17's owner-scoped `SceneEventBus` seam (`M19-05.6`) without bumping `AXLE_SCRIPT_ABI_VERSION`.
5. **VFX Lifecycle & Event Contracts ([M20](../MILESTONE_20_VFX/ARCHITECTURE.md)):** `M20` consumes `EntityStateComponent` activation/visibility, `LatePresentation` socket alignment, and the `SceneEventBus` trigger seam without modifying core script ABI.
6. **Cooker, Prefab Variants & EditorOnly Stripping ([M21](../MILESTONE_21_COOKER/ARCHITECTURE.md)):** `EntityStateComponent::EditorOnly == true` strips editor-only entities during shipping `.axlepak` packaging and dependency traversal, while `PrefabInstanceComponent` (cleanly replacing `AssemblyComponent`) provides the baseline per-node identity anchor consumed directly by `M21-00` (`M21-A0`) Prefab Variants & Scene Authoring Transactions (Scene Undo/Redo).
7. **Simulation Scale & Dormancy ([M22](../MILESTONE_22_SIMULATION_SCALE/ARCHITECTURE.md)):** `EntityStateComponent::EnabledInHierarchy`, `CameraDirector`, and `PhysicsScene::SetBodyInSimulation` integrate cleanly ahead of `M22` significance throttling and hibernation.
