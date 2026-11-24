# Milestone 25 — Camera System & Actor Gameplay Framework Architecture

**Status** — Proposed target for **Phase 54** (Standalone Gameplay Foundation track; may be released independently by checkpoint once explicitly authorized). [Execution and acceptance](PLAN.md).

**Primary Specification** — [`CAMERA_AND_ACTOR_ARCHITECTURE.md`](../../design/CAMERA_AND_ACTOR_ARCHITECTURE.md).

---

## 1. Boundary, Ownership & Decoupling Policy

Milestone 25 evolves AxleEngine's existing EnTT ECS (`SceneData`), Scene runtime bridges (`Engine/Scene`), Physics queries (`Engine/Physics`), Camera math (`Engine/Renderer`), and Viewport authoring tools (`Engine/UI`, `Editor`) into a complete Camera and Actor/Gameplay framework without rewriting the core ECS architecture or breaking downward layering.

| Layer / Module | Owns in M25 | Must Exclude |
| --- | --- | --- |
| `Engine/Core` (`L0`) | Curve evaluation helpers (`CameraBlendCurve`), math utilities | Scene, Physics, Input, RHI, ImGui |
| `Engine/Platform` (`L1`) | `InputActionMap` (named Actions & Axes, focus-suppression handshake with `M19`) | ECS, Physics, Renderer |
| `Engine/SceneData` (`L3`) | Pure CPU data & propagation: `EntityStateComponent`, `LayerComponent`, `GameplayTagComponent`, `PrefabInstanceComponent`, serialized slot records, `SceneCommandBuffer` mutation safety | Jolt headers, NRI/OpenGL/Renderer, ImGui |
| `Engine/Physics` (`L3`) | `PhysicsScene::SphereCast` / `Raycast` layer-filtered sweeps and thread-safe contact/trigger queue collection | `SceneData`, `Renderer`, `ScriptableEntity` |
| `Engine/Renderer` (`L3`) | `PerspectiveCamera` Roll-preserving `SetWorldTransform`, aspect-aware `SceneExtraction`, Frustum wireframe debug geometry, per-camera `ViewRequest` overrides (`ViewportRect`, `TargetTexture`, `CullingMask`) | Gameplay rig state, `SpringArm`, scripting |
| `Engine/Scene` (`L4`) | `NativeScriptStackComponent` lifecycle, `OnEnable`/`OnDisable` & `OnCollision*`/`OnTrigger*` dispatch, `PlayerControllerComponent` possession routing, `SpringArmComponent` physics solver, `CameraDirector` priority/blend evaluation | Editor Dear ImGui gizmos/PiP chrome |
| `Engine/UI` & `Editor` (`L4`/`L7`) | `EntityState`/`Layer`/`GameplayTag`/`Multi-Script` Inspector cards, Camera Frustum wireframe, Viewport PiP Preview overlay, Pilot Camera mode, `F` Focus, `Alt+Orbit`, Scroll Fly Speed HUD | Duplicate runtime camera simulation state |

---

## 2. Cross-Milestone Integration Contracts

1. **Superseding M07 Prototype Scripts:** The historical sample script [`Tests/Fixtures/Assets/scripts/ThirdPersonCamera.hpp`](../../../Tests/Fixtures/Assets/scripts/ThirdPersonCamera.hpp) (recorded under [M07 Phase 30](../MILESTONE_07_TERRAIN_SPLINES_ANIMATION/PLAN.md)) remains test/sample reference only until `M25-B2` promotes `SpringArmComponent` + `CameraFollowComponent` into Engine-owned components.
2. **Skeletal Socket Alignment ([M17](../MILESTONE_17_ANIMATION/ARCHITECTURE.md)):** `SpringArmComponent`, `CameraComponent`, and `PrefabInstance` attachments evaluate after `FramePhase::AnimationVFX` in `FramePhase::LatePresentation` so cameras and props attached to `BoneSocketComponent` read final posed world matrices in the same frame.
3. **UI vs. Gameplay Input Arbitration ([M19](../MILESTONE_19_CANVAS2D/ARCHITECTURE.md)):** When in-game Canvas2D captures pointer/keyboard focus, `InputActionMap` respects `M19` focus suppression so clicking HUD controls does not fire weapon actions or rotate camera look.
4. **Cooker & EditorOnly Stripping ([M20](../MILESTONE_20_COOKER/ARCHITECTURE.md)):** Entities flagged `EntityStateComponent::EditorOnly == true` are excluded or stripped during `M20` shipping `.axlepak` packaging and dependency reachability traversal.
5. **Simulation Scale & Dormancy ([M22](../MILESTONE_22_SIMULATION_SCALE/ARCHITECTURE.md)):** `EntityStateComponent::EnabledInHierarchy` composes cleanly with `M22` `DormantTag` / significance throttling (`Enabled == false` supersedes staggered ticking and hibernates physics bodies deterministically).
6. **Prefab Variant Continuity ([M23-05](../MILESTONE_23_MATERIAL_GRAPH_TOOLING/ARCHITECTURE.md#2-scene-tools)):** `PrefabInstanceComponent` provides the baseline `SourceUUID` + `InstanceNodeUUID` identity anchor onto which `M23-05` adds full typed override diff trees, revert-to-base UI, and nested prefab variant authoring.

---

## 3. Lifecycle Synchronization Diagram

```mermaid
sequenceDiagram
    participant SD as SceneData / Hierarchy
    participant PH as PhysicsScene (Jolt)
    participant SB as SceneScriptBridge
    participant CD as CameraDirector
    participant RS as RenderService

    SD->>SD: Propagate EnabledInHierarchy & VisibleInHierarchy
    SB->>SD: FixedControls (InputActionMap -> PlayerController -> Pawn)
    SB->>PH: PhysicsStep (Collect Contacts/Triggers + Enable/Sleep sync)
    PH-->>SB: PostStepSync Contact/Trigger Queue (BodyID -> Entity)
    SB->>SB: FrameScripts (OnUpdate + Deferred Spawn/Destroy via SceneCommandBuffer)
    Note over CD,PH: FramePhase::LatePresentation
    CD->>PH: SpringArm SphereCast (CollisionMask vs LayerComponent)
    CD->>CD: Evaluate CameraFollow + CameraShake + Priority Blend (Slerp/FOV)
    CD->>RS: Submit Main ViewRequest (CameraCut only on hard cuts) + Secondary Views
```
