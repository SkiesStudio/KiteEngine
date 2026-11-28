# Milestone 22 — Simulation Scale and Logic LOD Architecture

[Execution plan and verification gates](PLAN.md)

## 1. Scope and Ownership

M22 scales CPU work in dense scenes while preserving fixed-tick gameplay,
contact and event contracts. A significance tier expresses priority. Each
system owns whether its work may run less often or suspend. A pawn can retain
full-rate motor, collider and gameplay events while its decision-making and
presentation pose use separate cadences.

| Owner | Responsibility |
|---|---|
| `SimulationClock` and `SimulationDriver` | Accumulate time, admit fixed steps, and supply the input snapshot for each executed step. |
| `Engine/Scene` | Own tick identity, interest points, the spatial index, due work, wake transitions, and committed state. Own mutable ECS access and deterministic ordering. |
| `Engine/SceneData` | Carry authored data and shared hierarchy/enablement semantics. Only authored policy, if persisted, enters scene/prefab codecs. |
| `Engine/Physics` | Own Jolt stepping, sleep, body membership and contacts. Scene resolves entity policy and sends body commands at phase boundaries. |
| `Engine/Animation` and `SceneAnimationSystem` | Evaluate pose programs and publish authoritative animation outputs and compatible presentation samples. |
| Presentation / `Engine/SceneRendering` after C23-00 | Consume committed samples, camera view and presentation quality. Extract immutable `RenderWorld` and dispatch views. |
| `PluginServices` | Publish versioned, read-only copies of committed decisions. |

