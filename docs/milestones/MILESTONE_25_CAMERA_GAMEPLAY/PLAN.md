# Milestone 25 — Core Gameplay & System Completion Plan

**Status** — Proposed (Standalone Core Gameplay & System Completion track; individual checkpoints release strictly per explicit user instruction).

**Phase 54** — Actor & Entity Core (54.1), Script Purity, Canvas2D Bridge & Input (54.2), Complete 3-Layer Camera System (54.3), System Lifecycle Polish & Integrated Acceptance (54.4).

**Architecture** — [Core System Boundaries](ARCHITECTURE.md) · [Full Technical Specification](../../design/CAMERA_AND_ACTOR_ARCHITECTURE.md).

**Cross-References** — [M17 Animation Sockets](../MILESTONE_17_ANIMATION/PLAN.md) · [M19 Canvas2D Input](../MILESTONE_19_CANVAS2D/PLAN.md) · [M20 Cooker](../MILESTONE_20_COOKER/PLAN.md) · [M22 Simulation Scale](../MILESTONE_22_SIMULATION_SCALE/PLAN.md) · [M23-05 Prefab Variants](../MILESTONE_23_MATERIAL_GRAPH_TOOLING/PLAN.md).

---

## 1. Product Outcome

AxleEngine graduates from a graphics-first prototype into a cohesive, game-ready core engine where:
1. Gameplay scripts are **100% pure C++ and ImGui-free** (removing `ScriptableEntity::OnImGuiRender()` and pushing HUD data/events strictly through `UIDataContext` + Canvas2D).
2. Composite Actors are built ergonomically atop EnTT `Entity` hierarchies and `.axle` Prefabs (`SetActive`/`Visible`, `Layers`, multi-tags, multi-script components, physics collision/trigger callbacks, Input Action Maps, and controller `Possess`/`Unpossess`).
3. Cameras operate across **3 complete layers**: full Perspective/Orthographic + priority + multi-view `CameraComponent`, Jolt physics `SpringArmComponent` + trauma shake + smooth `CameraDirector` blending, and **UE5-style Editor Camera UX** (Frustum gizmo, PiP Preview, Pilot Camera, `F` Focus, `Alt+LMB` Orbit, Scroll Fly Speed).

---

## 2. Execution Checkpoints

| Checkpoint | Requirements | Scope & Verification Gate |
| --- | --- | --- |
| **M25-A1 · Entity State, Layers & Tags** | `M25-01`, `M25-02` | `EntityStateComponent` (`Enabled`/`Visible`/`HiddenInGame`/`EditorOnly` hierarchical propagation), `LayerComponent` + `GameplayTagComponent`, `Scene` query APIs, serialization, clone/Play-Stop parity, and `SceneData` boundary checks. |
| **M25-A2 · Multi-Script & Physics Events** | `M25-03`, `M25-04`, `M25-05` | `NativeScriptStackComponent` multi-script storage + per-slot `AXLE_SCRIPT_FIELDS` + hot-reload preservation, Jolt contact/trigger dispatch (`OnCollision*`/`OnTrigger*`) in `PostStepSync`, and `PrefabInstanceComponent` anchor for `M23-05`. |
| **M25-B1 · Script ImGui Decoupling (`OnImGuiRender` Removal)** | `M25-06`, `M25-07` | Remove `ScriptableEntity::OnImGuiRender()`, `Scene::OnImGuiRender()`, `EditorLayer` dispatch, and legacy ImGui HUD fallback in `RacingHUD.hpp`; bump `AXLE_SCRIPT_ABI_VERSION`, clean `Axle_SetImGuiContext` & `Test_ProjectScriptBoundary`, and expose `SetUI`/`RegisterUIAction` Canvas2D bridge. |
| **M25-B2 · Gameplay Input Actions & Possession** | `M25-08` | `InputActionMap` (named actions & 2D axes isolated from `M19` Canvas UI focus) and `PlayerControllerComponent` (`Possess`/`Unpossess`) routing seamlessly across Play/Stop and Runtime. |
| **M25-C1 · CameraComponent & Projection Parity** | `M25-09` | Perspective/Orthographic mode, `OrthoSize`, `Priority`, `CullingMask`, `AspectMode`, `ViewportRect`, `TargetTexture`, per-camera Post-Process overrides, `PerspectiveCamera::SetWorldTransform` Roll preservation, and `SceneExtraction` aspect resolution. |
| **M25-C2 · SpringArm, Shake & CameraDirector Blend** | `M25-10` | Engine-owned `SpringArmComponent` (Jolt sweep probe + lag), `CameraFollowComponent`, `CameraShakeComponent`, `CameraDirector` priority sorting + smooth Slerp/FOV blending + TAA `CameraCut` control + multi-view dispatch. |
| **M25-C3 · UE5-Style Editor Camera UX** | `M25-11` | Camera Icon + Frustum Wireframe gizmo, Edit-mode PiP Preview inset, Pilot Selected Camera mode, Frame Selected (`F`), `Alt+LMB` Orbit, and Scroll Fly-Speed Floating HUD integration. |
| **M25-D1 · Lifecycle Polish & Integrated Acceptance** | `M25-12`, `M25-13` | `SceneCommandBuffer`-safe spawn/destroy helpers, `AudioListener` sync, zero-ImGui runtime/gameplay boundary audit, Debug/Release CPU + D3D12/Vulkan/OpenGL GPU verification, and consolidated Codex review. |

