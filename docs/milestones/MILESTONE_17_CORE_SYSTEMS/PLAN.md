# Milestone 17 — Core Systems Overhaul Plan (Scripting, Canvas2D, Actor & Camera)

**Status** — Proposed (Standalone Clean-Slate System Completion track; developed on dedicated worktree `AxleEngine-m17-core` / branch `feat/m17-core-systems`; implementation releases strictly per explicit user approval).

**Phase 46** — Clean-Slate Purge & Script Architecture Refactor (46.1), Canvas2D Hardcode Purge & Runtime Parity (46.2), Actor & Entity Framework (46.3), Complete 3-Layer Camera System & UE5 Editor UX (46.4), Integrated Acceptance (46.5).

**Architecture** — [M17 Architecture & Boundaries](ARCHITECTURE.md) · [Core System Technical Specification](../../design/CAMERA_AND_ACTOR_ARCHITECTURE.md).

**Cross-References** — [M18 Animation](../MILESTONE_18_ANIMATION/PLAN.md) · [M20 Canvas2D](../MILESTONE_20_CANVAS2D/PLAN.md) · [M21 Cooker](../MILESTONE_21_COOKER/PLAN.md) · [M23 Simulation Scale](../MILESTONE_23_SIMULATION_SCALE/PLAN.md) · [M24-05 Prefab Variants](../MILESTONE_24_MATERIAL_GRAPH_TOOLING/PLAN.md).

---

## 1. Clean-Slate Execution Principles

1. **No Backward Compatibility:** Delete obsolete APIs, dual renderers, single-script legacy shims, and stale `.meta` stubs cleanly rather than maintaining bridge wrappers.
2. **Total `<Axle/Vehicle.hpp>` & ImGui Purge from Scripts:** Remove all dead fixture scripts referencing retired `<Axle/Vehicle.hpp>` and strip Dear ImGui completely from `Engine/Scene/`, `AxleScripts`, `AxleTestScripts`, and gameplay samples (while keeping `Plugins/Vehicle/` untouched).
3. **Zero-Hardcode Canvas2D & Script Pipeline:** Replace Vehicle mocks, RPM redlines, hardcoded `"build"` / `"Release"` / `Editor/src/Scripts/`, hardcoded FPS `60`, and hardcoded Runtime PauseMenu actions with clean project-driven, metadata-driven systems.
4. **Stage Order:** Clean the Scripting & Canvas2D foundation **first** (`Stage 1: M17-A1..B2`), then build the clean Actor & 3-Layer Camera systems cleanly atop it (`Stage 2: M17-C1..D2`).

---

## 2. Execution Checkpoints

### Stage 1 — Clean-Slate Scripting & Canvas2D Overhaul (Clean Foundation First)

