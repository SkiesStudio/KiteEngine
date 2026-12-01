# Milestone 22 — Simulation Scale & Logic LOD Plan

**Completed & Self-Reviewed (All 18 Checkpoints `M22-A0.1`..`M22-E1.2` Verified).** See [M22 Scale Scorecard](../../reviews/M22_SCALE_SCORECARD.md) and [M22 Closure Report](../../reviews/M22_CLOSURE_REPORT.md).
**Execution Structure** — **5 Release Waves / 8 Batches / 18 Atomic Checkpoints (`M22-A0.1` → `M22-E1.2`)** across Phases `51.0`–`51.4`.

The source baseline is KiteEngine post-M21 (`63287583` / `ca689dc4`), with
Scene fixed-tick execution, EnTT, Jolt, M17 entity state/camera/EventBus,
M19 animation bytecode VM, M20 VFX indirect baseline, and M21 unified
`SceneComponentCodec`, Prefab Variants, `SceneTransactionHistory`, and `Engine/Cooker`.

Related contracts are [M22 Architecture](ARCHITECTURE.md) ·
[M17 Core Systems](../MILESTONE_17_CORE_SYSTEMS/PLAN.md) ·
[M19 tick, pose and palette contract](../MILESTONE_19_ANIMATION/ARCHITECTURE.md) ·
[M21 unified codecs & cooker](../MILESTONE_21_COOKER/ARCHITECTURE.md).