`A1–A2` implement Phase 54.1; `B1–B2` implement Phase 54.2; `C1–C3` implement Phase 54.3; `D1` closes Phase 54.4.

---

## 3. Atomic Requirement Checklist

### Phase 54.1: Actor and Gameplay Core

- [ ] **M25-01 · Entity Activation, Visibility & Propagation (`A1`).** Implement `EntityStateComponent` (`EnabledSelf`, `EnabledInHierarchy`, `VisibleSelf`, `VisibleInHierarchy`, `HiddenInGame`, `EditorOnly`) with deterministic reparent propagation, `.axlescene`/`.axle` serialization, `Scene::Copy` fidelity, `SceneExtraction` filtering, Jolt body activation/sleep sync, `OnEnable`/`OnDisable` callbacks, and `EntityInspector` header/toggle integration.
- [ ] **M25-02 · Layers & Multi-Tag Query System (`A1`).** Decouple `TagComponent` (display Name) from `LayerComponent` (0..31 project-named layer + 32-bit mask) and `GameplayTagComponent` (multi-tag container); add `Scene::FindEntitiesByTag`, `Scene::FindEntitiesInLayer`, and Physics/Render layer mask integration.
- [ ] **M25-03 · Multi-Script Stack & Hot-Reload Preservation (`A2`).** Support attaching multiple `ScriptableEntity` behaviors per Entity via `NativeScriptStackComponent` (`UUID SlotID`, per-slot `Enabled` checkbox, per-slot `AXLE_SCRIPT_FIELDS`, backward-compatible single `NativeScriptComponent` load migration, and hot-reload shadow-DLL state round-trip without losing field values).
- [ ] **M25-04 · Physics Collision & Trigger Dispatch (`A2`).** Hook Jolt `ContactAdded`/`Persisted`/`Removed` listeners safely during worker physics step, buffer entity-pair contact records, and dispatch `OnCollisionEnter/Stay/Exit` and `OnTriggerEnter/Stay/Exit` on the owner thread during `FramePhase::PostStepSync`.
- [ ] **M25-05 · Assembly-to-Prefab Identity Anchor (`A2`).** Persist `PrefabInstanceComponent` (`SourceAssetPath`, `SourceUUID`, `InstanceNodeUUID`) on `.axle` instantiation and duplication so `M23-05 Prefab variants` can build typed overrides and revert-to-base without scene schema breakage.

### Phase 54.2: Scripting Purity, Canvas2D Bridge and Input