| Checkpoint | Requirements | Scope & Verification Gate |
| --- | --- | --- |
| **M17-A1 · Purge `OnImGuiRender`, ImGui Leaks & `<Axle/Vehicle.hpp>`** | `M17-01` | Remove `ScriptableEntity::OnImGuiRender()`, `Scene::OnImGuiRender()`, `EditorLayer` Play ImGui dispatch, `Axle_SetImGuiContext` / `SyncImGuiContext`, and Dear ImGui + `Axle::UI` linkage from `AxleScripts` / `AxleTestScripts`; bump `AXLE_SCRIPT_ABI_VERSION` (`4 -> 5`); update `Test_ProjectScriptBoundary` to assert ImGui absence; delete dead scripts referencing `<Axle/Vehicle.hpp>` (`RacingHUD.hpp`, `CarController.hpp`, `VehicleChaseCamera.hpp`), drop `EXCLUDE REGEX` workaround in `Tests/CMakeLists.txt`, and migrate affected legacy test fixtures. |
| **M17-A2 · Purge Canvas Hardcodes & Complete Two-Way GPU Canvas2D** | `M17-02`, `M17-03` | Delete `UICanvasImGuiRenderer` and migrate Editor Play Canvas overlay onto unified GPU `Canvas2D`/`CanvasRenderer`; strip all 8 mock Vehicle variables from `UICanvasDesignerPanel` (replace with auto-detected dynamic binding inspector); strip hardcoded 16-tick redline RPM tachometer from `UIRadialGaugeNode` & `UIPalettePanel` (add explicit opt-in tick/threshold properties defaulting OFF); remove fake `Engine.FPS = 60` in `EditorLayer` and hardcoded `SetupPauseMenu` in `RuntimeLayer`; add owner-scoped `UIDataContext::UnregisterActionsByOwner`, `ScriptableEntity::SetUI`/`RegisterUIAction`, and active `UIDocument::ProcessInput` in Play & unpaused Runtime. |
| **M17-B1 · UB-Free Reflection, Copy-Safe Ownership, Multi-Script & Full Persistence** | `M17-04`, `M17-05` | Replace `ScriptFieldRegistry::CalculateOffset` (`char[]` UB) with type-erased `ScriptFieldAccessor` + static `DefaultValue`; replace raw `ScriptableEntity* Instance` and single `NativeScriptComponent` with RAII copy-safe `ScriptRuntimeHandle` + `ScriptStackComponent` (`SlotID`, `Enabled`, `ExecutionOrder`, zero single-script legacy compat); serialize/deserialize all 6 field types cleanly with `EntityRef` UUID remapping across `SceneSerializer`, `AssemblySerializer`, `DuplicateEntity`, and `Scene::Copy`. |
| **M17-B2 · Unified Project `Scripts/` Pipeline & Non-Hardcoded Compiler** | `M17-06` | Add `ProjectConfig::ScriptDirectory = "Scripts"` shared by `ContentBrowserPanel`, dynamic `ScriptCompiler` (auto-matching host Debug/Release + discovered build dir, dynamic file discovery on `Compile F9`), and `RuntimeBuild.cpp` (`AXLE_RUNTIME_SCRIPTS_ROOT`); remove `AssetManager::GetOrCreateMetadata` legacy call; resolve dragged `.hpp` script class names via metadata/header inspection instead of `p.stem()`. |

### Stage 2 — Actor / Entity Framework & 3-Layer Camera System

| Checkpoint | Requirements | Scope & Verification Gate |
| --- | --- | --- |
| **M17-C1 · Entity State, Layers & Multi-Tags** | `M17-07` | `EntityStateComponent` (`Enabled`/`Visible`/`HiddenInGame`/`EditorOnly` hierarchical propagation + Jolt/Extraction sync), `LayerComponent` (0–31 mask) + `GameplayTagComponent`, `Scene` query APIs, serialization, and `EntityInspector` integration. |
| **M17-C2 · Physics Contact/Trigger Events, Input Actions, Possession & Prefab Anchor** | `M17-08`, `M17-09` | Thread-safe Jolt contact/trigger queue dispatching `OnCollision*`/`OnTrigger*` in `FramePhase::PostStepSync`; named `InputActionMap` (arbitrated against Canvas2D focus); `PlayerControllerComponent` (`Possess`/`Unpossess`); `PrefabInstanceComponent` (`SourceUUID`, `InstanceNodeUUID`) for `M24-05`. |
| **M17-D1 · Complete `CameraComponent`, `SpringArm` & `CameraDirector` Blend** | `M17-10`, `M17-11` | Expand `CameraComponent` (Perspective/Ortho, `OrthoSize`, `Priority`, `AspectMode`, `CullingMask`, `ViewportRect`, `TargetTexturePath`, Post-Process overrides); fix `PerspectiveCamera::SetWorldTransform` Roll preservation & `SceneExtraction` aspect resolution; implement Jolt-swept `SpringArmComponent`, `CameraFollowComponent`, `CameraShakeComponent`, and `CameraDirector` (smooth Slerp/FOV transitions, TAA `CameraCut`, secondary view & `AudioListener` sync). |
| **M17-D2 · UE5-Style Editor Camera UX & Integrated Acceptance** | `M17-12`, `M17-13` | Camera Icon + Frustum Wireframe gizmo, Edit-mode PiP Preview inset, Pilot Camera + Eject, Frame Selected (`F`), `Alt+LMB` Orbit, Scroll Fly Speed Floating HUD; full Debug/Release unit & boundary verification (`Zero ImGui`, `Zero <Axle/Vehicle.hpp>`), D3D12/Vulkan/OpenGL GPU parity captures, and consolidated Codex review. |

---

## 3. Atomic Requirement Checklist (Phase 46)

### Phase 46.1: Scripting Cleanup and Core Refactor