The M22 core takes CPU values and supports replay without a graphics device.
Today `Axle::Scene` also owns rendering and `CameraDirector` dispatch.
[M23-A0 / C23-00](../MILESTONE_23_GEOMETRY_VISIBILITY/PLAN.md#phase-520--scene--scenerendering-module-separation)
owns the link-time split and `SceneViewDispatcher` cutover. M22 establishes the
one-way data boundary so the split can use the same contract.

## 2. Tick Identity and Execution

```mermaid
flowchart TB
    host["Runtime / Editor Play / Headless"] --> clock["SimulationDriver and SimulationClock"]
    subgraph sim["Engine/Scene · fixed tick N"]
        tick["1. Open tick N · latch input and commands"]
        policy["2. Update spatial candidates · evaluate significance"]
        due["3. Select required work and due opt-in tasks"]
        controls["4. FixedControls · wake, scripts, character and pre-physics pose"]
        physics["5. Jolt Step · fixed dt"]
        sync["6. PostStepSync · transform and contact events"]
        anim["7. AnimationVFX · pose, sockets, markers and root motion for N+1"]
        commit["8. Commit tick state and presentation samples"]
        tick --> policy --> due --> controls --> physics --> sync --> anim --> commit
    end
    clock --> tick
    commit --> plugins["Plugin SDK · read-only decisions"]
    subgraph view["Presentation · per frame"]
        camera["CameraDirector · pose and view"] --> extract["SceneExtraction · sample transforms and poses"]
        extract --> world["Immutable RenderWorld"] --> dispatch["SceneViewDispatcher and Renderer"]
    end
    commit -->|"Committed transforms and poses"| extract
```

- `Scene::ExecuteFixedTick` allocates one monotonic `FixedTickContext` at entry
  to a valid fixed step. The context carries a tick ID and fixed delta, with
  scene/session identity available to consumers. Every fixed phase observes
  that ID. Track admitted steps separately from entered and completed steps.
  Pause and presentation-only calls consume no IDs. Single step consumes one.
  Restart starts a new simulation session and invalidates scheduled work,
  published results and cached history.
- Apply tick-admitted commands through the existing command buffers. Latch
  the previous committed state plus due command effects before significance. Freeze eligibility for this dispatch.
  Apply wake transitions before physics and publish post-step position changes
  for the next tick. Commands submitted after a boundary use the next applicable
  boundary. Preserve existing same-tick contact and marker delivery.
- Script and native extension listeners receive the active context through
  ABI-safe access. Frame and late callbacks can observe the last committed ID
  through a separate query. Authoritative replay inputs enter at fixed tick
  boundaries. Frame-driven gameplay mutations in a replay fixture must be
  represented in its tick command trace.
- M19 root motion written in tick `N` is consumed at most once during
  `FixedControls` of `N+1` with a matching animator generation. Check both
  values before consuming and clear pending motion on discontinuities.

The baseline
[`SimulationClock::Advance`](../../../Engine/Scene/src/SimulationClock.cpp)
admits steps in batches.
[`SceneAnimationSystem`](../../../Engine/Scene/src/SceneAnimationSystem.cpp)
currently increments the Scene tick in AnimationVFX, after controls and physics.
[`Scene`](../../../Engine/Scene/src/Scene.cpp) also exposes a legacy external-step
path. The refactor normalizes tick identity while preserving caller physics
ownership, including avoiding a second step for an externally stepped caller.

## 3. Significance and Scheduling

Gameplay observers are pawn positions and explicit gameplay interest points.
Latch them at a fixed tick. Resolve multiple observers by nearest distance,
subject to explicit gameplay priority and dependencies. Pin required work to
full rate. Use separate enter/exit margins and a stable minimum residence time
where appropriate. Missing gameplay observers or policy data select full rate.
The camera pose, screen-space size and frustum may drive presentation quality.
A camera cut changes presentation eligibility without changing gameplay work.

The following defaults apply to **eligible** work at a 60 Hz fixed step.

| Tier | Distance before hysteresis | Interval | Effective rate |
|---|---:|---:|---:|
| Full | Under 20 m, or pinned | 1 tick | 60 Hz |
| Near | 20 m to under 100 m | 2 ticks | 30 Hz |
| Far | 100 m to under 250 m | 30 ticks | 2 Hz |
| Dormant | At least 250 m, if suspendable | No recurring dispatch | Event-driven wake |

Policies store intervals in ticks. Thresholds and cadence are benchmark
parameters. Apply a fixed-step change at a tick boundary and rebuild due
schedules and presentation history against the new time base. Work ineligible for suspension remains in
its last eligible cadence or at full rate, as its policy requires.

- Apply the default full-rate contract to existing callbacks. Opt-in work
  declares eligibility, required dependencies, elapsed-tick semantics, maximum
  deferral and promotion behavior. Protect character controls, contacts,
  gameplay markers, and dependencies such as collision queries or gameplay
  sockets. A script may perform cheap full-rate controls and register an
  expensive decision as its own scheduled task.
- Store the absolute next due tick per task in Scene-owned due buckets or an
  ordered due queue. Hash the stable entity UUID to distribute initial phase.
  Preserve `(ExecutionOrder, EntityUUID, SlotID)` at script dispatch, using
  stable task keys for other work. Sort or merge due subsets. Requeue once on
  completion or tier transition, and validate entity/session/registration
  generation before dispatch.
- Schedule required work and deadlines first. A deterministic work-count
  budget can defer only eligible elastic work, with stable tie-breaking,
  recorded lateness and bounded deferral. Due work past its deadline runs even
  during a burst. Use wall-clock measurements for profiling.
- Keep runtime tier, activity state, deadlines, wake records, grid membership
  and telemetry transient. Clone/reload/owner retirement invalidates them.
  Expose committed decisions through a size/version-negotiated SDK service,
  keyed by `SDK::EntityRef`. Return a value with tier, activity or reason, and
  committed tick. Report unavailable/stale scope through the service result.

## 4. Spatial Index, Dormancy and Physics

Use a sparse Scene-owned 3D grid keyed by signed cell coordinates. Start with
64 m cubic cells and tune against query radius, density, boundary churn and
candidate counts. Track per-entity membership. Query intersecting cells and
filter exact radius/bounds, publishing a stable order when results influence
simulation. Frustum queries combine a bounded cell query with a final bounds
test for presentation consumers.

Maintain membership from committed world-transform changes and lifecycle
events. Cover creation, destruction, parent changes, direct teleports,
physics synchronization, script writes and plugin writes. Reparenting or
parent motion propagates to affected descendants. Evaluate the moving and
due sets plus candidates from entered/exited interest regions. A transfer
across scenes invalidates the old membership. Establish a tracked transform
write path and an explicit reconciliation fallback while raw mutable
transform writers are migrated. Count any fallback scan in the performance
evidence. The baseline [physics sync](../../../Engine/Scene/src/ScenePhysicsBridge.cpp)
and [transform pipeline](../../../Engine/SceneData/include/Axle/ParallelECS.hpp)
currently traverse broad sets.

```mermaid
stateDiagram-v2
    [*] --> FullRate
    FullRate --> Throttled: Opt-in work leaves the priority region
    Throttled --> FullRate: Promotion or protected interaction
    Throttled --> Dormant: Suspend criteria satisfied
    Dormant --> WakeQueued: Proximity, teleport or explicit command
    WakeQueued --> FullRate: Apply wake at the tick boundary
```

- Compose activity with `EntityStateComponent::EnabledInHierarchy` and the
  runtime filter. Dormancy changes task eligibility. Authored enablement and
  visibility continue to govern entity lifecycle and presentation. Keep
  dormant members queryable by the wake index. Coalesce requests and
  reject stale generation or disabled scope. Sweep fast observer motion
  across the wake region and explicitly reconcile teleports.
- Keep Jolt at fixed rate. Native sleep keeps participating bodies available
  to the physics world. A body removed through `SetBodyInSimulation(false)`
  leaves queries and contact pairs, and the M17 collector can emit exits.
  Retain bodies that support gameplay collision, trigger, constraint or query
  contracts. A removed body needs an external wake source.
- For a body explicitly eligible for detachment, define retained transform,
  motion type, layer, linear/angular velocity policy, and contact transition
  semantics. At the wake boundary, prepare the restored body state, add the
  body, apply queued impulses once, then step physics. Define failure
  behavior so unsuccessful restoration cannot publish an active body or
  silently discard an accepted impulse.
- Optimize transform synchronization for awake/changed bodies only with
  evidence that sleeping transition poses, kinematic motion, parent changes
  and external pose edits remain correct. A kinematic proxy needs its own
  explicit interaction contract and performance evidence.

See the baseline [Jolt wrapper](../../../Engine/Physics/src/PhysicsScene.cpp)
and [contact collector](../../../Engine/Physics/include/Axle/PhysicsContactCollector.hpp).

## 5. Presentation, Animation URO and Bone LOD

**Transform history (C22-06).** Commit previous/current presentation samples
with their tick or simulation timestamp and a continuity epoch. Use the
frame alpha to locate presentation time on the fixed timeline, then compute
the interpolation fraction over the actual sample interval. Use linear
translation/scale and quaternion slerp. A sparse route may use a documented
bounded delay to bracket that time. Hold the nearest sample when no valid pair
exists. A teleport, reparent, wake, rebind or incompatible cadence change
resets history. Extraction writes derived transforms into presentation data.
Attachments resolve against the same sampled parent and
pose. Each view uses its own last presented history for velocity and resets
it on discontinuities.

**Animation URO (C22-09.1).** Keep the
[M19 two-gate contract](../MILESTONE_19_ANIMATION/ARCHITECTURE.md#4-simulation-physics-and-presentation)
for pre-physics consumers and post-physics gameplay outputs. Keep timeline,
events, root motion, gameplay curves and authoritative socket results on
required ticks. Decimate only eligible presentation pose, FK and palette
work. When presentation work is skipped, reuse a compatible pose or palette
without rebuilding it per view or pass. Separate root/world transform cadence
from local animation cadence. Key compatibility by entity/session, animator
generation, rig, LOD and continuity. Pose workers consume stable inputs and
the Scene owner commits still-valid results in canonical order.

**Bone LOD (C22-09.2).** Select an ancestor-closed retained set for each LOD.
Preserve required socket/IK joints and dependencies. Supply a valid mapping
for every weighted joint and conservative bounds. A compact prefix is valid
only if the rig layout and the consuming mesh influences support it. Validate
current and previous layout together before marking motion history valid.
Use M19's `MaxLOD` and active-bone seams after validating the rig/mesh contract.
M22 owns skeletal pose and bone selection. M23 owns geometry LOD and meshlets.

See the baseline [Scene extraction](../../../Engine/Scene/src/SceneExtraction.cpp)
and [skinning shader](../../../Engine/Resources/Shaders/SkinningCommon.hlsli).
