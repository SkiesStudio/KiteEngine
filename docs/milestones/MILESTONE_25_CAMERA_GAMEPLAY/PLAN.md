# Milestone 25 — Camera System & Actor Gameplay Framework Plan

**Status** — Proposed (Standalone Gameplay Foundation track; individual checkpoints release strictly per explicit user instruction).

**Phase 54** — Actor & Gameplay Core (54.1), Camera Core & Blend Director (54.2), Editor Camera UX & Integrated Acceptance (54.3).

**Architecture** — [Camera & Actor Subsystem Boundaries](ARCHITECTURE.md) · [Full Technical Specification](../../design/CAMERA_AND_ACTOR_ARCHITECTURE.md).

**Cross-References** — [M17 Animation Sockets](../MILESTONE_17_ANIMATION/PLAN.md) · [M19 Canvas2D Input](../MILESTONE_19_CANVAS2D/PLAN.md) · [M20 Cooker](../MILESTONE_20_COOKER/PLAN.md) · [M22 Simulation Scale](../MILESTONE_22_SIMULATION_SCALE/PLAN.md) · [M23-05 Prefab Variants](../MILESTONE_23_MATERIAL_GRAPH_TOOLING/PLAN.md).

---

## 1. Product Outcome

A developer building a 3D/2D game in AxleEngine can:
1. Compose composite Actors cleanly from EnTT `Entity` hierarchies and `.axle` Prefab instances (`SetActive`/`Visible`, `Layers`, multi-tags, multi-script components, collision/trigger callbacks, and controller possession).
2. Configure Perspective or Orthographic cameras with priority arbitration, smooth position/rotation/FOV blending (`CameraDirector`), Jolt collision-aware `SpringArmComponent`, trauma shake, culling masks, per-camera post-process overrides, and secondary `ViewportRect` / `RenderTarget` feeds.
3. Author scenes directly inside the UE5 Slate Obsidian Editor using **Camera Frustum wireframes**, **PiP Camera Preview**, **Pilot Camera**, **Frame Selected (`F`)**, **`Alt+LMB` Orbit**, and **Mouse-Wheel Fly Speed**.

---

## 2. Execution Checkpoints

| Checkpoint | Requirements | Scope & Verification Gate |
| --- | --- | --- |
| **M25-A1 · Entity State, Layers & Tags** | `M25-01`, `M25-02` | `EntityStateComponent` (`Enabled`/`Visible`/`HiddenInGame`/`EditorOnly` hierarchical propagation), `LayerComponent` + `GameplayTagComponent`, `Scene` query APIs, serialization, clone/Play-Stop parity, and `SceneData` boundary checks. |
| **M25-A2 · Multi-Script & Physics Events** | `M25-03`, `M25-04` | `NativeScriptStackComponent` multi-script storage + per-slot `AXLE_SCRIPT_FIELDS` + hot-reload preservation, plus Jolt contact/trigger queue dispatch (`OnCollision*`/`OnTrigger*`) in `FramePhase::PostStepSync`. |
| **M25-A3 · Possession, Input Actions & Prefab Base** | `M25-05`, `M25-06` | `InputActionMap` (actions & 2D axes), `PlayerControllerComponent` `Possess`/`Unpossess` routing, and `PrefabInstanceComponent` identity linkage prepared for `M23-05`. |
| **M25-B1 · CameraComponent & Projection Parity** | `M25-07` | Perspective/Orthographic mode, `OrthoSize`, `Priority`, `CullingMask`, `AspectMode`, `ViewportRect`, `TargetTexture`, per-camera Post-Process overrides, `PerspectiveCamera::SetWorldTransform` Roll preservation, and `SceneExtraction` aspect resolution. |
| **M25-B2 · SpringArm, Shake & CameraDirector Blend** | `M25-08` | Engine-owned `SpringArmComponent` (Jolt sweep probe + lag), `CameraFollowComponent`, `CameraShakeComponent`, `CameraDirector` priority sorting + smooth Slerp/FOV transitions + TAA `CameraCut` control + multi-view dispatch. |
| **M25-B3 · UE5-Style Editor Camera UX** | `M25-09` | Camera Icon + Frustum Wireframe gizmo, Edit-mode PiP Preview inset, Pilot Selected Camera mode, Frame Selected (`F`), `Alt+LMB` Orbit, and Scroll Fly-Speed Floating HUD integration. |
| **M25-C1 · Integrated Product Acceptance** | `M25-10` | Debug/Release CPU unit suites, strict D3D12/Vulkan + OpenGL captures exercising multi-camera blend/PiP/Frustum/Pilot + gameplay actor fixture, `check_architecture.py`, and consolidated Codex review. |

`A1–A3` implement Phase 54.1; `B1–B2` implement Phase 54.2; `B3` and `C1` close Phase 54.3.

---

## 3. Atomic Requirement Checklist

### Phase 54.1: Actor and Gameplay Core

