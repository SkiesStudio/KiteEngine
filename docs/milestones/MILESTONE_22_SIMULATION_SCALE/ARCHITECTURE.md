# Milestone 22 — Simulation Scale and Logic LOD Architecture

[Execution plan and verification gates](PLAN.md)

## 1. Scope and Ownership

M22 scales CPU work in dense scenes while preserving fixed-tick gameplay,
contact, and event contracts. A significance tier expresses priority. Each
system owns whether its work may run less often or suspend. A pawn can retain
full-rate motor, collider, and gameplay events while its decision-making and
presentation pose use separate cadences.

| Owner | Responsibility |
|---|---|
| `SimulationClock` and `SimulationDriver` | Accumulate time, admit fixed steps, supply per-tick input snapshots, and emit discontinuity epochs on fixed-dt changes or resets. |
| `Engine/Scene` | Own monotonic `FixedTickContext`, interest points, sparse spatial grid, due-bucket scheduler, wake transitions, sparse presentation history, and committed decisions. Own mutable ECS access and deterministic ordering. |
| `Engine/SceneData` | Carry authored data (`SimulationPolicyComponent` via Level-0 `SceneComponentCodec`), `O(1)` UUID-to-entity lookup, dirty-tracked transform/hierarchy state, and shared hierarchy/enablement semantics. Only authored policy enters scene/prefab codecs, Undo/Redo, and cooker linting. |
| `Engine/Physics` | Own Jolt stepping, native sleep, `BodyActivationListener` active/just-slept tracking, body lifetime (`IsBodyAlive` vs `IsBodyInSimulation`), and contacts. Scene resolves entity policy and issues body commands at phase boundaries. |
| `Engine/Animation` and `SceneAnimationSystem` | Evaluate pose programs, maintain ancestor-closed Bone LOD retained sets with full-palette ancestor fallback, and publish authoritative outputs and shared presentation pose/palette cache entries. |
| Presentation / `Engine/SceneRendering` after C23-00 | Consume committed samples, shared presentation pose/palette cache, camera view, and presentation quality. Extract immutable `RenderWorld` and dispatch views. |
| `PluginServices` | Publish size/version-negotiated, read-only copies of committed decisions via `PluginHostApi::get_service`. |

The M22 core takes CPU values and supports headless replay without a graphics
device.

