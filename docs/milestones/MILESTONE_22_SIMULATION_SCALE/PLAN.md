# Milestone 22 — Simulation Scale & Logic LOD Plan

**Proposed.** Package release remains explicit.

The source baseline is AxleEngine at `c1dff530`, with the existing Scene fixed-tick pipeline,
EnTT, Jolt, M17 entity state and camera, and M19 animation.

Related contracts are [M22 Architecture](ARCHITECTURE.md) ·
[M17 Core Systems](../MILESTONE_17_CORE_SYSTEMS/PLAN.md) ·
[M19 tick, pose and palette contract](../MILESTONE_19_ANIMATION/ARCHITECTURE.md).

M22 exercises the fixed-tick path without initializing a GPU
or window. CPU simulation work can begin ahead of M23 geometry. The full
link-time split into `Axle::Scene` and `Axle::SceneRendering` is owned by
[M23-A0 / C23-00](../MILESTONE_23_GEOMETRY_VISIBILITY/PLAN.md#phase-520--scene--scenerendering-module-separation).
Coordinate the shared camera and extraction boundaries there if the split is
scheduled early.

M22 hands off to [M23 dense-scene benchmarks](../MILESTONE_23_GEOMETRY_VISIBILITY/PLAN.md)
and [M26 performance rollout](../MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md).

## 1. Executive Summary

Reduce the CPU cost of dense scenes by scheduling eligible work at the cadence
its consumers need. `Scene` owns the fixed tick, interest points, spatial index,
and due work. Gameplay and Jolt keep their fixed-step contracts. Camera-driven
quality, sparse interpolation, and palette reuse belong to presentation.

Start with a representative opt-in AI workload. Prove that steady-state work
scales with the moving, relevant, and due sets before extending the design to
dormancy and animation. Existing gameplay runs at full rate by default.

## 2. Completed Work Packages

None. All checkpoints below are proposed.

## 3. Checklist (Phase 51, formerly OPT-15)

Phase numbers identify scope. Use the execution order in §4 for delivery.

### Phase 51.1: Monotonic Tick Identity & Significance Policy

- [ ] **C22-01 — Public Monotonic Tick Identity.** Give `Scene::ExecuteFixedTick`
  one tick context for controls, physics, contact dispatch, animation, and
  native extension listeners. Keep the clock responsible for accumulation and
  step admission. Expose the active ID through an ABI-safe script accessor.
  Route Runtime, Editor Play, single step, and supported direct/headless entry
  points through the same tick entry or explicitly preserve the external-physics
  compatibility path. Validate the M19 `SourceTick == N - 1` and generation
  contract at root-motion consumption. Capture a per-phase CPU baseline.
  **Pass when** ID order, admitted versus executed steps, scene restarts,
  pause/single-step, and root-motion handoff are covered by production-path tests.
- [ ] **C22-02 — Significance Policy & Distance Tiers.** Define fixed-tick
  gameplay interest points, authored opt-in policy, runtime decisions, tier
  hysteresis, and full-rate overrides. Start with the four named tiers in
  [the shared policy contract](ARCHITECTURE.md#3-significance-and-scheduling).
  Camera-derived inputs affect presentation. **Pass when** multiple pawns,
  camera cuts, absent observers, boundary crossings, and protected work have
  defined, repeatable results.

### Phase 51.2: Staggered Scheduling & Spatial Partitioning

- [ ] **C22-03 — Deterministic Staggered Scheduler.** Schedule eligible work
  by absolute due tick, with a stable initial phase, original script execution
  order, explicit elapsed ticks, and due/deadline handling. Refactor fixed-script
  dispatch to consume eligible work without rebuilding and sorting all slots
  every tick. **Pass when** repeat runs produce the same dispatch and event
  order, mutations invalidate queued work safely, and a clustered due set has
  measured load and verified maximum deferral.
- [ ] **C22-04 — Spatial Grid Indexing.** Add a Scene-owned 3D grid with
  radius queries and bounded frustum queries for presentation. Update membership
  from committed world-transform and lifecycle changes. Integrate tracked
  transform writes and incremental hierarchy propagation in the pilot's hot
  phases. Cover remaining mutable writers with an explicit correctness
  fallback until migrated.
  **Pass when** queries agree with a brute-force oracle across movement,
  hierarchy changes, spawn/despawn, negative coordinates and teleports, and
  the pilot avoids steady-state full-population rebuilds or scans for scheduling.

### Phase 51.3: Spatial Dormancy Bubble & Interpolation

- [ ] **C22-05 — Spatial Dormancy Bubble & Wake-Up Protocol.** Suspend only
  eligible runtime work. Compose with authored entity enablement and protect
  gameplay dependencies. Wake from spatial proximity, teleport or explicit
  commands at the documented phase boundary. **Pass when** disabled entities
  stay disabled, wake requests are coalesced and generation-safe, and dormant
  work contributes zero scheduled callbacks while index and wake costs are
  reported separately.
- [ ] **C22-06 — Transform Interpolation.** Record tick-stamped presentation
  samples for sparse work and evaluate them in extraction. Use linear
  translation/scale interpolation and quaternion slerp. Reset history at
  discontinuities and share sampled transform/pose data with attachments.
  **Pass when** sparse motion, mismatched sample cadence, parent changes,
  wake and teleports are covered, and extraction preserves authoritative state.

### Phase 51.4: Physics Fast-Path & Animation URO

C22-09 consists of two checkpoints, URO and Bone LOD.

- [ ] **C22-07 — Jolt Physics Sleeping & Fast Paths.** Keep the global Jolt
  step at the fixed timestep and use native sleep for participating bodies.
  Audit awake/changed-body synchronization, including the final pose on sleep.
  Define opt-in body suspension and restoration with the M17 bridge. A
  kinematic proxy is eligible only with explicitly defined interaction
  semantics and measured benefit. **Pass when** floor support, triggers,
  queries, constraints and impulse wake behave as specified for each supported
  mode, including expected contact exits and re-entry for detached bodies.
- [ ] **C22-08 — Plugin Query API.** Expose read-only committed decisions
  through the versioned Plugin SDK service boundary using Scene-qualified entity
  references and value results. **Pass when** the SDK fixture covers existing
  plugin compatibility, stale handles, scene reload, inactive scope, and the
  tick associated with the published decision.
- [ ] **C22-09.1 — Animation Update Rate Optimization (URO).** Keep M19
  authoritative animation outputs on their required ticks. Decimate eligible
  presentation pose work and reuse compatible results through extraction.
  **Pass when** marker order, root motion, gameplay sockets and curves match the
  baseline, and both pose evaluation and extraction costs are measured.
- [ ] **C22-09.2 — Bone LOD.** Define ancestor-closed retained bones, a valid
  mesh influence mapping, required socket/IK bones, conservative bounds, and
  compatible motion history for each LOD. Use the M19 `MaxLOD` and active-bone
  seams after validating the rig and mesh contract. **Pass when** deformation,
  attachments, picking, shadows and velocity remain coherent across LOD
  transitions on the supported skinning paths, with measured CPU benefit.

## 4. Execution Order

| Checkpoint | Scope | Exit evidence |
|---|---|---|
| **A. Tick and baseline** | C22-01 | Production entry-point parity, canonical replay fixture, per-phase baseline. |
| **B. First scaling slice** | C22-02, C22-03, C22-04 | A real opt-in AI workload uses interest points, incremental spatial candidates and due dispatch. Same active population across growing scenes, with measured work and CPU savings. |
| **C. Dormancy and physics** | C22-05, C22-07 | Directed wake and contact/query evidence, including a mass-wake fixture and transition cost. |
| **D. Presentation and SDK** | C22-06, C22-09.1, C22-09.2, C22-08 | Sparse presentation and animation evidence, SDK compatibility, and reproducible M23/M26 handoff. |

## 5. Review and Evidence Requirements

1. **Determinism.** Record fixed-tick input and commands, seed, initial state,
   configuration, and fixture revision. Compare authoritative state hashes and
   ordered events per tick for the same policy under repeated runs and
   different frame groupings admitting the same tick/input sequence. Test clock
   overload separately with its dropped-time policy. Compare protected
   gameplay invariants against full rate when an opt-in policy deliberately
   changes cadence. Report the tested build, platform, and worker settings.
2. **Correctness.** Exercise the production Runtime and Editor Play tick
   paths, headless replay, script and plugin lifecycle, scene reload,
   disable/re-enable, and hierarchy changes. Verify contact/query and wake
   ordering, interpolation discontinuities, and M19 marker/socket/root-motion
   behavior. A headless pass establishes CPU correctness. Skinning, view and
   packaged-product parity need their corresponding product checks.
3. **Performance.** Compare full-rate and M22 policy using the same fixture,
   fixed timestep, hardware, warm-up and measured window. Report median,
   p95 and p99 CPU time and work counts by phase, including script dispatch,
   transform propagation, spatial refresh, scheduler, Jolt, pose VM and
   extraction. Include sparse-interest scaling at constant active population,
   a moving-interest case, an all-near control and a mass-wake case. Set
   acceptance thresholds after capturing the baseline and before enabling the
   policy in products. Report allocations, due work, wake latency and contact
   or gameplay divergence alongside timing.
4. **Handoff and closure.** Map each C22 requirement to source and executed
   evidence. Deliver the reference scene, input trace, policy settings,
   baseline counters and reproduction commands for M23/M26. Keep native or
   product checks without execution evidence marked NOT RUN.