- [ ] **M25-01 · Entity Activation, Visibility & Propagation (`A1`).** Implement `EntityStateComponent` (`EnabledSelf`, `EnabledInHierarchy`, `VisibleSelf`, `VisibleInHierarchy`, `HiddenInGame`, `EditorOnly`) with deterministic reparent propagation, `.axlescene`/`.axle` serialization, `Scene::Copy` fidelity, `SceneExtraction` filtering, Jolt body activation/sleep sync, `OnEnable`/`OnDisable` callbacks, and `EntityInspector` header/toggle integration.
- [ ] **M25-02 · Layers & Multi-Tag Query System (`A1`).** Decouple `TagComponent` (display Name) from `LayerComponent` (0..31 project-named layer + 32-bit mask) and `GameplayTagComponent` (multi-tag container); add `Scene::FindEntitiesByTag`, `Scene::FindEntitiesInLayer`, and Physics/Render layer mask integration.
- [ ] **M25-03 · Multi-Script Stack & Hot-Reload Preservation (`A2`).** Support attaching multiple `ScriptableEntity` behaviors per Entity via `NativeScriptStackComponent` (`UUID SlotID`, per-slot `Enabled` checkbox, per-slot `AXLE_SCRIPT_FIELDS`, backward-compatible single `NativeScriptComponent` load migration, and hot-reload shadow-DLL state round-trip without losing field values).
- [ ] **M25-04 · Physics Collision & Trigger Dispatch (`A2`).** Hook Jolt `ContactAdded`/`Persisted`/`Removed` listeners safely during worker physics step, buffer entity-pair contact records, and dispatch `OnCollisionEnter/Stay/Exit` and `OnTriggerEnter/Stay/Exit` on the owner thread during `FramePhase::PostStepSync`.
- [ ] **M25-05 · Gameplay Input Actions & Controller Possession (`A3`).** Add named Input Actions/Axes (`InputActionMap`) isolated from `M19` Canvas2D UI focus and `PlayerControllerComponent` (`Possess`/`Unpossess`) driving `CharacterControllerComponent` or plugin pawns seamlessly across Play/Stop and `Runtime`.
- [ ] **M25-06 · Assembly-to-Prefab Identity Anchor (`A3`).** Persist `PrefabInstanceComponent` (`SourceAssetPath`, `SourceUUID`, `InstanceNodeUUID`) on `.axle` instantiation and duplication so `M23-05 Prefab variants` can build typed overrides and revert-to-base without scene schema breakage.

### Phase 54.2: Complete Camera Core, Rig & Blend Director

- [ ] **M25-07 · Full `CameraComponent`, Roll Preservation & Multi-View Extraction (`B1`).** Expand `CameraComponent` with `Perspective`/`Orthographic` mode, `OrthoSize`, `Priority`, `AspectMode`, `CullingMask`, `ViewportRect`, `TargetTexturePath`, and optional Post-Process overrides; preserve Roll in `PerspectiveCamera::SetWorldTransform` and resolve aspect cleanly in `SceneExtraction`.
- [ ] **M25-08 · Engine `SpringArmComponent`, Shake & `CameraDirector` (`B2`).** Implement Jolt-swept `SpringArmComponent` (boom length, socket/target offset, sphere probe, lag), `CameraFollowComponent`, trauma-driven `CameraShakeComponent`, and `CameraDirector` (priority arbitration, smooth Position/`glm::slerp`/FOV blending, accurate `CameraCut` signaling for TAA, secondary `ViewportRect`/`TargetTexture` view submission, and `AudioListener` tracking).

### Phase 54.3: UE5-Style Editor Camera UX & Final Acceptance

- [ ] **M25-09 · Editor Frustum Gizmo, PiP Preview, Pilot & Navigation (`B3`).** Render Camera icons + Frustum wireframes for scene cameras in `Scene` viewport, add collapsible bottom-right PiP Preview inset on selecting a Camera entity, implement Pilot Selected Camera ("Look Through") with clean Eject, plus `F` Focus/Frame Selected, `Alt+LMB` Orbit, and Scroll-wheel Fly Speed synced to Floating Viewport HUD.
- [ ] **M25-10 · Integrated Verification & Consolidated Review (`C1`).** Pass `check_architecture.py`, build & run Debug/Release CPU lifecycle/blend tests, execute D3D12/Vulkan/OpenGL GPU verification + Editor `--capture-plan` screenshots covering Frustum/PiP/Pilot/Blend/Split-view & multi-script gameplay actor tests, and archive consolidated Codex review evidence under `docs/reviews/`.

---

## 4. Evidence & Release Gate

1. **Architecture Guard:** Zero upward includes/links (`SceneData` stays independent of Physics, Renderer, and ImGui) verified via `python scripts/check_architecture.py`.
2. **Backend Parity:** All camera rendering routes (Perspective/Ortho, secondary `ViewportRect`, `TargetTexture`, PiP, Frustum overlay) verified on D3D12, Vulkan 1.3 (zero validation errors), and maintained OpenGL 4.5 compatibility.
3. **Standalone Gameplay Boundary:** This milestone does not automatically trigger implementation; work begins only per explicit user authorization and checkpoint release recorded in `docs/agents/CODEX_GEMINI_EXCHANGE.json`.