- [ ] **M25-06 · Remove `OnImGuiRender()` from `ScriptableEntity` & ABI Cleanup (`B1`).** Remove `virtual void OnImGuiRender() {}` from `ScriptableEntity.hpp`, `Scene::OnImGuiRender()` from `Scene.hpp`/`.cpp`, Play-mode dispatch from `EditorLayer.cpp`, and fallback ImGui HUD drawing from `RacingHUD.hpp`; bump `AXLE_SCRIPT_ABI_VERSION` (`4 -> 5`) in `ScriptModule.hpp`, strip/retire `Axle_SetImGuiContext` cleanly across `ScriptsModule.cpp`, `ScriptHotReloadManager.cpp`, and `Test_ProjectScriptBoundary.cpp`, and assert zero `<imgui.h>` includes in `Engine/Scene/` and game scripts.
- [ ] **M25-07 · Ergonomic Script <-> Canvas2D UI Bridge (`B1`).** Add cached typed `SetUI(...)` helpers and `RegisterUIAction(...)`/`UnregisterUIAction(...)` event bindings on `ScriptableEntity` tied deterministically to `UIDataContext` / `UIDocument` with automatic `OnDestroy()` cleanup and hot-reload re-attachment.
- [ ] **M25-08 · Gameplay Input Actions & Controller Possession (`B2`).** Add named Input Actions/Axes (`InputActionMap`) isolated from `M19` Canvas2D UI focus and `PlayerControllerComponent` (`Possess`/`Unpossess`) driving `CharacterControllerComponent` or plugin pawns seamlessly across Play/Stop and `Runtime`.

### Phase 54.3: Complete 3-Layer Camera System

- [ ] **M25-09 · Full `CameraComponent`, Roll Preservation & Multi-View Extraction (`C1`).** Expand `CameraComponent` with `Perspective`/`Orthographic` mode, `OrthoSize`, `Priority`, `AspectMode`, `CullingMask`, `ViewportRect`, `TargetTexturePath`, and optional Post-Process overrides; preserve Roll in `PerspectiveCamera::SetWorldTransform` and resolve aspect cleanly in `SceneExtraction`.
- [ ] **M25-10 · Engine `SpringArmComponent`, Shake & `CameraDirector` (`C2`).** Implement Jolt-swept `SpringArmComponent` (boom length, socket/target offset, sphere probe, lag), `CameraFollowComponent`, trauma-driven `CameraShakeComponent`, and `CameraDirector` (priority arbitration, smooth Position/`glm::slerp`/FOV blending, accurate `CameraCut` signaling for TAA, secondary `ViewportRect`/`TargetTexture` view submission, and `AudioListener` tracking).
- [ ] **M25-11 · Editor Frustum Gizmo, PiP Preview, Pilot & Navigation (`C3`).** Render Camera icons + Frustum wireframes for scene cameras in `Scene` viewport, add collapsible bottom-right PiP Preview inset on selecting a Camera entity, implement Pilot Selected Camera ("Look Through") with clean Eject, plus `F` Focus/Frame Selected, `Alt+LMB` Orbit, and Scroll-wheel Fly Speed synced to Floating Viewport HUD.

### Phase 54.4: System Lifecycle Polish and Integrated Acceptance

- [ ] **M25-12 · Scene Spawning & Audio/Runtime Parity Polish (`D1`).** Add `SceneCommandBuffer`-safe runtime `SpawnEntity`/`InstantiatePrefab`/`DestroyDeferred` ergonomics on `ScriptableEntity`/`Scene`, validate `AudioListenerComponent` vs `CameraDirector` synchronization, and verify zero-ImGui `AxleRuntime` HUD + Camera execution.
- [ ] **M25-13 · Integrated Verification & Consolidated Review (`D1`).** Pass `check_architecture.py`, build & run Debug/Release CPU lifecycle/boundary/blend tests (including script ABI and `Zero ImGui` boundary tests), execute D3D12/Vulkan/OpenGL GPU verification + Editor `--capture-plan` screenshots covering Frustum/PiP/Pilot/Blend/Split-view & multi-script gameplay actor fixture, and archive consolidated Codex review evidence under `docs/reviews/`.

---

## 4. Evidence & Release Gate

1. **Architecture & UI Boundary Guard:** Zero upward includes/links (`SceneData` stays independent of Physics, Renderer, and ImGui) and zero `<imgui.h>` leakage inside `Engine/Scene/` or gameplay script templates verified via `python scripts/check_architecture.py` and boundary unit tests.
2. **Backend Parity:** All camera rendering routes (Perspective/Ortho, secondary `ViewportRect`, `TargetTexture`, PiP, Frustum overlay) and Canvas2D gameplay HUD passes verified on D3D12, Vulkan 1.3 (zero validation errors), and maintained OpenGL 4.5 compatibility.
3. **Standalone System Boundary:** This milestone does not automatically trigger implementation; work begins only per explicit user authorization and checkpoint release recorded in `docs/agents/CODEX_GEMINI_EXCHANGE.json`.