**Coordination with `M23-A0 / C23-00`:** M22 exercises the fixed-tick path
without initializing a GPU or window and can execute ahead of M23 without
waiting on [M23-A0 / C23-00](../MILESTONE_23_GEOMETRY_VISIBILITY/PLAN.md#phase-520--scene--scenerendering-module-separation).
All new M22 simulation files in `Engine/Scene` and `Engine/SceneData` must obey
[M22's one-way isolation rule](ARCHITECTURE.md#1-scope-and-ownership) (zero
`SceneRendering` / GPU-pass includes) so `M23-A0` remains a clean mechanical
extraction if scheduled before or after M22.

M22 hands off to [M23 dense-scene benchmarks](../MILESTONE_23_GEOMETRY_VISIBILITY/PLAN.md)
and [M26 performance rollout](../MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md).

## 1. Executive Summary

Reduce the CPU cost of dense scenes to `O(moving + relevant + due)` by:
1. Removing existing `O(N)` / `O(N log N)` full-scene bottlenecks in UUID lookup,
   transform propagation, physics sync, and script slot sorting (`C22-00` -> `M22-A0.1`–`A0.2`),
2. Establishing a single monotonic `FixedTickContext` across all fixed-tick
   callers (`C22-01` -> `M22-A1.1`),
3. Adding tracked transform writes, incremental dirty-subtree propagation, and a
   Scene-owned sparse 3D spatial grid (`C22-04` -> `M22-B1.1`–`B1.2`),
4. Driving opt-in staggered scheduling and significance tiers from gameplay
   observers with full M21 codec/prefab/undo/hot-reload compatibility
   (`C22-02`, `C22-03` -> `M22-B2.1`–`B2.4`),
5. Adding generation-safe spatial dormancy and Jolt awake/just-slept fast paths
   (`C22-05`, `C22-07` -> `M22-C1.1`–`C1.3`),
6. Delivering sparse presentation interpolation, shared Animation URO pose/palette
   caching, safe ancestor-closed Bone LOD, and the read-only Plugin SDK query
   service (`C22-06`, `C22-09.1`, `C22-09.2`, `C22-08` -> `M22-D1.1`–`D2.1`), and
7. Archiving the 4-scenario dense-scene scorecard, determinism matrix, and
   consolidated requirement-to-evidence closure (`M22-E1.1`–`E1.2`).

Start with a representative opt-in AI pilot workload in Wave 2 (`M22-B2.4`). Prove
steady-state CPU scales with the moving, relevant, and due sets across growing
scenes before enabling dormancy, physics fast paths, and URO. Existing gameplay
runs at full rate by default.

## 2. Completed Work Packages

- **M22-A0.1:** Scene UUID and rigid-body ID hash indexes cover creation,
  attachment, removal, copy, and clear. The post-step bridge applies body
  poses during a single parent-first transform propagation. The watchdog-
  guarded gate passed 13 CTest suites in Debug and 13 in Release, including
  architecture boundary and forbidden-edge checks, SceneData, Scene codecs,
  prefab variants, runtime phases, and physics regressions. Local logs:
  `build/m22-a01-Debug-gate-test.log` and `build/m22-a01-Release-gate-test.log`.
- **M22-A0.2:** Frame, fixed, and late callbacks reuse indexed script order
  and active-slot snapshots. A metadata check at each phase detects direct
  edits supported by the v5 script ABI. Regression tests assert zero order
  rebuilds for stable slots and check live insertion and disablement. Both
  fixed-tick entry points share the same phase sequence. The external physics
  path retains caller-owned stepping. Five targeted CTest suites and the
  full `KiteTests` executable passed in Debug and Release. Local logs:
  `build/m22-a02-{Debug,Release}-gate-test.log` and
  `build/m22-a02-{Debug,Release}-full-final.log`.
- **M22-A1.1:** The shared fixed entry publishes one active tick identity and
  commits it after the final phase. Clock admission is exposed separately from
  Scene execution. Session restart and timebase discontinuities invalidate
  root-motion and animation history. Native script helpers preserve ABI v5.
  Eleven focused suites and full `KiteTests` passed in Debug and Release. See
  the [CPU baseline](../../reviews/M22_A1_1_CPU_BASELINE.md) for capture data
  and reproduction commands.
- **M22-B1.1:** SceneData propagates dirty subtrees and validates hierarchy
  topology on structural edits. Physics, character controllers, animation
  sockets, camera rigs, component codecs, and the Plugin SDK use tracked
  writes. An explicit reconciliation mode covers raw registry writes and
  reports its scan count. Architecture checks and 19 CTest suites passed in
  Debug and Release. The 512-entity reference fixture measured Release p50
  PostStepSync at 25.2 µs (A1.1 recorded 53.0 µs). Local logs:
  `build/m22-b11-{Debug,Release}-test.log` and
  `build/m22-b11-{Debug,Release}-baseline.log`.
- **M22-B1.2:** Scene publishes transform deltas and lifecycle changes to its
  sparse 64 m grid. Radius queries return UUID-ordered center matches.
  Frustum queries accept a world-space enclosing box and inward planes and
  filter supplied AABBs. Scene entities use point bounds at their committed
  transform until a bounds provider supplies volume bounds. The brute-force
  oracle covers signed coordinates, movement, reparenting, copy, destruction,
  spawn, and clear. Architecture checks and 12 CTest suites passed in Debug
  and Release. Local logs: `build/m22-b12-{Debug,Release}-gate-test.log`.
- **M22-B2.1:** The authored `SimulationPolicyComponent` uses the Level-0
  property codec and is editable in the Entity Inspector. Scene and prefab
  round-trips, variant overrides, undo/redo, and headless Cooker preservation
  and linting passed. The Debug and Release gates each passed eight suites.
  Local logs: `build/m22-b21-{Debug,Release}-final-test.log`.
- **M22-B2.2:** `SceneSignificance` latches pawn and authored interest-point
  observers at fixed-tick boundaries and evaluates nearest-observer Full,
  Near, Far, and Dormant tiers. Authored overrides, protected animation/socket
  work, missing-observer full-rate fallback, enter/exit hysteresis, residence
  ticks, and camera-cut independence are covered by the shared runtime suite.
  Debug and Release focused gates passed, and architecture checks remained
  green. Local logs: `build/m22-b22-{Debug,Release}-retry-test.log`.
- **M22-B2.3 (Hardened):** `SceneScheduler` stores owner-keyed tasks in
  ordered `NextDueTick` buckets (`std::map<uint64_t, ...>`) with UUID-hashed
  initial phase, tier-driven effective intervals, deterministic work-count
  budget + bounded `MaxDeferralTicks`, elapsed-tick callback deltas, and
  reentrancy-safe deferred mutations. `ScriptableEntity` exposes non-virtual
  registration (carrying actual `ScriptSlot::ExecutionOrder`) and cancellation
  helpers. Runtime stop, slot disablement, entity teardown, and pre-DLL-reload
  barriers purge callbacks before script instances or modules are released.
- **M22-B2.4 (Hardened):** The pilot AI fixture registers tasks across all
  `N` entities (`500 -> 5,000 -> 10,000`) against an all-near full-rate control,
  proving `O(moving + relevant + due)` scaling, identical dispatch hashes,
  bounded lateness, and zero audit scans.
- **M22-C1.1 (Hardened):** Dormant policies update `m_DormantEntities` and
  `SceneScheduler` eligibility incrementally (`O(Delta)`) on `CommitTick`
  without per-tick policy scans, suppressing script phase and scheduled
  dispatch while preserving `EntityStateComponent`, VFX/audio ownership, and
  `OnDisable`/`OnEnable` stability. Explicit wake requests, swept observer
  motion (`QuerySegmentRadius`), and observer proximity apply at the fixed-tick
  boundary and re-evaluate cleanly on subsequent ticks.
- **M22-C1.2 (Hardened):** Jolt body lifetime distinguishes allocated bodies
  (`IsBodyAlive`) from broad-phase membership (`IsBodyInSimulation`). Detached
  bodies safely accept `SetBodyPositionAndRotation` (guarding `IsAdded`
  activation), `SetLinearVelocity`, and `SetAngularVelocity` before `AddBody` in
  `SyncEntityState`. An activation listener publishes just-deactivated bodies so
  `SynchronizeTransforms` captures the final resting pose on sleep and skips
  sleeping/static bodies in steady state.
- **M22-C1.3:** Opt-in physics detachment (`AllowPhysicsDetachment`), pre-attach
  finite transform/velocity validation with failure diagnostics (`PendingPhysicsAttachRetry`),
  queued linear impulses cleared on `DestroyBody` and applied once pre-step,
  synthetic `Exit` / re-`Enter` contact transitions across dormancy, `PhysicsSyncStats`,
  and the 250-body mass-wake spike fixture passed in Debug and Release.
- **M22-D1.1:** `SceneTransformHistory` maintains sparse tick-stamped TRS pairs
  exclusively for entities moving during fixed ticks (zero bytes on static props).
  `SceneExtraction` evaluates linear translation/scale, shortest-path quaternion
  slerp, parent-attachment composition, and bounded multi-tick delay brackets
  without mutating authoritative ECS transforms, and snaps cleanly across
  teleports, reparenting, dormancy wakes, cadence jumps, and `FixedDt` changes.
- **M22-D1.2:** Animation URO skips pose/FK ops on throttled non-protected
  ticks via `SampleActiveCurvesOnly` while preserving exact M19 markers,
  transitions, root motion, float curves, and full-rate `BoneSocketComponent`
  targets. `SceneAnimationSystem::GetOrSamplePresentationPose` caches sampled
  poses and packed palettes per scene, eliminating `SceneExtraction`'s double
  sampling and per-view `PrevTickPose` recomputation.
- **M22-D1.3:** `BoneLODPlan` (`Skeleton::BuildBoneLODPlan` /
  `BuildPrefixBoneLODPlan`) enforces ancestor-closed retained joint sets
  preserving root, Foot IK chains, active `BoneSocketComponent` targets, and
  explicit `RequiredBoneNames`. `CompiledControllerProgram`, `AnimationClip`,
  `AnimationPose`, and `SceneAnimationSystem` evaluate Pose VM and FK strictly
  on retained bones while populating pruned entries in the full-length GPU
  palette via nearest-retained-ancestor fallback (activating compact prefix
  truncation only for M23 remapped meshes) and invalidating motion history on
  LOD layout changes across D3D12, Vulkan, and OpenGL compatibility paths.
- **M22-D2.1:** Registered `SDK::SimulationScaleServiceId = 3` and pure POD
  types (`SimulationScaleStatus`, `SimulationTier`, `SimulationActivityState`,
  `SimulationTierReason`, `SimulationScaleQueryResult`,
  `SimulationScaleService`) in `Engine/PluginSDK/include/Kite/PluginSDK.hpp`
  preserving `SDK::Version == 1` and existing v1 ABI. `PluginServices.cpp`
  serves size/version-negotiated read-only queries validating
  `InvalidArgument`, `UnsupportedVersion`, `WrongThread`, `InactiveScope`,
  `SceneMismatchOrReloaded`, `StaleEntity`, and `Ok` with exact `CommittedTick`,
  verified via real compiled plugin DLLs in Debug and Release.
- **M22-E1.1:** Suspended dormant non-protected animators in
  `SceneAnimationSystem::ExecuteAnimationVFXPhase` (`ContinuityEpoch` / wake
  snap in `Scene::ApplySimulationDecision`), added `Tests/src/Test_M22ScaleScorecard.cpp`
  (`M22ScaleScorecardTests`), and archived Release/Debug results in
  [M22 Scale Scorecard](../../reviews/M22_SCALE_SCORECARD.md). On i5-13400
  (`4` WorkerThreads), Scenario A at `N=10,000` reduced Release fixed-tick p50
  **58.8x** (`7658.90 -> 130.30 µs`) with invariant active counts (`due=960`,
  `pose=240`, `physSync=136`, `audit=0`); Scenario B (`N=2,000`), Scenario C
  (`N=500`), Scenario D (`400` 1-tick wakes, `0` failed restores), multi-grouping
  determinism, overload/dt discontinuities, and Prefab round-trip all passed
  in Debug (`73.33s`) and Release (`3.09s`) `4/4` CTest gates.
- **M22-E1.2:** Audited all `11` requirements (`C22-00`..`C22-09.2`) against
  landed commits (`013c01dc`..`9fa37624`), pre-`M23-A0` one-way isolation
  (`IsolationMatches=0`), `KITE_SCRIPT_ABI_VERSION == 5`, `SDK::Version == 1`,
  and consolidated Release/Debug verification (`check_architecture.py` PASS
  across `804` files / `29` CMake files, `28` targets built, `24/24` CTest
  passed, `KiteTests.exe` 100% passed, and `KiteSkinnedRenderingTests.exe`
  passed across `dx12`, `vulkan`, and `gl` with `0` `[NRI Error]`). Archived
  closure evidence in [M22 Closure Report](../../reviews/M22_CLOSURE_REPORT.md)
  and synchronized [ROADMAP.md](../../../ROADMAP.md).
- **M22-E2.1 (`3b6d3174`):** Replaced steady-state registry-wide
  `ScriptStackComponent` scans in `SceneScriptBridge` with a maintained
  `NonDormantEntities` index (`0` steady-state full scans over dormant scripts,
  `0` allocations when unchanged, preserving `KITE_SCRIPT_ABI_VERSION == 5` and
  cross-DLL hot reload), extended `resolvePresentationEntityWorld` transform
  interpolation in `SceneExtraction` to Camera, Directional/Point/Spot/Rect
  lights, Reflection Probes, and Planar Reflectors, and added non-virtual
  `ScriptableEntity::NotifyTransformDiscontinuity()` / `TeleportLocal()`.
  Verified `check_architecture.py` PASS and `5/5` targeted CTest suites in
  Release (`1.57s`) and Debug (`15.18s`).
- **M22-E2.2:** Added camera-driven presentation URO & Bone LOD
  (`AnimationPresentationCameraHint` / `AnimationPresentationQualitySettings`
  published from `CameraDirector::Evaluate` and `EditorLayer`, opt-in via
  `AnimatorComponent::UseCameraPresentationLOD` / `SimulationPolicyComponent`),
  exposed `ActiveBoneCount`, `PresentationPoseIntervalTicks`,
  `UseCameraPresentationLOD`, and `RequiredBoneNames` in `SceneComponentCodecs`
  and `EntityInspector` (plus `NotifyScriptSlotMutated()` on Inspector/Codec
  script edits), and added global measured-window heap allocation counters,
  `ActiveDivergence=0` contact parity / dormant-exit / wake-reenter gate, and
  500-dormant-script zero-scan gate (`scans=0`, `bridgeAllocs=0`) in
  `Test_M22ScaleScorecard.cpp` & `Test_AnimationBatch4.cpp`. Verified
  `check_architecture.py` PASS, `IsolationMatches=0`, Release (`3.96s`) & Debug
  (`77.76s`) `10/10` CTest PASS, `KiteEditor` / `KiteRuntime` Release build PASS,
  and `KiteSkinnedRenderingTests` (`dx12`, `vulkan`, `gl` Release) PASS.

## 3. Checklist (Phase 51, formerly OPT-15)

Phase numbers identify scope; each item maps to its atomic `M22-*` execution
checkpoints in §4.

### Phase 51.0: Pre-Scale `O(N)` Hot-Path Prerequisites & Unified Tick Entry

- [x] **C22-00 — Eliminate Baseline `O(N)` Lookup, Transform & Script-Sort Bottlenecks (`M22-A0.1`, `M22-A0.2`).**
  Remove verified baseline bottlenecks before capturing scaling baselines:
  1. Add an `O(1)` `UUID -> entt::entity` index in `SceneData` maintained across
     entity creation, destruction, clear, and `Scene::Copy` / `SceneData::Copy`.
  2. Add an `O(1)` `BodyID -> entt::entity` lookup for `ScenePhysicsBridge` and
     remove redundant full-scene `UpdateWorldTransforms` calls in
     `SynchronizeTransforms` and `Scene::ExecutePostStepSyncPhase`.
  3. Refactor `SceneScriptBridge` (`EnsureRuntimeSlotsInitialized` and
     `OnUpdate` / `OnFixedUpdate` / `OnLateUpdate`) to maintain indexed,
     ordered script slot tables (`ExecutionOrder, EntityUUID, SlotID`) with
     dirty/pending-init tracking instead of gathering and `std::sort`ing all
     slots twice per phase.
  4. Unify `Scene::ExecuteFixedTick` (`stepPhysics = true`) and legacy external
     `Scene::OnUpdateRuntime` (`stepPhysics = false`) around one shared
     `Scene::ExecuteFixedTickInternal` implementation.
  **Pass when** existing unit/integration suites pass unchanged, `GetEntityByUUID`
  and `FindEntityByBodyID` are `O(1)`, script dispatch executes zero steady-state
  `std::sort`s when slot registration/order is unchanged, and each fixed tick
  performs at most one transform propagation per phase mutation boundary.

### Phase 51.1: Monotonic Tick Identity & Significance Policy

- [x] **C22-01 — Public Monotonic Tick Identity (`M22-A1.1`).**
  Allocate one monotonic `FixedTickContext` (`TickIndex`, `FixedDt`,
  `SessionGeneration`, `DiscontinuityEpoch`) at entry to
  `Scene::ExecuteFixedTickInternal` before `FixedControls`, eliminating the
  baseline `AnimationVFX`-late tick increment in `SceneAnimationSystem`. Route
  Runtime, Editor Play, single step, headless replay, and external-physics
  compatibility through this unified seam. Expose `GetActiveFixedTickContext()`
  and `GetLastCommittedTickId()` on `ScriptableEntity` via **non-virtual**
  helpers (keeping `KITE_SCRIPT_ABI_VERSION == 5`). Propagate clock/dt
  discontinuity epochs from `SimulationClock` / `SimulationDriver`. Enforce
  `PendingRootMotion.SourceTick == currentTick - 1` and `AnimatorGeneration`
  validation in `SceneCharacterBridge`. Capture the post-`C22-00` per-phase CPU
  baseline.
  **Pass when** tick ID ordering, admitted vs. executed steps, scene restarts,
  pause/single-step, fixed-dt change/reset discontinuities, external-physics
  parity, and root-motion `N -> N+1` handoff (including mismatch rejection) are
  verified by production-path tests.

- [x] **C22-02 — Significance Policy & Distance Tiers (`M22-B2.1`, `M22-B2.2`).**
  Define latched fixed-tick gameplay observers (pawns and explicit interest
  points—never `CameraDirector` cameras), four default tiers (`Full`, `Near`,
  `Far`, `Dormant`) with hysteresis and minimum residence time, full-rate
  overrides for protected work, and camera-driven presentation quality only.
  Separate **authored policy** (`SimulationPolicyComponent` in `Engine/SceneData`
  registered in Level-0 `SceneComponentCodec`) from **transient runtime
  decisions** (in `Engine/Scene`, never serialized, copied, or undone).
  **Pass when** multiple pawns, camera cuts, absent observers, hysteresis
  boundary crossings, protected work, `.kitescene` round-trips, Prefab Variant
  overrides, `SceneTransactionHistory` Undo/Redo, and `KiteCooker` lint checks
  all pass with deterministic results.

### Phase 51.2: Staggered Scheduling & Spatial Partitioning

- [x] **C22-04 — Tracked Transform Writes, Incremental Propagation & Sparse 3D Grid (`M22-B1.1`, `M22-B1.2`).**
  Add dirty-tracked transform write APIs (`MarkTransformDirty`,
  `SetLocalTransform`, `HierarchyDirty`) on `SceneData`, migrate all engine
  hot-path writers (`ScenePhysicsBridge`, `SceneCharacterBridge`,
  `ResolveBoneSockets`, `CameraRigSystem`, `PluginServices::SetTransform`, pilot
  AI scripts), and upgrade `ParallelECS::UpdateWorldTransforms` to incremental
  dirty-subtree propagation (running Floyd cycle detection and `Children`
  rebuilds only when `HierarchyDirty` is set). Keep any full-scene
  reconciliation fallback strictly **off** on the steady-state hot path (opt-in
  audit/compat mode only, counted in telemetry). Build a Scene-owned sparse 3D
  signed-cell grid (64 m default) supporting stable-ordered simulation radius
  queries and bounded presentation frustum queries updated from committed dirty
  transforms and lifecycle events.
  **Pass when** spatial queries agree with a brute-force oracle across movement,
  hierarchy reparenting, spawn/despawn, negative coordinates, and teleports;
  fallback audit scan count is `0` in the steady-state pilot; and dirty
  transform + spatial maintenance scales with `O(moving)` rather than `O(N)`.

- [x] **C22-03 — Deterministic Staggered Scheduler & Hot-Reload-Safe Script Tasks (`M22-B2.3`, `M22-B2.4`).**
  Schedule eligible opt-in tasks by absolute next due tick in Scene-owned due
  buckets with UUID-hashed initial phase, explicit elapsed-tick delta,
  `(ExecutionOrder, EntityUUID, SlotID)` script order, deterministic work budget,
  and bounded `MaxDeferralTicks`. Allow scripts to register staggered AI/decision
  tasks via non-virtual `ScriptableEntity` helpers (ABI v5) tagged by owner
  `SlotID`/`EntityUUID`. Enforce owner cleanup in
  `SceneScriptBridge::OnPreScriptReload` (pre-`FreeLibrary`),
  `TeardownEntityScript`, `OnRuntimeStop`, and disablement, plus deferred
  reentrancy-safe registration/cancellation during `IterationScope`. Remove any
  remaining steady-state full-slot scans across Frame, Fixed, and Late phases.
  **Pass when** repeat runs produce identical dispatch and event ordering,
  in-dispatch mutations and DLL hot-reloads leave zero dangling callbacks,
  clustered due bursts honor `MaxDeferralTicks`, and the pilot AI benchmark
  demonstrates constant-active-population scaling across growing scene sizes.

### Phase 51.3: Spatial Dormancy Bubble & Sparse Interpolation

- [x] **C22-05 — Spatial Dormancy Bubble & Wake-Up Protocol (`M22-C1.1`).**
  Suspend only eligible runtime tasks when Dormant. Compose strictly with
  `EntityStateComponent::EnabledInHierarchy` without mutating authored state
  and without firing `ScriptableEntity::OnDisable()`/`OnEnable()`. Keep dormant
  entities queryable in the wake grid; sweep fast observer motion and handle
  teleports or explicit wake commands with coalesced, generation-safe wake
  transitions at the tick boundary. Preserve `SceneVFXSystem` M20 `OffscreenPolicy`
  and `SceneAudioBridge` ownership boundaries (dormancy never destroys runtime
  VFX/Audio handles).
  **Pass when** disabled entities stay disabled, wake requests coalesce without
  stale-handle bugs, `OnDisable`/`OnEnable` do not spuriously fire on dormancy
  transitions, and dormant entities contribute zero scheduled callbacks while
  grid/wake maintenance costs are reported separately.

- [x] **C22-06 — Sparse Transform Interpolation (`M22-D1.1`).**
  Record tick-stamped previous/current presentation samples and continuity epochs
  in a **sparse Scene-owned side-table or opt-in component** (avoiding
  `TransformComponent` size bloat on static entities). Evaluate timeline
  interpolation (linear translation/scale, shortest-path quaternion slerp; bounded
  delay bracket for sparse routes; nearest-sample hold on missing pairs) in
  extraction without mutating authoritative ECS transforms. Reset history on
  teleport, reparent, wake, rebind, or fixed-dt/cadence discontinuities and
  share sampled parent/socket poses with attachments.
  **Pass when** sparse motion, mismatched sample cadences, parent changes, wake,
  and teleports are covered, static entities pay zero history memory overhead,
  and extraction preserves authoritative state.

### Phase 51.4: Physics Fast Paths, Plugin Query API & Animation URO / Bone LOD

- [x] **C22-07 — Jolt Physics Sleeping & Fast Paths (`M22-C1.2`, `M22-C1.3`).**
  Keep Jolt stepping at fixed timestep and retain native sleep. Split
  `PhysicsScene::IsBodyAlive(BodyID)` from `PhysicsScene::IsBodyInSimulation(BodyID)`
  so detached bodies can have restored transform and velocity prepared *before*
  `AddBody` on wake, fixing the current add-before-move ordering in
  `ScenePhysicsBridge::SyncEntityState`. Register a `JPH::BodyActivationListener`
  to collect `justDeactivatedBodies` during `PhysicsScene::Step()`, and update
  `ScenePhysicsBridge::SynchronizeTransforms` to sync only
  `ActiveBodies ∪ JustDeactivatedBodies` via the `O(1)` `BodyID` map. Define
  opt-in detachment contracts (queued impulses applied once, failure handling,
  and `PhysicsContactCollector` synthetic `Exit`/re-`Enter` semantics) and
  benchmark any optional kinematic proxy separately.
  **Pass when** floor support, triggers, queries, constraints, final sleep pose,
  contact exits/re-entries, impulse-before-step wake, and mass-wake fixtures
  pass with measured CPU savings over full-body sync.

- [x] **C22-08 — Read-Only Plugin Query Service (`M22-D2.1`).**
  Register a new size/version-negotiated read-only service ID
  (`SDK::SimulationScaleService`) via `PluginHostApi::get_service` (preserving
  `SDK::Version == 1` and existing `SDK::ComponentType::Update` ABI). Accept
  `SDK::EntityRef` and return a POD result carrying tier, activity/reason,
  committed tick, and explicit error status codes (`StaleEntity`,
  `SceneMismatchOrReloaded`, `InactiveScope`, `UnsupportedVersion`, `WrongThread`).
  **Pass when** the Plugin SDK fixture passes existing plugin compatibility,
  stale handles, scene reload, inactive scope, off-thread rejection, and
  committed-tick validation.

- [x] **C22-09.1 — Animation Update Rate Optimization (URO) & Shared Presentation Cache (`M22-D1.2`).**
  Keep M19 authoritative outputs (timeline advancement, events/markers, root
  motion, gameplay curves, authoritative sockets) on required ticks while
  decimating eligible presentation pose evaluation, FK, and skinning palette
  work. Eliminate the `SceneExtraction.cpp` double `SamplePresentationPose` and
  per-view `PrevTickPose` recomputation via a shared per-tick/per-frame
  presentation pose & packed-palette cache keyed by
  `(Entity, SceneInstance, AnimatorGeneration, Rig, LOD, ContinuityEpoch, SampleTick/Alpha)`.
  **Pass when** marker order, root motion, gameplay sockets, and curves match
  full-rate baseline, multi-view and shadow extraction reuse cached poses/palettes
  with zero duplicate sampling, and both pose-VM and extraction CPU times are
  measured.

- [x] **C22-09.2 — Ancestor-Closed Bone LOD & Full-Palette Safety (`M22-D1.3`).**
  Select an ancestor-closed retained bone set per LOD preserving root, IK, and
  required socket joints. Evaluate Pose VM and FK only on retained bones, and
  populate pruned entries in the full-length GPU skinning palette via a
  **nearest-retained-ancestor fallback table** so un-remapped M19/M22 skeletal
  vertex buffers never read out-of-bounds joint indices (activating compact prefix
  palette truncation only for explicitly remapped meshes in M23). Validate
  current and previous LOD/layout compatibility before marking velocity history
  valid, and compute conservative bounds.
  **Pass when** deformation, attachments, object picking, shadow casters, and
  temporal velocity remain coherent across LOD transitions on D3D12, Vulkan, and
  OpenGL compatibility paths with measured CPU savings and zero out-of-bounds
  GPU reads.

## 4. Execution Schedule (`5 Release Waves`, `8 Batches`, `18 Atomic Checkpoints M22-A0.1` → `M22-E1.2`)

Each numbered checkpoint below is a discrete build, verification, and local
commit boundary (`one completed checkpoint = one coherent local commit`, never
batched). Wrap every multi-second build, test, capture, and benchmark step with
`python scripts/run_with_watchdog.py --inactivity-timeout 120 --name <step_name> -- <command...>`
per the [working protocol](../../agents/WORKING_PROTOCOL.md).

### 4.1. Batch-to-Wave-to-Checkpoint Mapping

| Wave | Batch | Checkpoint Range | Phase | Scope & Exit Gate Summary | Hands-On / Notes |
| :---: | :---: | :--- | :---: | :--- | :--- |
| **Wave 1** | **`M22-A0`** | **`M22-A0.1` → `M22-A0.2`** *(2 checkpoints)* | `51.0` | **Pre-Scale `O(N)` Hot-Path Cleanup & Unified Fixed-Tick Seam:** `O(1)` UUID & `BodyID` maps, deduplicated `UpdateWorldTransforms`, indexed Frame/Fixed/Late script slot dispatch, and unified `ExecuteFixedTickInternal`. | Pure refactor with zero behavior change; removes hidden `O(N)` / `O(N log N)` noise before baseline capture. |
| **Wave 1** | **`M22-A1`** | **`M22-A1.1`** *(1 checkpoint)* | `51.1` | **Monotonic `FixedTickContext` & Per-Phase CPU Baseline:** Tick-entry ID allocation, ABI-v5 script access, `SourceTick == N - 1` root-motion check, clock discontinuity epoch, and post-`A0` baseline capture. | Locks fixed-tick determinism contracts and establishes baseline counters. |
| **Wave 2** | **`M22-B1`** | **`M22-B1.1` → `M22-B1.2`** *(2 checkpoints)* | `51.2` | **Tracked Transforms, Incremental `ParallelECS` & Sparse 3D Grid:** Dirty-tracked writes across hot writers + `HierarchyDirty`-gated propagation (`B1.1`), then Scene-owned sparse 64 m grid + brute-force oracle (`B1.2`). | Guarantees `O(moving)` transform and spatial maintenance with `0` steady-state fallback scans. |
| **Wave 2** | **`M22-B2`** | **`M22-B2.1` → `M22-B2.4`** *(4 checkpoints)* | `51.1`–`51.2` | **Significance Policy, Staggered Scheduler & Pilot AI Proof:** Authored `SimulationPolicyComponent` + M21 codec/prefab/undo/cooker (`B2.1`), latched gameplay observers & hysteresis (`B2.2`), due-bucket scheduler + hot-reload-safe script tasks (`B2.3`), and Pilot AI constant-active scaling gate (`B2.4`). | **Recommended User Check-In #1:** Pilot AI workload proves constant-active CPU scaling across growing scene `N`. |
| **Wave 3** | **`M22-C1`** | **`M22-C1.1` → `M22-C1.3`** *(3 checkpoints)* | `51.3`–`51.4` | **Dormancy Bubble & Jolt Physics Fast Paths:** Non-mutating dormancy + coalesced wake (`C1.1`), `IsBodyAlive` vs `IsBodyInSimulation` + `BodyActivationListener` awake/just-slept sync (`C1.2`), and opt-in body detachment + impulses + contact exit/re-entry + mass-wake (`C1.3`). | **Recommended User Check-In #2:** Verify dormancy, Jolt wake ordering, and mass-wake spike telemetry. |
| **Wave 4** | **`M22-D1`** | **`M22-D1.1` → `M22-D1.3`** *(3 checkpoints)* | `51.3`–`51.4` | **Sparse Presentation, Animation URO & Bone LOD:** Sparse transform history & extraction interpolation (`D1.1`), shared URO pose/palette cache fixing `SceneExtraction` double-sampling (`D1.2`), and ancestor-closed Bone LOD with full-palette fallback (`D1.3`). | Exercises CPU headless tests plus D3D12/Vulkan/OpenGL skeletal parity. |
| **Wave 4** | **`M22-D2`** | **`M22-D2.1`** *(1 checkpoint)* | `51.4` | **Read-Only Plugin SDK Query Service:** `SDK::SimulationScaleService` via `PluginHostApi::get_service` (`SDK::Version == 1`). | Validates stale handle, reload, inactive scope, and off-thread rejection. |
| **Wave 5** | **`M22-E1`** | **`M22-E1.1` → `M22-E1.2`** *(2 checkpoints)* | Closure | **Benchmark Scorecard, Replay Matrix & Milestone Closure:** 4-scenario dense-scene benchmark scorecard + multi-grouping determinism + M23/M26 handoff (`E1.1`), and consolidated requirement audit & closure (`E1.2`). | **Recommended User Check-In #3:** Final review, requirement-to-evidence table in `docs/reviews/`, and `ROADMAP.md` sync. |

### 4.2. Atomic Checkpoint Schedule (`M22-A0.1` → `M22-E1.2`)

| # | Checkpoint | Wave | Batch | Phase | Reqs | Concrete Scope, Touched Subsystems & Key Files | Mandatory Verification & Commit Gate |
| :---: | :--- | :---: | :---: | :---: | :--- | :--- | :--- |
| **1** | **`M22-A0.1`** | `W1` | `A0` | `51.0` | `C22-00` | **`O(1)` UUID / `BodyID` Lookups & Redundant Transform Cleanup:** Add `std::unordered_map<UUID, entt::entity>` lookup in `Engine/SceneData/include/Kite/SceneData.hpp` & `src/SceneData.cpp` synced across `CreateEntityWithUUID`, `DestroyEntityData`, `ClearData`, `SceneData::Copy`, and `Scene::Copy`; add `O(1)` `BodyID -> entt::entity` tracking in `Engine/Scene/src/ScenePhysicsBridge.cpp`; remove redundant full-scene `UpdateWorldTransforms` calls between `ScenePhysicsBridge::SynchronizeTransforms` and `Scene::ExecutePostStepSyncPhase`. | `python scripts/check_architecture.py` PASS; `SceneCodecUnitTests`, `PrefabUnitTests`, `KitePhysics*`, and `KiteScene*` tests PASS in Debug & Release with `0` `UUID`/`BodyID` linear scans. |
| **2** | **`M22-A0.2`** | `W1` | `A0` | `51.0` | `C22-00` | **Indexed Script Slot Tables & Unified `ExecuteFixedTickInternal`:** Refactor `Engine/Scene/src/SceneScriptBridge.cpp` (`EnsureRuntimeSlotsInitialized`, `OnUpdate`, `OnFixedUpdate`, `OnLateUpdate`) to maintain indexed, ordered `(ExecutionOrder, EntityUUID, SlotID)` slot tables with dirty/pending-init tracking (eliminating twice-per-phase `CollectOrderedSlots` full sorts). Extract `Scene::ExecuteFixedTickInternal(Timestep, PhysicsScene*, bool stepPhysics)` in `Engine/Scene/src/Scene.cpp` shared by `ExecuteFixedTick` (`true`) and legacy external-physics `OnUpdateRuntime` (`false`). | `KiteScript*` / `KiteTests` / `KiteAnimationUnitTests` PASS in Debug & Release; steady-state Frame/Fixed/Late script dispatch executes `0` `std::sort`s when slot registration/order is unchanged. |
| **3** | **`M22-A1.1`** | `W1` | `A1` | `51.1` | `C22-01` | **Monotonic `FixedTickContext`, Root-Motion `N -> N+1` Guard & CPU Baseline:** Introduce `FixedTickContext` (`TickIndex`, `FixedDt`, `SessionGeneration`, `DiscontinuityEpoch`) allocated at entry to `Scene::ExecuteFixedTickInternal` before `FixedControls`; remove the late `NextFixedTickIndex()` increment in `SceneAnimationSystem::ExecuteAnimationVFXPhase`. Expose non-virtual `GetActiveFixedTickContext()` / `GetLastCommittedTickId()` on `ScriptableEntity.hpp` (keeping `KITE_SCRIPT_ABI_VERSION == 5`). Propagate discontinuity epochs from `SimulationClock` / `SimulationDriver`. Validate `PendingRootMotion.SourceTick == currentTick - 1` and `AnimatorGeneration` in `SceneCharacterBridge.cpp`. Capture post-`M22-A0` per-phase CPU baseline. | `KiteScene*`, `KiteAnimationUnitTests`, `KiteTests` PASS in Debug & Release; Runtime, Editor Play, single-step, restart, fixed-dt change, external-physics, and root-motion mismatch rejection tests PASS; baseline counters recorded. |
| **4** | **`M22-B1.1`** | `W2` | `B1` | `51.2` | `C22-04` | **Tracked Transform Writes & Incremental `ParallelECS`:** Add `MarkTransformDirty(entt::entity)`, `SetLocalTransform`, and `HierarchyDirty` tracking on `SceneData`; migrate hot-path writers (`ScenePhysicsBridge`, `SceneCharacterBridge`, `SceneAnimationSystem::ResolveBoneSockets`, `CameraRigSystem`, `PluginServices::SetTransform`). Upgrade `ParallelECS::UpdateWorldTransforms` (`Engine/SceneData/include/Kite/ParallelECS.hpp`) to incremental dirty-subtree propagation (running Floyd cycle check and `Children` rebuild only when `HierarchyDirty` is set). Add opt-in reconciliation audit mode (off by default, telemetry-counted). | `check_architecture.py` PASS; dirty-propagation unit tests (parent move, reparent, `InheritTransform`/`InheritScale`, cycle repair, `0` audit scans on tracked writers) + existing Scene/Animation/Physics tests PASS in Debug & Release. |
| **5** | **`M22-B1.2`** | `W2` | `B1` | `51.2` | `C22-04` | **Scene-Owned Sparse 3D Spatial Grid & Brute-Force Oracle:** Implement sparse `glm::ivec3` cell grid (64 m default cell size, per-entity cell membership, packed cell-entity buckets) in `Engine/Scene` (strictly zero `SceneRendering` includes); update membership from committed dirty transforms and spawn/destroy/clear/cross-scene transfer events; provide deterministic radius queries (simulation) and bounded frustum queries (presentation). | Oracle parity test suite PASS against brute-force reference across movement, hierarchy propagation, spawn/destroy, negative cell coordinates, and teleports; `0` steady-state full-scene scans. |
| **6** | **`M22-B2.1`** | `W2` | `B2` | `51.1` | `C22-02` | **Authored `SimulationPolicyComponent` & M21 Codec/Prefab/Undo/Cooker Integration:** Define `SimulationPolicyComponent` (`OptIn`, `PinnedFullRate`, `AllowThrottle`, `AllowDormancy`, `MaxDeferralTicks`, `InterestPoint`, `Priority`, etc.) in `Engine/SceneData/include/Kite/DataComponents.hpp` and register it in Level-0 `SceneComponentCodec` (keeping transient runtime decisions strictly in `Engine/Scene`). | `check_architecture.py` PASS; `SceneCodecUnitTests`, `PrefabUnitTests`, `PrefabVariantUnitTests`, `SceneUndoUnitTests`, and `KiteCookerLintTests` verify lossless `.kitescene`, Prefab Variant overrides, `Ctrl+Z`/`Ctrl+Y` Undo/Redo, and Cooker linting in Debug & Release. |
| **7** | **`M22-B2.2`** | `W2` | `B2` | `51.1` | `C22-02` | **Gameplay Observers, Tier Hysteresis & Full-Rate Overrides:** Implement fixed-tick observer latching (pawns + explicit interest points, never `CameraDirector` cameras), nearest-observer tier evaluation (`Full` <20 m, `Near` <100 m, `Far` <250 m, `Dormant` >=250 m), enter/exit hysteresis margins, minimum residence ticks, absent-observer full-rate fallback, and protected-work overrides. | Unit tests cover multi-pawn priority, camera cuts (zero gameplay tier change), absent observers, hysteresis oscillation immunity, and protected-work pinning in Debug & Release. |
| **8** | **`M22-B2.3`** | `W2` | `B2` | `51.2` | `C22-03` | **Deterministic Due-Bucket Scheduler & Hot-Reload-Safe Script Task API:** Implement Scene-owned due-bucket / ordered-due-queue scheduler (UUID-hashed phase spread, elapsed-tick reporting, `(ExecutionOrder, EntityUUID, SlotID)` script order, deterministic work-count budget + bounded `MaxDeferralTicks`, generation validation). Add non-virtual scheduled-task registration helpers on `ScriptableEntity.hpp` (ABI v5); enforce owner purge in `SceneScriptBridge::OnPreScriptReload`, `TeardownEntityScript`, `OnRuntimeStop`, and disablement, plus deferred reentrancy-safe mutation during `IterationScope`. | Repeat-run hash parity, clustered-burst `MaxDeferralTicks` bound, in-dispatch cancel/register safety, and live script DLL reload (`FreeLibrary` zero dangling callbacks) tests PASS in Debug & Release. |
| **9** | **`M22-B2.4`** | `W2` | `B2` | `51.2` | `C22-03` | **Wave 2 Exit Gate — Representative Pilot AI Workload & Scaling Proof:** Build a real opt-in AI pilot script + dense benchmark fixture exercising latched interest points, incremental spatial candidates, and staggered due dispatch at constant active population across growing total `N` (e.g., 500 -> 5,000 -> 10,000 entities) alongside an all-near full-rate control. | Scaling benchmark PASS in Release/Debug: steady-state CPU scales with `O(moving + relevant + due)` at constant active population, fallback audit scan count == `0`, and determinism hashes match across repeats. *(User Check-In #1)* |
| **10** | **`M22-C1.1`** | `W3` | `C1` | `51.3` | `C22-05` | **Spatial Dormancy Bubble & Coalesced Wake Protocol:** Implement opt-in Dormant suspension composing with `EntityStateComponent::EnabledInHierarchy` (never mutating `EntityStateComponent` and never firing `OnDisable`/`OnEnable`); keep dormant members in the wake index; sweep fast observer motion, teleports, and explicit wake commands into coalesced generation-safe tick-boundary wakes; keep VFX (`OffscreenPolicy`) and Audio handles non-destructively decoupled. | Disabled entities stay disabled across wakes, `OnDisable`/`OnEnable` callbacks remain untouched on dormancy transitions, dormant entities yield `0` scheduled callbacks, and index/wake costs are metered separately in Debug & Release. |
| **11** | **`M22-C1.2`** | `W3` | `C1` | `51.4` | `C22-07` | **Jolt `IsBodyAlive` vs `IsBodyInSimulation` & `BodyActivationListener` Sync:** Split `PhysicsScene::IsBodyAlive(BodyID)` from `PhysicsScene::IsBodyInSimulation(BodyID)` in `Engine/Physics/include/Kite/PhysicsScene.hpp` & `src/PhysicsScene.cpp` so pose/velocity can be set on detached bodies *before* `AddBody`. Register a `JPH::BodyActivationListener` capturing `justDeactivatedBodies` per `Step()`. Update `ScenePhysicsBridge::SynchronizeTransforms` to sync only `ActiveBodies ∪ JustDeactivatedBodies` via the `O(1)` `BodyID` map (handling kinematic/parent/external edits). | Unit & stress fixtures PASS: sleeping bodies sync exact final resting pose on sleep transition, steady-state sync skips sleeping/static bodies with measured CPU win, and floor/trigger/constraint/query contracts hold in Debug & Release. |
| **12** | **`M22-C1.3`** | `W3` | `C1` | `51.4` | `C22-07` | **Opt-In Body Detachment, Impulses, Contact Transitions & Mass-Wake Fixture:** Wire `ScenePhysicsBridge::SyncEntityState` and dormancy body detachment to prepare restored transform/velocity *before* `AddBody`, apply queued impulses once before `Step()`, emit clean failure diagnostics if restoration fails, and verify `PhysicsContactCollector::DrainAndReconcile` synthetic `Exit` / re-`Enter` across detach/re-attach (plus optional kinematic proxy A/B if enabled). Run a mass-wake benchmark spike fixture. | Detach/re-attach contact exit & re-entry parity, impulse-before-step wake, failure-path safety, and mass-wake transition latency tests PASS in Debug & Release. *(User Check-In #2)* |
| **13** | **`M22-D1.1`** | `W4` | `D1` | `51.3` | `C22-06` | **Sparse Presentation Transform History & Extraction Interpolation:** Add sparse Scene-owned transform history storage (zero memory bloat on static `TransformComponent`s) stamped with tick/simulation time and continuity epoch; evaluate linear translation/scale + shortest-path quaternion slerp in `SceneExtraction.cpp` (narrow read-only query API keeping `Scene` isolated from `SceneRendering`) and reset on teleport, reparent, wake, rebind, or cadence/dt changes; synchronize attachment/socket poses and per-view velocity history. | Extraction tests verify sparse motion interpolation, mismatched cadences, parent/wake/teleport resets, zero authoritative ECS mutation, and `0` history bytes on static props in Debug & Release. |
| **14** | **`M22-D1.2`** | `W4` | `D1` | `51.4` | `C22-09.1` | **Animation URO & Shared Presentation Pose / Palette Cache:** Decimate eligible presentation pose evaluation, FK, and palette generation while keeping M19 timeline, markers, root motion, gameplay curves, and authoritative sockets on required ticks. Eliminate `SceneExtraction.cpp`'s double `SamplePresentationPose` and per-view `PrevTickPose` recomputation via a shared presentation cache keyed by `(Entity, SceneInstance, AnimatorGeneration, Rig, LOD, ContinuityEpoch, SampleTick/Alpha)` reused across views, shadows, and sockets. | `KiteAnimationUnitTests` & extraction tests PASS: marker order, root motion, curves, and sockets match full-rate baseline; multi-view + shadow extraction performs `1` pose/palette sample per entity; pose-VM & extraction CPU timings measured. |
| **15** | **`M22-D1.3`** | `W4` | `D1` | `51.4` | `C22-09.2` | **Ancestor-Closed Bone LOD & Full-Palette Ancestor Fallback:** Compute ancestor-closed retained bone sets per LOD (preserving root, IK, and required socket joints) plus nearest-retained-ancestor fallback mapping in `Engine/Animation`. Evaluate Pose VM & FK only on retained bones while filling pruned entries in the full-length skinning palette from their nearest retained ancestor (enabling prefix truncation only on M23 remapped meshes). Validate current/previous LOD & layout compatibility for motion vectors and conservative bounds. | `KiteAnimationUnitTests` + native GPU skinning/picking/shadow/velocity tests (`dx12`, `vulkan`, `opengl` Debug & Release) PASS across LOD transitions with `0` OOB GPU reads, `0` `[NRI Error]`, and measured CPU savings. |
| **16** | **`M22-D2.1`** | `W4` | `D2` | `51.4` | `C22-08` | **Read-Only Plugin SDK Query Service (`SDK::SimulationScaleService`):** Register `SDK::SimulationScaleService` via `PluginHostApi::get_service` (`Engine/PluginSDK/include/Kite/PluginABI.hpp`, `Engine/PluginServices/src/PluginServices.cpp`) preserving `SDK::Version == 1` and `SDK::ComponentType::Update`; return POD `{ Tier, ActivityState, Reason, CommittedTick, Status }` for `SDK::EntityRef`. | Plugin SDK unit & DLL tests PASS: backward compatibility with existing v1 plugins, stale entity handle rejection, scene reload invalidation, inactive scope, off-thread rejection, and exact committed tick match in Debug & Release. |
| **17** | **`M22-E1.1`** | `W5` | `E1` | Closure | All | **4-Scenario Dense-Scene Benchmark Scorecard, Replay Matrix & M23/M26 Handoff:** Run full-rate vs M22 comparison across Debug & Release on canonical fixtures: (a) sparse-interest scaling at constant active population, (b) moving-interest sweep, (c) all-near control, and (d) mass-wake spike; verify multi-frame-grouping determinism and Runtime / Editor Play / packaged `KiteRuntime` parity; archive reference scene, input trace, policy settings, baseline counters, and reproduction commands for M23/M26. | Complete scorecard archived in `docs/reviews/`; `0` steady-state fallback audit scans; all median/p95/p99 per-phase counters, allocations, wake latency, and determinism hash checks PASS. |
| **18** | **`M22-E1.2`** | `W5` | `E1` | Closure | All | **Consolidated Final Requirement Audit & Milestone Closure:** Audit every requirement `C22-00`..`C22-09.2` against final source, callers, and independently executed Debug/Release evidence per `WORKING_PROTOCOL.md`; complete any necessary fixes and separate-context rechecks; sync `ROADMAP.md` and `docs/milestones/README.md`. | Requirement-to-evidence closure report archived in `docs/reviews/` with `0` open `MISSING` or `FAIL` items (`check_architecture.py` PASS, `KiteAllTests` PASS). *(User Check-In #3)* |

## 5. Review and Evidence Requirements

1. **Architecture & Build Hygiene.** Run `python scripts/check_architecture.py`
   (Zero Allowance) and confirm no M22 file in `Engine/Scene` or
   `Engine/SceneData` introduces forbidden `SceneRendering` / GPU-pass includes.
   Wrap all multi-second build, test, capture, and benchmark steps with
   `python scripts/run_with_watchdog.py --inactivity-timeout 120 --name <step_name> -- <command...>`
   per `docs/agents/WORKING_PROTOCOL.md`.
2. **Determinism.** Record fixed-tick inputs and commands, seed, initial state,
   configuration, and fixture revision. Compare authoritative state hashes and
   ordered events per tick for the same policy across repeated runs and different
   frame groupings admitting the same tick/input sequence. Test clock overload,
   fixed-dt change, and reset discontinuities separately. Compare protected
   gameplay invariants against full rate when an opt-in policy changes cadence.
   Report build configuration, platform, and worker thread settings.
3. **Correctness & M21 Integration.** Exercise production Runtime and Editor Play
   tick paths, headless replay, script hot-reload (`OnPreScriptReload` /
   `OnPostScriptReload`), plugin lifecycle, scene reload, `.kitescene` /
   Prefab Variant / `SceneTransactionHistory` Undo/Redo / `KiteCooker` lint
   paths for `SimulationPolicyComponent`, disable/re-enable, and hierarchy
   changes. Verify contact/query and wake ordering, sparse interpolation
   discontinuities, and M19 marker/socket/root-motion/Bone-LOD behavior. Headless
   tests prove CPU correctness; skinning, multi-view, and packaged-runtime
   parity require their corresponding product checks.
4. **Performance.** Compare full-rate and M22 policy using the same fixture,
   fixed timestep, hardware, warm-up, and measured window. Report median, p95,
   and p99 CPU time and work counts by phase (`Script`, `TransformPropagation`,
   `SpatialRefresh`, `Scheduler`, `JoltStep`, `PhysicsSync`, `PoseVM`,
   `Extraction`), plus allocations, due work, fallback audit scan count (`0` in
   steady state), wake latency, and contact/gameplay divergence across the 4
   scenarios in `M22-E1.1`.
5. **Handoff and Closure.** Map each `C22-00`..`C22-09.2` requirement to source
   and executed evidence in `M22-E1.2`. Deliver the reference scene, input
   trace, policy settings, baseline counters, and reproduction commands for
   M23/M26. Keep native or product checks without execution evidence marked
   `NOT RUN`.