**Pre-`M23-A0` (`C23-00`) one-way isolation rule.** Today `Axle::Scene` still
hosts rendering and `CameraDirector::SubmitViews` ahead of
[M23-A0 / C23-00](../MILESTONE_23_GEOMETRY_VISIBILITY/PLAN.md#phase-520--scene--scenerendering-module-separation).
M22 may execute before `C23-00` without blocking on the link-time split,
provided all new M22 simulation headers and translation units in `Engine/Scene`
and `Engine/SceneData` **never** include `RenderService.hpp`,
`RHISceneRenderer.hpp`, `SceneExtraction.hpp`, `RHIMeshRegistry.hpp`,
`SceneRenderBridge.hpp`, or `RuntimeRenderTargetRegistry.hpp`. Presentation
consumers (`SceneExtraction.cpp`) read committed M22 state through narrow
read-only APIs on `Scene` and `SceneAnimationSystem` so `M23-A0` can lift
`SceneExtraction` into `Engine/SceneRendering` cleanly.

**Subsystem boundaries and non-goals.**
- `SceneVFXSystem` continues to use `EntityStateComponent` and M20's
  `OffscreenPolicy` (GPU simulation & culling).
- `SceneAudioBridge` continues to use `EntityStateComponent`.
- M22 dormancy never mutates `EntityStateComponent`, never triggers
  `ScriptableEntity::OnDisable()` / `OnEnable()`, and never destroys runtime
  VFX or Audio handles.

### 1.1 Pre-Scale `O(N)` Hot-Path Prerequisites (`C22-00`)

Before staggered scheduling or spatial indexing can deliver `O(moving + relevant + due)`
steady-state scaling, the following verified `O(N)` / `O(N log N)` bottlenecks in
the post-M21 baseline must be eliminated in `C22-00` (and `C22-09.1` for extraction):

1. **`SceneData::GetEntityByUUID` linear scan (`Engine/SceneData/src/SceneData.cpp`):**
   Currently scans `m_Registry.view<IDComponent>()` per lookup, turning loops
   such as `DispatchContactEvents`, `UpdatePlayerControllers`, `ResolveBoneSockets`,
   and `PropagateEntityState` into `O(E * N)`. Replace with an `O(1)`
   `UUID -> entt::entity` map maintained across `CreateEntityWithUUID`,
   `DestroyEntityData`, `ClearData`, and `Copy`.
2. **Redundant full-scene transform rebuilds & linear `BodyID` lookup (`Engine/Scene/src/ScenePhysicsBridge.cpp`, `Engine/Scene/src/Scene.cpp`):**
   `SynchronizeTransforms` currently calls `UpdateWorldTransforms()`, walks
   the full `TransformComponent` forest, and calls `UpdateWorldTransformsParallel(64)`,
   after which `Scene::ExecutePostStepSyncPhase` immediately calls
   `UpdateWorldTransformsParallel(64)` again (5–7 full-scene traversals per
   frame across phases). `FindEntityByBodyID` also scans `view<RigidBody3D>()`.
   Deduplicate redundant transform passes and maintain an `O(1)`
   `BodyID -> entt::entity` map on `Scene` / bridge state.
3. **`SceneScriptBridge` double `CollectOrderedSlots` gather-and-sort (`Engine/Scene/src/SceneScriptBridge.cpp`):**
   `OnUpdate`, `OnFixedUpdate`, and `OnLateUpdate` each invoke
   `EnsureRuntimeSlotsInitialized` (which gathers and `std::sort`s all
   `ScriptStackComponent` slots across the registry) and then invoke
   `CollectOrderedSlots` a second time for dispatch (up to 6 full `O(N log N)`
   sorts per frame). Maintain indexed ordered slot tables across Frame, Fixed,
   and Late phases with dirty/pending-initialization tracking so steady-state
   dispatch touches only active/due slots.
4. **`SceneExtraction` double skeletal sampling (`Engine/Scene/src/SceneExtraction.cpp`, resolved in `C22-09.1`):**
   For each `SkeletalMeshComponent + AnimatorComponent` entity,
   `resolvePresentationEntityWorld` invokes `SamplePresentationPose` and
   discards the pose/matrices, then `ExtractInternal` invokes
   `SamplePresentationPose` a second time and also recomputes `PrevTickPose` FK
   and packed matrices on every view extraction. Replace with the shared
   presentation pose/palette cache in `C22-09.1`.

## 2. Tick Identity and Execution

```mermaid
flowchart TB
    host["Runtime / Editor Play / Headless"] --> clock["SimulationDriver and SimulationClock"]
    subgraph sim["Engine/Scene · fixed tick N"]
        tick["1. Open tick N · latch input, commands, and discontinuity epoch"]
        policy["2. Update spatial candidates · evaluate significance"]
        due["3. Select required work and due opt-in tasks"]
        controls["4. FixedControls · wake, scripts, character and pre-physics pose"]
        physics["5. Jolt Step · fixed dt"]
        sync["6. PostStepSync · awake transform sync and contact events"]
        anim["7. AnimationVFX · pose, sockets, markers and root motion for N+1"]
        commit["8. Commit tick state, sparse history, and presentation samples"]
        tick --> policy --> due --> controls --> physics --> sync --> anim --> commit
    end
    clock --> tick
    commit --> plugins["Plugin SDK · read-only decisions"]
    subgraph view["Presentation · per frame"]
        camera["CameraDirector · pose and view"] --> extract["SceneExtraction · sample transforms and cached poses"]
        extract --> world["Immutable RenderWorld"] --> dispatch["SceneViewDispatcher and Renderer"]
    end
    commit -->|"Committed transforms and poses"| extract
```

- **Unified fixed-tick entry & monotonic `FixedTickContext`:** `Scene::ExecuteFixedTickInternal(Timestep fixedDt, PhysicsScene* physicsScene, bool stepPhysics)`
  is the single fixed-step core backing both `ExecuteFixedTick` (`stepPhysics = true`)
  and the legacy external-physics compatibility entry `OnUpdateRuntime` (`stepPhysics = false`,
  preserving caller physics ownership without double-stepping). It allocates one
  monotonic `FixedTickContext` (`TickIndex`, `FixedDt`, `SessionGeneration`,
  `DiscontinuityEpoch`) at tick entry—fixing the baseline defect where
  [`SceneAnimationSystem`](../../../Engine/Scene/src/SceneAnimationSystem.cpp)
  incremented `NextFixedTickIndex()` at `AnimationVFX`, leaving
  `PreparePrePhysicsTargetPoses` in `FixedControls` reading `N - 1`.
- Track admitted steps in
  [`SimulationClock::Advance`](../../../Engine/Scene/src/SimulationClock.cpp)
  separately from entered and completed ticks. Pause and presentation-only calls
  consume no IDs. Single step consumes one. Restart starts a new simulation
  session (`SessionGeneration++`) and invalidates scheduled work, published
  results, and cached history. Fixed-timestep changes or clock resets bump the
  discontinuity epoch so schedules and presentation history rebuild cleanly.
- **Boundary command latching:** Apply tick-admitted commands through
  `SceneCommandBuffer` at the documented tick/post-step boundaries. Latch
  committed state plus due command effects before significance evaluation, and
  freeze eligibility for that dispatch. Apply wake transitions before physics and
  publish post-step position changes for the next tick. Commands submitted after
  a boundary use the next applicable boundary. Preserve existing same-tick
  contact and marker delivery.
- **ABI-safe context access & root-motion contract:**
  - Expose `GetActiveFixedTickContext()` and `GetLastCommittedTickId()` on
    `ScriptableEntity` as **non-virtual** helpers, preserving the vtable layout
    and `AXLE_SCRIPT_ABI_VERSION == 5`. Native extensions and plugins query
    committed tick state via versioned host services (`SDK::Version == 1`).
  - M19 root motion written in tick `N` is consumed at most once during
    `FixedControls` of tick `N + 1` only when
    `PendingRootMotion.SourceTick == currentTick - 1` and
    `PendingRootMotion.AnimatorGeneration` matches the live animator; clear
    pending root motion immediately on discontinuities, dormancy, or mismatch.
  - Authoritative replay inputs enter at fixed-tick boundaries; frame-driven
    gameplay mutations in a replay fixture must be recorded in its tick command
    trace.

## 3. Significance and Scheduling

Gameplay observers are pawn positions and explicit gameplay interest points
(not `CameraDirector` render cameras). Latch observers at the fixed-tick
boundary. Resolve multiple observers by nearest distance, subject to explicit
gameplay priority and dependencies. Pin required work to full rate. Use separate
enter/exit hysteresis margins and a minimum residence duration where appropriate.
When no gameplay observers or policy data are present, default to full rate.
Camera pose, screen-space size, and frustum drive **presentation** quality only;
a camera cut changes presentation eligibility without altering gameplay work.

The following defaults apply to **eligible** work at a 60 Hz fixed step:

| Tier | Distance before hysteresis | Interval | Effective rate |
|---|---:|---:|---:|
| Full | Under 20 m, or pinned | 1 tick | 60 Hz |
| Near | 20 m to under 100 m | 2 ticks | 30 Hz |
| Far | 100 m to under 250 m | 30 ticks | 2 Hz |
| Dormant | At least 250 m, if suspendable | No recurring dispatch | Event-driven wake |

Policies store intervals in ticks; thresholds and cadences are benchmark-tunable.
Work ineligible for suspension remains in its last eligible cadence or at full
rate per its policy.

- **Authored Policy vs. Transient Runtime State (M21 Codec Contract):**
  - **Authored policy** lives in an `Engine/SceneData` component (e.g.,
    `SimulationPolicyComponent` with opt-in flags, tier overrides, suspendability,
    max deferral ticks, and interest-point tags) registered with Level-0
    `SceneComponentCodec`. Because it uses the unified codec, `.axlescene`,
    nested `.axleasset` Prefab Variants (`3-ID` deltas), zero-disk
    `SceneTransactionHistory` Undo/Redo, and `Engine/Cooker` linter/pruning
    work automatically with zero custom special-casing.
  - **Transient runtime state** (resolved tier, current interval, next due tick,
    last executed tick, phase offset, wake flags, spatial cell handle, and
    telemetry) lives strictly in `Engine/Scene` runtime storage and is never
    serialized, cloned into prefabs, or recorded in Undo transactions.
- **Deterministic Staggered Scheduler & Script Hot-Reload Safety:**
  - Existing `OnFixedUpdate` / `OnUpdate` / `OnLateUpdate` callbacks run at
    full rate by default unless the entity/slot opts into staggered scheduling.
    Opt-in tasks declare eligibility, dependencies (collisions, gameplay
    sockets), elapsed-tick semantics, maximum deferral, and promotion rules. A
    script may keep cheap motor/input logic at full rate while registering an
    expensive AI decision callback as a scheduled task via non-virtual
    `ScriptableEntity` helpers (preserving ABI v5).
  - Store the absolute next due tick per task in Scene-owned due buckets or an
    ordered due queue. Hash the stable entity UUID to spread initial phase
    deterministically. Preserve `(ExecutionOrder, EntityUUID, SlotID)` at script
    dispatch, using stable task keys for other subsystems. Requeue once on
    completion or tier transition and validate entity/slot/session generation
    before invocation.
  - **Mandatory Hot-Reload & Teardown Barrier:** Every script-registered
    scheduled task carries its owner `SlotID` / `EntityUUID`.
    `SceneScriptBridge::OnPreScriptReload` (before `FreeLibrary`),
    `SceneScriptBridge::TeardownEntityScript`, `OnRuntimeStop`, and slot/entity
    disable must purge all owned scheduled tasks immediately, matching the
    pre-`FreeLibrary` safety barrier enforced for `UIDataContext` and
    `SceneEventBus`.
  - **Reentrancy Safety:** Mutations to scheduled tasks or policies during
    `SceneData::IterationScope` dispatch queue into a deferred/generation-safe
    mutation list so due-bucket iteration never suffers iterator invalidation.
- **Budget & Deadline Guarantees:** Schedule required work and expired deadlines
  first. A deterministic work-count budget can defer only eligible elastic work,
  with stable tie-breaking, recorded lateness, and bounded `MaxDeferralTicks`.
  Elastic work past its deadline executes even during a burst.

## 4. Spatial Index, Dormancy and Physics

Use a sparse Scene-owned 3D grid keyed by signed `glm::ivec3` cell coordinates
(64 m cubic cells by default, tunable against query radius, entity density, and
boundary churn). Track per-entity cell membership and maintain a flat packed
cell-entity table. Query intersecting cells and filter exact radius/bounds,
sorting results stably when they feed simulation. Frustum queries combine a
bounded cell query with an exact bounds test for presentation consumers.

**Tracked Transform Writes & Incremental Hierarchy Propagation (`C22-04`):**
`TransformComponent` exposes public fields (`Translation`, `Rotation`, `Scale`)
in EnTT, so raw member writes emit no ECS update signals. To achieve genuine
`O(moving)` spatial and transform maintenance without hidden `O(N)` scans:
1. Introduce a dirty-tracked transform write path on `SceneData`
   (`MarkTransformDirty(entt::entity)`, `SetLocalTransform`, and a
   `HierarchyDirty` flag toggled on `SetParent`, spawn, destroy, or structural
   hierarchy edits).
2. Migrate all engine hot-path transform writers onto tracked writes:
   `ScenePhysicsBridge::SynchronizeTransforms`, `SceneCharacterBridge`,
   `SceneAnimationSystem::ResolveBoneSockets`, `CameraRigSystem`,
   `PluginServices::SetTransform`, and pilot AI scripts.
3. Upgrade `ParallelECS::UpdateWorldTransforms`
   ([`ParallelECS.hpp`](../../../Engine/SceneData/include/Axle/ParallelECS.hpp))
   from a full-scene `view<TransformComponent>()` scan + unconditional cycle
   check to **incremental dirty-subtree propagation**: run Floyd cycle detection
   and `Children` list rebuilds *only* when `HierarchyDirty` is set; otherwise
   propagate world matrices and emit spatial-grid move updates strictly for
   dirty roots/subtrees.
4. Keep any full-scene transform reconciliation fallback **disabled on the
   steady-state hot path** (exposed only as an explicit opt-in compatibility or
   audit mode whose invocations and scan counts are recorded in telemetry).
   Evaluating moving + due + boundary-crossing interest candidates replaces
   broad population scans; cross-scene entity moves or clear/reload invalidate
   old spatial membership immediately.

```mermaid
stateDiagram-v2
    [*] --> FullRate
    FullRate --> Throttled: Opt-in work leaves the priority region
    Throttled --> FullRate: Promotion or protected interaction
    Throttled --> Dormant: Suspend criteria satisfied
    Dormant --> WakeQueued: Proximity, teleport or explicit command
    WakeQueued --> FullRate: Apply wake at the tick boundary
```

- **Dormancy Composition (`C22-05`):** Compose runtime dormancy with
  `EntityStateComponent::EnabledInHierarchy` and runtime enablement filters.
  Dormancy alters scheduler/subsystem eligibility only; it **never** mutates
  `EntityStateComponent` and **never** fires `OnDisable()`/`OnEnable()`. Keep
  dormant entities indexed in the wake grid so swept observer motion, teleports,
  or explicit wake commands coalesce cleanly and reject stale generations or
  authored-disabled entities at the tick boundary.
- **Jolt Physics Fast Paths & Safe Detachment (`C22-07`):**
  - Keep `JPH::PhysicsSystem::Update` at the fixed timestep; native Jolt sleep
    keeps participating bodies queryable in the broadphase.
  - **Split `IsBodyAlive` vs. `IsBodyInSimulation`:** Currently
    [`PhysicsScene::IsBodyValid`](../../../Engine/Physics/src/PhysicsScene.cpp#L416-L420)
    returns `bi.IsAdded(bodyID)`, which blocks `SetBodyPositionAndRotation` and
    `SetLinearVelocity` on detached bodies and forces
    [`ScenePhysicsBridge::SyncEntityState`](../../../Engine/Scene/src/ScenePhysicsBridge.cpp#L262-L263)
    to `AddBody` at a stale position before moving it. Split
    `IsBodyAlive(BodyID)` (exists in Jolt `BodyManager`) from
    `IsBodyInSimulation(BodyID)` (`IsAdded`) so wake restoration prepares
    transform and velocity on the detached body *before* `AddBody`, then
    applies queued impulses once before the Jolt step. Define explicit failure
    handling so failed restoration never publishes an active body or silently
    drops queued impulses.
  - **Awake + Just-Deactivated Sync via `BodyActivationListener`:** Register a
    `JPH::BodyActivationListener` on `JPH::PhysicsSystem` (matching the pattern
    of [`PhysicsContactCollector`](../../../Engine/Physics/include/Axle/PhysicsContactCollector.hpp))
    to capture `justDeactivatedBodies` during `PhysicsScene::Step()`.
    `ScenePhysicsBridge::SynchronizeTransforms` iterates only
    `ActiveBodies ∪ JustDeactivatedBodies` using an `O(1)` `BodyID -> entt::entity`
    map, guaranteeing the final resting pose on sleep while avoiding sleeping
    and static body scans. Handle kinematic/parent/external pose edits and
    `PhysicsContactCollector` synthetic `Exit`/re-`Enter` transitions on detach
    and re-attach cleanly.
  - Kinematic proxies for dormant/far actors are opt-in only with explicit
    interaction semantics and measured benefit over native Jolt sleep.

## 5. Presentation, Animation URO and Bone LOD

**Sparse Transform History (`C22-06`).** Do **not** embed `PrevTransform` inside
`TransformComponent` (which would bloat memory and cache footprints for static
entities). Maintain tick-stamped previous/current presentation samples with a
continuity epoch in a sparse Scene-owned side-table or opt-in history component
allocated only for dynamic/throttled entities requiring interpolation. Use the
frame alpha to locate presentation time on the fixed timeline and compute the
interpolation fraction over the actual sample interval (linear translation/scale
and shortest-path quaternion slerp; bounded delay bracket for sparse routes;
nearest sample when no valid pair exists). Reset history on teleport, reparent,
wake, rebind, or cadence/timebase discontinuities. Extraction writes derived
world transforms into `RenderWorld` without mutating authoritative ECS
transforms; attachments resolve against the same sampled parent and pose, and
each view tracks its own last-presented transform for velocity.

**Animation URO (`C22-09.1`).** Keep the
[M19 two-gate contract](../MILESTONE_19_ANIMATION/ARCHITECTURE.md#4-simulation-physics-and-presentation)
for pre-physics consumers and post-physics gameplay outputs. Keep timeline
advancement, events/markers, root motion, gameplay curves, and authoritative
socket results on their required ticks. Decimate only eligible presentation pose
evaluation, FK, and skinning palette generation.
- Fix the `SceneExtraction` double-sampling defect where
  `resolvePresentationEntityWorld` and skeletal extraction each call
  `SamplePresentationPose` for the same entity and recompute `PrevTickPose`
  matrices per view.
- Add a shared presentation pose & packed-palette cache keyed by
  `(Entity, SceneInstance, AnimatorGeneration, Rig, LOD, ContinuityEpoch, SampleTick/Alpha)`
  so multi-view, shadow pass, and `BoneSocketComponent` attachment queries reuse
  the same sampled pose and `RenderPackedBoneMatrix3x4` palette within a frame.
- Separate root/world transform cadence from local animation cadence; pose
  workers consume immutable inputs and the Scene owner commits still-valid
  results in canonical entity order.

**Bone LOD (`C22-09.2`).**
[`AnimationPose::ComputePackedSkinningMatrices`](../../../Engine/Animation/src/AnimationPose.cpp#L322-L344)
currently resizes `outPacked` to `activeBoneCount`. Because M22 runs ahead of
M23 skeletal mesh LOD remapping, GPU vertex buffers on existing M19 meshes still
reference full-skeleton `JointIndices` (`0 .. boneCount - 1`), and topological
sorting alone does not guarantee important joints occupy a contiguous prefix.
Truncating the GPU palette would cause out-of-bounds skinning reads. Therefore:
1. Build an **ancestor-closed retained bone bitset/order** per LOD level that
   always preserves root, IK chains, and required socket joints, plus a
   **nearest-retained-ancestor fallback table** for pruned bones.
2. Pose VM ops and FK evaluate **only** retained bones (skipping pruned joints).
3. When building the full-length GPU skinning palette (`boneCount` entries),
   populate each pruned bone `j` cheaply from its nearest retained ancestor `a`
   (rigidly via `Global[a] * BindOffset(a -> j) * InverseBind[j]` or direct
   ancestor skinning matrix copy when bind offsets match), preserving full
   palette bounds across D3D12, Vulkan, and OpenGL, conservative bounds, picking,
   shadows, and valid previous-frame motion history across LOD transitions.
   Compact prefix truncation (`ActiveBoneCount`) activates only when a mesh is
   explicitly verified to remap vertex influences (e.g., M23 skeletal LODs).
4. Validate current and previous LOD/layout compatibility together before
   marking velocity/motion history valid. M22 owns skeletal pose and bone
   selection; M23 owns geometry LOD and meshlets.

## 6. Plugin Query Service (`C22-08`)

Expose committed M22 decisions to native plugins without changing
`SDK::ComponentType::Update` or breaking `SDK::Version == 1`:
- Register a new read-only size/version-negotiated service ID via
  `PluginHostApi::get_service(user, service_id, minimum_size)`
  ([`PluginABI.hpp`](../../../Engine/PluginSDK/include/Axle/PluginABI.hpp)).
- Queries take `SDK::EntityRef { Scene, Entity }` and return a pure POD value
  struct containing effective `SignificanceTier`, activity/dormancy state,
  override/fallback reason code, committed `TickIndex`, and an explicit status
  code (`Ok`, `StaleEntity`, `SceneMismatchOrReloaded`, `InactiveScope`,
  `UnsupportedVersion`, `WrongThread`).
- Never expose raw internal pointers, EnTT handles, or mutable scheduler state
  across the plugin ABI boundary.

See the baseline [Scene extraction](../../../Engine/Scene/src/SceneExtraction.cpp),
[Jolt wrapper](../../../Engine/Physics/src/PhysicsScene.cpp),
[contact collector](../../../Engine/Physics/include/Axle/PhysicsContactCollector.hpp),
and [skinning shader](../../../Engine/Resources/Shaders/SkinningCommon.hlsli).