- [ ] **M17-01 · Strip `OnImGuiRender`, Sever Script ImGui Linkage & Delete Legacy `<Axle/Vehicle.hpp>` Remnants (`A1`).** Remove `ScriptableEntity::OnImGuiRender()`, `Scene::OnImGuiRender()`, `EditorLayer` Play ImGui dispatch, `Axle_SetImGuiContext` / `SyncImGuiContext`, and Dear ImGui / `Axle::UI` links from `AxleScripts` and `AxleTestScripts`; bump `AXLE_SCRIPT_ABI_VERSION` to `5`; update `Test_ProjectScriptBoundary` to enforce zero ImGui exports; delete broken `<Axle/Vehicle.hpp>` test scripts (`RacingHUD.hpp`, `CarController.hpp`, `VehicleChaseCamera.hpp`), drop the `Tests/CMakeLists.txt` exclusion regex hack, and refactor affected fixture scenes/tests onto plugin-agnostic fixtures (keeping `Plugins/Vehicle/` intact).
- [ ] **M17-04 · UB-Free Reflection, Copy-Safe `ScriptStackComponent` & Deterministic Ordering (`B1`).** Replace `ScriptFieldRegistry::CalculateOffset` (`char[]` UB) with type-erased C++20 `ScriptFieldAccessor` (`Read`/`Write` + static `DefaultValue` eliminating temporary `Factory()` heap allocations during `Bind()`); replace single `NativeScriptComponent` and raw `ScriptableEntity* Instance` with `ScriptStackComponent` owning copy-safe RAII `ScriptSlot` entries (`UUID SlotID`, `Enabled`, `ExecutionOrder`); execute scripts deterministically ordered by `(ExecutionOrder, EntityUUID, SlotID)` with `OnEnable`/`OnDisable` callbacks.
- [ ] **M17-05 · Full Script Field Persistence & EntityRef UUID Remapping (`B1`).** Serialize/deserialize all 6 `ScriptField` types (`Float`, `Int`, `Bool`, `Vec3`, `String`, `EntityRef`), `SlotID`, `Enabled`, and `ExecutionOrder` across `SceneSerializer` and `AssemblySerializer`; implement `EntityRef` UUID remapping during `AssemblySerializer::Deserialize`, `Scene::DuplicateEntity`, and `Scene::Copy`; preserve `(EntityUUID, SlotID)` field state across hot-reload.
- [ ] **M17-06 · Unified Project `Scripts/` Pipeline & Non-Hardcoded `ScriptCompiler` (`B2`).** Add `ProjectConfig::ScriptDirectory` (`"Scripts"`); route `ContentBrowserPanel` C++ script/class generation there without obsolete `AssetManager::GetOrCreateMetadata` calls; remove hardcoded `"Release"`, `"build"`, and `Editor/src/Scripts/` assumptions from `ScriptCompiler`, `ScriptHotReloadManager`, and `Editor/CMakeLists.txt`; auto-match host config (`Debug`/`Release`), dynamically discover new project scripts on `Compile (F9)`, and resolve dropped `.hpp` classes cleanly from registered script metadata/header parsing.

### Phase 46.2: Clean Canvas2D System & Runtime UI Parity

- [ ] **M17-02 · Delete Legacy Canvas Hardcodes & Genericize `RadialGauge` / Designer (`A2`).** Strip all 8 mock Vehicle variables from `UICanvasDesignerPanel` and replace with an **Auto-Detected Binding Inspector** populating live test controls from parsed document keys; remove hardcoded 16-tick redline RPM marks from `RadialGauge` and racing copy from `UIPalettePanel` (add explicit opt-in `ShowTicks`, `TickCount`, `ThresholdValue`, `ThresholdColor` properties defaulting OFF on `UIRadialGaugeNode` & GPU `Canvas2D`); remove fake `Engine.FPS = 60` in `EditorLayer` and decouple hardcoded `"OnResumeGame"` / `"OnQuitGame"` / `"Game.IsPaused"` from `RuntimeLayer`.
- [ ] **M17-03 · Unified GPU `Canvas2D`, Interactive Play Input & Scoped Script Bridge (`A2`).** Delete `UICanvasImGuiRenderer` and render Editor Play `UICanvasComponent` overlays through unified GPU `Canvas2D`/`CanvasRenderer`; wire `UIDocument::ProcessInput` into both `EditorLayer` (Play Mode) and unpaused `RuntimeLayer` with UI click consumption flags; add owner-scoped `UIDataContext::UnregisterActionsByOwner(UUID)` + `ScriptableEntity::SetUI` / `RegisterUIAction` with automatic cleanup in `OnDestroy()`.

