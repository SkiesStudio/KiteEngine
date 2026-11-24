# Milestone 25 — Core Gameplay & System Completion Architecture

**Status** — Proposed target for **Phase 54** (Standalone Core Gameplay & System Completion track; may be released independently by checkpoint once explicitly authorized). [Execution and acceptance](PLAN.md).

**Primary Specification** — [`CAMERA_AND_ACTOR_ARCHITECTURE.md`](../../design/CAMERA_AND_ACTOR_ARCHITECTURE.md).

---

## 1. Boundary, Ownership & Decoupling Policy

Milestone 25 consolidates essential core-system completions across AxleEngine's ECS (`SceneData`), Scene runtime bridges (`Engine/Scene`), Scripting ABI (`ScriptableEntity` / Canvas2D separation), Physics queries (`Engine/Physics`), Camera math (`Engine/Renderer`), and Viewport authoring tools (`Engine/UI`, `Editor`) without rewriting the EnTT foundation or breaking downward layering.

| Layer / Module | Owns in M25 | Must Exclude |
| --- | --- | --- |
| `Engine/Core` (`L0`) | Curve evaluation helpers (`CameraBlendCurve`), math utilities | Scene, Physics, Input, RHI, ImGui |
| `Engine/Platform` (`L1`) | `InputActionMap` (named Actions & Axes, focus-suppression handshake with `M19`) | ECS, Physics, Renderer |
| `Engine/SceneData` (`L3`) | Pure CPU data & propagation: `EntityStateComponent`, `LayerComponent`, `GameplayTagComponent`, `PrefabInstanceComponent`, serialized slot records, `SceneCommandBuffer` mutation safety | Jolt headers, NRI/OpenGL/Renderer, ImGui |
| `Engine/Physics` (`L3`) | `PhysicsScene::SphereCast` / `Raycast` layer-filtered sweeps and thread-safe contact/trigger queue collection | `SceneData`, `Renderer`, `ScriptableEntity` |
| `Engine/Renderer` (`L3`) | `PerspectiveCamera` Roll-preserving `SetWorldTransform`, aspect-aware `SceneExtraction`, Frustum wireframe debug geometry, per-camera `ViewRequest` overrides (`ViewportRect`, `TargetTexture`, `CullingMask`) | Gameplay rig state, `SpringArm`, scripting |
| `Engine/Scene` (`L4`) | `NativeScriptStackComponent` lifecycle, ImGui-free `ScriptableEntity` + bumped `AXLE_SCRIPT_ABI_VERSION`, `UIDataContext` / UI Action script bridge, `OnEnable`/`OnDisable` & `OnCollision*`/`OnTrigger*` dispatch, `PlayerControllerComponent`, `SpringArmComponent` physics solver, `CameraDirector` priority/blend evaluation | Any `<imgui.h>` dependency, Dear ImGui calls, Editor gizmos/PiP chrome |
| `Engine/UI` & `Editor` (`L4`/`L7`) | `EntityState`/`Layer`/`GameplayTag`/`Multi-Script` Inspector cards, Camera Frustum wireframe, Viewport PiP Preview overlay, Pilot Camera mode, `F` Focus, `Alt+Orbit`, Scroll Fly Speed HUD; removal of `m_Scene->OnImGuiRender()` Play dispatch | ImGui context injection into shipping gameplay scripts |

---

## 2. Cross-Milestone Integration Contracts

1. **Superseding M07 Prototype Scripts & Archived Script/Canvas Draft:**
   - Legacy [`Tests/Fixtures/Assets/scripts/ThirdPersonCamera.hpp`](../../../Tests/Fixtures/Assets/scripts/ThirdPersonCamera.hpp) remains sample reference until `M25-10` promotes engine-owned `SpringArmComponent` + `CameraFollowComponent`.
   - Archived [`SCRIPTING_AND_CANVAS_ARCHITECTURE_PLAN.md`](../../archive/design/deferred/SCRIPTING_AND_CANVAS_ARCHITECTURE_PLAN.md) (`SC-01..SC-04` removing `ScriptableEntity::OnImGuiRender()` and bridging `UIDataContext`) is promoted into `M25-06` and `M25-07`.
2. **Zero-ImGui Shipping Runtime Alignment:** Removing `OnImGuiRender()` from `ScriptableEntity` ensures gameplay scripts never depend on Dear ImGui and author all runtime HUDs declaratively via Canvas2D (`UIDocument` / `UIDataContext`), matching `AxleRuntime`'s ImGui-free architecture.
3. **Skeletal Socket Alignment ([M17](../MILESTONE_17_ANIMATION/ARCHITECTURE.md)):** `SpringArmComponent`, `CameraComponent`, and `PrefabInstance` attachments evaluate after `FramePhase::AnimationVFX` in `FramePhase::LatePresentation` so cameras and props attached to `BoneSocketComponent` read final posed world matrices in the same frame.
4. **UI vs. Gameplay Input Arbitration ([M19](../MILESTONE_19_CANVAS2D/ARCHITECTURE.md)):** `M25-07` UI Action registration and `M25-08` `InputActionMap` align on focus suppression so clicking Canvas2D HUD buttons never triggers scene actions or rotates the camera.
5. **Cooker & EditorOnly Stripping ([M20](../MILESTONE_20_COOKER/ARCHITECTURE.md)):** Entities flagged `EntityStateComponent::EditorOnly == true` are excluded or stripped during `M20` shipping `.axlepak` packaging and dependency reachability traversal.
6. **Simulation Scale & Dormancy ([M22](../MILESTONE_22_SIMULATION_SCALE/ARCHITECTURE.md)):** `EntityStateComponent::EnabledInHierarchy` composes cleanly with `M22` `DormantTag` / significance throttling (`Enabled == false` supersedes staggered ticking and hibernates physics bodies deterministically).
7. **Prefab Variant Continuity ([M23-05](../MILESTONE_23_MATERIAL_GRAPH_TOOLING/ARCHITECTURE.md#2-scene-tools)):** `PrefabInstanceComponent` (`M25-05`) provides the baseline `SourceUUID` + `InstanceNodeUUID` identity anchor onto which `M23-05` adds full typed override diff trees, revert-to-base UI, and nested prefab variant authoring.

---

## 3. Lifecycle Synchronization Diagram

```mermaid
sequenceDiagram
    participant SD as SceneData / Hierarchy
    participant PH as PhysicsScene (Jolt)
    participant SB as SceneScriptBridge (Zero-ImGui)
    participant UI as UIDataContext / Canvas2D
    participant CD as CameraDirector
    participant RS as RenderService

    SD->>SD: Propagate EnabledInHierarchy & VisibleInHierarchy
    SB->>SD: FixedControls (InputActionMap -> PlayerController -> Pawn)
    SB->>PH: PhysicsStep (Collect Contacts/Triggers + Enable/Sleep sync)
    PH-->>SB: PostStepSync Contact/Trigger Queue (BodyID -> Entity)
    SB->>UI: FrameScripts (OnUpdate -> SetUI / Receive UI Actions)
    Note over CD,PH: FramePhase::LatePresentation
    CD->>PH: SpringArm SphereCast (CollisionMask vs LayerComponent)
    CD->>CD: Evaluate CameraFollow + CameraShake + Priority Blend (Slerp/FOV)
    CD->>RS: Submit Main ViewRequest (CameraCut only on hard cuts) + Secondary Views + Canvas2D
```