### Phase 46.3: Actor and Gameplay Core Extensions

- [ ] **M17-07 · Entity Activation, Visibility, Layers & Multi-Tag Queries (`C1`).** Implement `EntityStateComponent` (`EnabledSelf`, `EnabledInHierarchy`, `VisibleSelf`, `VisibleInHierarchy`, `HiddenInGame`, `EditorOnly`) with reparent propagation, serialization, `Scene::Copy`, `SceneExtraction` filtering, Jolt body activation sync, and Inspector header controls; decouple `TagComponent` (Display Name) from `LayerComponent` (0–31 bitmask) and `GameplayTagComponent` + `Scene` query helpers.
- [ ] **M17-08 · Buffered Physics Collision/Trigger Callbacks (`C2`).** Collect thread-safe Jolt contact/trigger events during `ExecutePhysicsPhase` and dispatch `OnCollisionEnter/Stay/Exit` and `OnTriggerEnter/Stay/Exit` deterministically on the owner thread in `FramePhase::PostStepSync`.
- [ ] **M17-09 · Gameplay Input Actions, Possession & Prefab Identity Anchor (`C2`).** Implement `InputActionMap` (named Actions & 1D/2D Axes respecting Canvas2D UI focus), `PlayerControllerComponent` (`Possess`/`Unpossess`), and `PrefabInstanceComponent` (`SourceAssetPath`, `SourceUUID`, `InstanceNodeUUID`) consumed by `M24-05`.

### Phase 46.4: Complete 3-Layer Camera System & UE5 Editor UX

- [ ] **M17-10 · Full `CameraComponent`, Roll Preservation & Multi-View Extraction (`D1`).** Expand `CameraComponent` (Perspective/Orthographic, `OrthoSize`, `Priority`, `AspectMode`, `CullingMask`, `ViewportRect`, `TargetTexturePath`, per-camera Post-Process overrides); preserve Roll in `PerspectiveCamera::SetWorldTransform` and propagate true viewport aspect in `SceneExtraction`.
- [ ] **M17-11 · Engine `SpringArmComponent`, Shake & `CameraDirector` Blend (`D1`).** Implement Jolt-swept `SpringArmComponent`, `CameraFollowComponent`, trauma-driven `CameraShakeComponent`, and `CameraDirector` (priority selection, smooth Position/`glm::slerp`/FOV transitions, TAA `CameraCut` control, secondary `ViewportRect`/`TargetTexture` view submission, and `AudioListener` tracking).
- [ ] **M17-12 · UE5-Style Editor Camera Frustum, PiP Preview, Pilot & Navigation (`D2`).** Render Camera icons + Frustum wireframes in `Scene` viewport, add collapsible bottom-right PiP Preview on Camera selection, implement Pilot Selected Camera ("Look Through") + Eject, `F` Focus/Frame Selected, `Alt+LMB` Orbit, and Mouse-Wheel Fly Speed HUD readout.

### Phase 46.5: Integrated Verification & Review

- [ ] **M17-13 · Verification Matrix & Consolidated Acceptance Review (`D2`).** Pass `check_architecture.py`; assert zero `<imgui.h>` and zero `<Axle/Vehicle.hpp>` leakage outside `Plugins/Vehicle/` and Editor panels; pass Debug/Release CPU unit/persistence/ABI/hot-reload tests (`Test_ProjectScriptBoundary`, `Test_ScriptPersistenceAndReflectionUnit`, `Test_ActorGameplayUnit`, `Test_CameraDirectorUnit`); verify strict D3D12, Vulkan 1.3 (0 validation errors), and OpenGL 4.5 multi-view/PiP/Frustum/Pilot/GPU-Canvas2D captures + `AxleRuntime` shipping parity; archive review evidence under `docs/reviews/`.

---

## 4. Parallel Development Gate (`AxleEngine-m17-core`)

- Developed in parallel worktree **`D:/WorkSpace/AxleEngine-m17-core`** (`feat/m17-core-systems`) with its own isolated `build/` directory, keeping `main` (`AxleEngine`), `feat/m16-studio` (`AxleEngine-m16`), and legacy-named animation branch `feat/m17-cpu` (`AxleEngine-m17`) completely undisturbed until merge & consolidated Codex review.
- No C++ implementation edits begin until user approval of this updated architecture and milestone plan.
