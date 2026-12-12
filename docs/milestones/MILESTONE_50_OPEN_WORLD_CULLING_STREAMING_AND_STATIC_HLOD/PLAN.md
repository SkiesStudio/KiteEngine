# Milestone 50 — Open-World 5-Tier Culling, Live World Partition Streaming & Static Mesh HLOD Plan

**Status — In progress.** Phase 79.0–79.3 · 4 release waves · 8 batches · 16 checkpoints · [32 planned commits](#implementation-commits) · 12 canonical requirements. The [implementation log](IMPLEMENTATION_LOG.md) records changes 01–30 and the [Wave 3 checks](evidence/wave3/verification.json). The [two sets of timing trials](../../reviews/M50_OPEN_WORLD_SCORECARD.md) on `c6523b29` and `2c5c2934` missed frame and streaming budgets. Release steps 31–32 remain open. See the [release review](../../reviews/M50_CLOSURE_REPORT.md). The [architecture](ARCHITECTURE.md) specifies behavior. The [release decision](#release-decision) defines when M50 can be called complete.

## 1. Outcome and scope

A designer builds and edits a district without loading the entire world. A packaged player traverses a dense city, changes its state, crosses cell boundaries, teleports, saves, restarts and finds the same world. A missing or delayed cell has a recoverable outcome. Teams can explain time, memory and visual behavior from a capture.

Keep the five tiers of filtering, the existing milestone IDs and [selective backward compatibility](ARCHITECTURE.md#selective-backward-compatibility). Make ownership, streaming, rendering and persistence independently testable. The reference target is a **local single-player world with multiple simultaneous streaming sources**. Network replication, remote content delivery, replacing terrain or foliage HLOD, and runtime mesh baking are outside scope.

**Baseline.** The review used `58f99013`. Build on the [spatial grid](../../../Engine/Scene/src/SceneSpatialGrid.cpp), [M25 reflection](../MILESTONE_25_REFLECTION_EDITOR_PLUGIN_REFACTOR/PLAN.md), [M29 VSM](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md), [M43 World Partition](../MILESTONE_43_TERRAIN_2_0_AND_INFINITE_WORLD/PLAN.md), [M44 virtual geometry](../MILESTONE_44_NANITE_2_0_STREAMING_FOLIAGE_TESSELLATION/PLAN.md), [M45 foliage](../MILESTONE_45_FOLIAGE_2_0/PLAN.md), [M49 terrain](../MILESTONE_49_GPU_TERRAIN_CLIPMAP_AND_DEFORM/PLAN.md) and the active [M51 material contracts](../MILESTONE_51_MATERIAL_SYSTEM_3_0_UNIFIED_SURFACE_AND_TERRAIN/PLAN.md). Existing feature tests prove only their original scope.

### Design changes from the original proposal

| Earlier assumption | Revised decision and test |
|---|---|
| One main frustum can trim the shared scene | Preserve every consumer’s candidates. Compare per-view ID sets and off-camera contributions. |
| Radial distance bounds projected height | Project expanded corners and keep uncertain cases. Check a known off-axis counterexample. |
| One workgroup per instance in `CSSelectCut` | Instrument the live `CSSeedRootQueue` and measure both seed strategies. Count real roots and outputs. |
| Activating the final entity completes the HLOD switch | Require full render readiness and an accepted snapshot. Inject dropped frames and missing assets. |
| Static and terrain proxies can share one untyped HLOD payload | Keep the existing terrain type and use a versioned `SHLD` static payload. Test rejection by the wrong reader. |

### Before the first implementation checkpoint

- Use the isolated M50 checkout, its own build directory and unique output, test scratch and shader-cache roots. Record the base commit, compiler, build options, device, driver, backend, configuration and dataset hash. Never run concurrent GPU scorecards on the same device.
- Establish an unchanged baseline using the commands below. A review run of the original Debug binaries reached the 120 s timeout twice during M43-D1.3 after loading the lint project. Reproduce with a fresh build, time the [lint path](../../../Tests/src/Test_M43InfiniteOpenWorldCPUTests.cpp#L654), resolve or isolate the cause and show D1.4 actually executed. Record this separately from M50 regressions. Raising a timeout alone provides no coverage.
- Freeze the reference scene generator, camera path, device profile and pass/fail budgets before optimization. Keep raw captures for the initial reference and rerun the reference at the integrated revision. Report changes to the fixture or baseline explicitly.
- Inventory overlap with M51 in instance layouts, material displacement bounds, visibility, VSM, forward shading, shader prewarm tables and [Tests/CMakeLists.txt](../../../Tests/CMakeLists.txt). Put M50 code in dedicated units. Reconcile bindings and run both milestones' tests at GPU integration and on the final merged candidate. Do not require unfinished M51 features to start CPU work.

## 2. Delivery sequence

Each checkpoint has one accountable subsystem, a measurable exit and a reproducible test. Land the [32 changes](#implementation-commits) behind disabled defaults. A checkpoint remains open until all its listed checks and prerequisites pass. The two-cell integration fixture starts in Wave 0 and grows through all four waves.

| Wave | Batches | First usable result | Dependency |
|---|---|---|---|
| 0 · 79.0 | A0, A1 | Authoring defaults, conservative multi-view extraction and a CPU reference | Baseline and fixtures |
| 1 · 79.1 | B1, B2 | Measured instance rejection on the live BVH and shadow paths | A1 reference |
| 2 · 79.2 | C1, C2 | Playable, editable and saveable streamed world in a packaged player | A0 ownership schema. C1 can develop alongside B1 using test payloads. |
| 3 · 79.3 | D1, D2 | Static HLOD, production tooling, fault recovery and release evidence | B2 render contracts and C2 lifecycle |

### Wave 0 — Visibility, ownership and reference tests

- [x] **M50-A0.1** · C50-01 · SceneData, Scene, Renderer. Define the world UUID, layer table, group policy, source settings, save policy, `HLODProxyComponent`, `MaxDrawDistance`, `MinScreenSizePx`, `HLODParticipation` and `WorldPartitionLayer`. Extend passive and reflected M25 codecs, copy/Play snapshots, `RenderMeshInstance`, settings, quality presets and memory domains. Round-trip legacy and new documents, preserve unknown passive sections, prove defaults on an old scene and reject invalid fields. Create the two-cell fixture with explicit expected ownership.
- [x] **M50-A0.2** · C50-02 · [SceneExtraction](../../../Engine/SceneRendering/src/SceneExtraction.cpp) and [SceneSpatialGrid](../../../Engine/Scene/include/Kite/SceneSpatialGrid.hpp). Add opt-in union queries for required views, tracked arena scratch, conservative bounds and an always-included set. Compare stable ID sets per view against a full scan. Test 4,095, 4,096 and 4,097 active meshes, missing bounds, a behind-camera shadow caster, reflections, DDGI, RT and selection. Force scratch overflow and verify fallback.
- [x] **M50-A1.1** · C50-03 · [SceneDrawListBuilder](../../../Engine/SceneRendering/src/Passes/SceneDrawListBuilder.cpp). Evaluate conservative distance and projected extent before expensive material work where safe. Handle LWC, WPO, spline and M51 displacement, orthographic views, scale and threshold ties. Record mutually exclusive reasons, reference-scan fallbacks and per-view counts. Reproduce the 1.684 px off-axis case from [§4.1](ARCHITECTURE.md#41-authoring-and-conservative-visibility).
- [x] **M50-A1.2** · C50-01–03 · Tests. Complete `KiteM50CullingContractsAndBroadphaseTests` introduced in 01. Run 100,000 entities in dense, sparse and large-extent layouts at 0 and ±50 km, camera cuts, snapped origins and moving hierarchies. Require no missed reference contributors, matching final eligible IDs, no steady-state grid heap allocations after warmup and per-stage timings. Keep the reference path selectable for every later comparison.

### Wave 1 — GPU admission, occlusion and fallback

- [x] **M50-B1.1** · C50-04 · [GPUInstanceStream](../../../Engine/SceneRendering/src/GPUInstanceStream.cpp), delta upload and indirect culler. Add `GPUInstanceCullMeta` with a 16 B stride alongside unchanged 256 B instances. Add explicit layout reflection, neutral bindings, graph declarations and `GPUFrustumLODCull` tests. Compare full versus delta bytes after metadata-only edits, instance reorder, growth, slot reuse and removal. Verify foliage and legacy scenes remain unchanged.
- [x] **M50-B1.2** · C50-05 · [DAG selection](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass_DAGSelect.cpp), [BVH traversal](../../../Engine/Resources/Shaders/BVHTraverseLevel.hlsl) and [VSM](../../../Engine/Resources/Shaders/VSMClusterCull.hlsl). Implement and compare rejection inside `CSSeedRootQueue` and a compacted `DispatchIndirect` path. Wire the instance history/current Hi-Z retest in the real frame graph. Test legacy CDAG, discrete, multi-submesh, shadow, forward and overflow routes. Verify recovery on the first frame after disocclusion. Capture actual queue counters and root writes.
- [x] **M50-B2.1** · C50-06 · Rendering telemetry. Export delayed per-view, per-generation counters, queue depth, admitted and fallback work, timestamps and rejection reasons without a synchronous readback. Prototype the optional Bayer transition only at coverage-writing stages. Verify depth, velocity and object IDs for the atomic fallback when any path lacks coverage support.
  - **Verified scope.** The renderer uses the atomic switch. The optional Bayer fade remains disabled because the required passes lack a common coverage mask. The synthetic test covers matching silhouettes and the motion reset. Live partition handoff and dissimilar proxy silhouettes still require suite D.
- [x] **M50-B2.2** · C50-04–06 · Tests. Complete `KiteM50GPUInstancePreCullTests` and its GPU cases introduced in 07–08. Run the 100K rejection, all-visible and capacity fixtures below on D3D12 and Vulkan. Archive an A/B comparison including barriers, transfers and fallback work. Select the safe path with the lowest measured end-to-end cost. No final reject may emit traversal roots, selected clusters or fallback draws. Pass the ABI, shader and image gates.

### Wave 2 — Live streaming, saves, cooking and Editor safety

**Implementation and acceptance.** The ten commits below deliver the current implementation. [Suite C and the packaged fixture](IMPLEMENTATION_LOG.md#wave-2-verification) cover cell discovery, hierarchy publication, edits, eviction and recovery. The checklist for individual commits tracks delivery. Checkpoints remain open wherever a required integration or release workload still needs evidence.

- C1.1 covers complete hierarchies and injected failures. Production subsystem receipt coverage remains open. The current traversal exceeds the pump budget.
- C1.2 covers the source API, keyed region edits and a disposable Play copy. A driven vehicle, actual plugin unload, the Editor walkthrough and per-user save controls remain open.
- C2.1 covers the deterministic fixtures, v1 regression, cancellation at the final publication boundary and Strict VFS. Complete dependency closure across production content and mandatory plugin providers remain open.
- C2.2 covers the packaged grid with two layers, an unavailable optional plugin, rigid bodies and fresh-process restore. The delayed representation test uses an injected provider. A continuous high-speed route with the complete subsystem inventory remains open.

- [ ] **M50-C1.1** · C50-07 · [WorldPartitionSystem](../../../Engine/Scene/src/WorldPartitionSystem.cpp). Build the sparse index, multi-source scheduler, reservations, cancellable worker reads and transaction state machine. Land inactive staging, two-pass UUID binding, readiness receipts and bounded teardown separately. Use synthetic two-cell payloads before Cooker integration. Inject failure at every transition, including duplicate UUIDs, scene reload, out-of-order reads and shutdown during activation. Verify exactly-once subsystem cleanup and no partial publication.
- [ ] **M50-C1.2** · C50-08 · Scene, Runtime and Editor. Wire one tick owner, CameraDirector fallback, source and layer controls, destination readiness, pins and plugin adapters. Add persistence codecs, movement between owners, tombstones, save generations and restore. Isolate Play and preview state. Test a vehicle crossing a loading boundary, two distant sources, persistent and resettable objects, a soft reference losing its target, partial-region Save As, failed save, undo and Play Exit.
- [ ] **M50-C2.1** · C50-09 · Core and Cooker. Implement the shared world builder, indexed ownership graph, WPAR v2 and v1 compatibility, AlwaysLoaded root, per-world manifest and store-only KTPK v2 entries. Publish verified outputs atomically. Cook twice in different enumeration orders and compare canonical hashes. Exercise negative tile edges, two worlds with identical coordinates, dependency promotion, missing plugin, corrupt payload and local recook. Add the `world_partition` case to [verify_runtime_export.py](../../../scripts/verify_runtime_export.py).
- [ ] **M50-C2.2** · C50-07–09 · Tests. Complete `KiteM50WorldPartitionStreamingTests` introduced in 15 and verify real 5 × 5 Strict VFS traversal in a packaged player without loose source files. Exercise repeated eviction/re-entry, low-memory pressure, teleport rollback, a cancelled save, incompatible save revision, fresh-process restore and editor preview. Compare an independent UUID and subsystem inventory before and after each cycle. Use a delayed test proxy to exercise renderer readiness before Wave 3.

### Wave 3 — Static proxies, world tools and release

Steps 25–30 track implementation and fixture checks. All four Wave 3 checkpoints remain open for the full production coverage and release checks described below. The [guide](../../guides/OPEN_WORLD_GUIDE.md) covers the current Tier 0 path. The [implementation log](IMPLEMENTATION_LOG.md#wave-3-implementation-and-measured-results) lists limitations.

- [ ] **M50-D1.1** · C50-10 · Core and Cooker. Implement the typed static HLOD container and `StaticMeshHLODBaker` for Tier 0 and optional Tier 1. Bake and validate a mixed district, a mirrored transform, UV seams, shared borders, a mutable building and a neighboring terrain proxy. Rebuild only affected coverage and ancestors after a material, transform or mesh edit. Verify type separation, stale detection, cache hits and the geometry and appearance gates.
- [ ] **M50-D1.2** · C50-11 · Scene, SceneRendering and Editor. Connect render readiness receipts, immutable snapshot leases, forward/reverse handoffs, selection and shadow invalidation. Add the World Partition panel, build command, debug views and profiler. Delay texture and geometry readiness, reject a snapshot, retire frames out of order and toggle a layer during a swap. Verify no missing or duplicate coverage, stale proxy resurrection or early release.
- [ ] **M50-D2.1** · C50-10–12 · Cooker and Tests. Register `ShaderPrewarmer::AuditM50OpenWorldShaders`, positive and negative H001–H004 fixtures in `KiteCookerLintTests`, and the full release profile for `KiteM50OpenWorldScaleScorecardTests` introduced in 25–26. Run a packaged proxy handoff, inspect both shader backends and script the fault matrix. Compare full, incremental and cancelled Editor builds with a clean headless cook.
- [ ] **M50-D2.2** · C50-12 · Release. Run the complete verification sequence, manual Editor walkthrough and measured Release profiles. Archive evidence and document recovery procedures. Mark [ROADMAP.md](../../../ROADMAP.md) and the [milestone index](../README.md) Completed only after the release decision passes. Record deferred optional work explicitly.

## Implementation commits

The 32 planned commits divide the existing 16 checkpoints into reviewable changes. Each ID is stable across rebases. The number suggests a landing order. **Requires** lists the direct prerequisites by their two-digit suffix. Follow the [subsystem boundaries](ARCHITECTURE.md#commit-ownership) and the [compatibility policy](ARCHITECTURE.md#selective-backward-compatibility) for every entry.

| Wave | First batch | Second batch | Total |
|---|---|---|---:|
| 0 | [A0](#batch-a0) · 01–03 (3) | [A1](#batch-a1) · 04–06 (3) | 6 |
| 1 | [B1](#batch-b1) · 07–10 (4) | [B2](#batch-b2) · 11–14 (4) | 8 |
| 2 | [C1](#batch-c1) · 15–19 (5) | [C2](#batch-c2) · 20–24 (5) | 10 |
| 3 | [D1](#batch-d1) · 25–28 (4) | [D2](#batch-d2) · 29–32 (4) | 8 |

**Parallel work.** After 02, the visibility path (03–14) and the streaming path (15–24) can proceed independently. After 15, Core and Cooker work on 20–21 can use synthetic inputs while 16–19 finish the live lifecycle. Join at 22 for the player export and at 25 for integrated HLOD. Use disjoint implementation files and combine test registrations additively. Check every prerequisite on the integrated revision.

**How to accept one change.** Use the proposed Git subject and include the ID in the commit body. File lists name the main integration points. Add the corresponding test in the same change, including build registration and any new implementation units. Load the [PowerShell helpers](#per-commit-verification), run the indicated command, then check the row’s specific assertions. The fixtures must report which assertions ran. A successful build alone, a skipped mandatory backend or absent evidence leaves the box open. For a failure, retain the reproducer and rerun the failed case after correction. Repeat dependent checks when their inputs change.

Keep the checklist and checkpoint status together. Check a box only after recording the ID, resulting SHA, dependency revisions, configuration, command, observed results and artifact path in the milestone log. Aggregate that log into the closure report without amending a commit merely to include its own SHA. For the final documentation change, record the published SHA in the external run log. Unchecked rows have no accepted result.

### Batch A0

**Authoring and candidate sets**

- [x] **M50-COMMIT-01** · M50-A0.1 · Requires baseline · `Invoke-KiteM50Step 1`
  - `feat(m50): define world identity and layer policies`
  - SceneData — `WorldPartition.hpp`, `SceneDataDocument.cpp`, `Tests/CMakeLists.txt`
  - **Acceptance.** Create suite A with a two-cell fixture. Round-trip world and layer IDs, defaults and passive sections. Reject duplicate layer IDs and invalid radii without editing the input.
- [x] **M50-COMMIT-02** · M50-A0.1 · Requires 01 · `Invoke-KiteM50Step 2`
  - `feat(m50): reflect mesh visibility and proxy metadata`
  - Scene — `Components.hpp`, `SceneComponentCodecs.cpp`, `RenderWorld.hpp`, `SceneRenderSettings.hpp`, `RenderQualityPreset.cpp`, `MemoryTelemetry.hpp`
  - **Acceptance.** Legacy scenes load with unchanged defaults. New mesh overrides and proxy keys survive copy, Play and serialization. The existing cell memory gauge is registered once.
- [x] **M50-COMMIT-03** · M50-A0.2 · Requires 02 · `Invoke-KiteM50Step 3`
  - `feat(m50): gather conservative candidates across views`
  - Scene and SceneRendering — `SceneSpatialGrid.hpp`, `SceneSpatialGrid.cpp`, `SceneExtraction.cpp`
  - **Acceptance.** For 4,095, 4,096 and 4,097 meshes match full-scan contributor IDs per view. Preserve unseen casters, capture and RT contributors. Force missing bounds and scratch exhaustion without lost IDs.

### Batch A1

**CPU decisions and reference tests**

- [x] **M50-COMMIT-04** · M50-A1.1 · Requires 03 · `Invoke-KiteM50Step 4`
  - `feat(m50): bound projected size in camera space`
  - SceneRendering — `SceneDrawListBuilder.cpp`, `SceneDrawListBuilder.hpp`
  - **Acceptance.** Retain the 1.684 px sphere at 1.5 px, threshold ties and near-plane crossings. Reject known distant and tiny bounds. Verify both orthographic and perspective inputs.
- [x] **M50-COMMIT-05** · M50-A1.1 · Requires 04 · `Invoke-KiteM50Step 5`
  - `feat(m50): preserve deformed bounds and account for culling`
  - SceneRendering — `SceneExtraction.cpp`, `SceneDrawListBuilder.cpp`, `RHISceneRenderer.hpp`
  - **Acceptance.** WPO, nonuniform scale, spline motion and M51 displacement remain visible against the reference. Unique-object counts reconcile across the broadphase, reject reasons and survivors.
- [x] **M50-COMMIT-06** · M50-A1.2 · Requires 05 · `Invoke-KiteM50Step 6`
  - `test(m50): verify grid parity and extraction cost at scale`
  - Tests — `Test_M50CullingContractsAndBroadphase.cpp`
  - **Acceptance.** Complete the A fixtures for 100K meshes at 0 and ±50 km with no missed contributors, zero warmed grid heap allocations and a timing report for every layout.

### Batch B1

**GPU records and admission**

- [x] **M50-COMMIT-07** · M50-B1.1 · Requires 06 · `Invoke-KiteM50Step 7`
  - `feat(m50): upload versioned culling metadata per instance`
  - Renderer and SceneRendering — `GPUInstanceData.hpp`, `GPUInstanceStream.cpp`, `GPUInstanceStream_Delta.cpp`, `Tests/CMakeLists.txt`
  - **Acceptance.** Create suite B. Assert 256/32/16 B layouts and matching offsets. Full and delta output must agree after edits, reordering, growth, removal and reuse.
- [x] **M50-COMMIT-08** · M50-B1.1 · Requires 07 · `Invoke-KiteM50Step 8`
  - `feat(m50): bind culling metadata on indirect paths`
  - SceneRendering and shaders — `GPUIndirectCuller.cpp`, `GPUInstanceCommon.hlsli`, `GPUFrustumLODCull.hlsl`
  - **Acceptance.** Register B GPU cases. Compare indirect survivors to the oracle on both backends, including neutral bindings and foliage. Require valid graph barriers, zero new graphics root DWORDs and ≤64 total.
- [x] **M50-COMMIT-09** · M50-B1.2 · Requires 08 · `Invoke-KiteM50Step 9`
  - `feat(m50): compare fused BVH seeding and compacted dispatch`
  - SceneRendering and shaders — `GPUClusterDAGSelector.cpp`, `GPUClusterDAGSelector_RecordAndQueries.cpp`, `BVHTraverseLevel.hlsl`, `ClusterDAGInstancePreCull.hlsl`
  - **Acceptance.** Both strategies preserve instance, material and submesh identities. Empty compacted inputs schedule no traversal. Hard rejects in the live seed path admit no roots or draws.
- [x] **M50-COMMIT-10** · M50-B1.2 · Requires 09 · `Invoke-KiteM50Step 10`
  - `feat(m50): retest deferred instances and protect shadow coverage`
  - SceneRendering and shaders — `VisibilityBufferScenePass_DAGSelect.cpp`, `VisibilityBufferScenePass_RasterStages.cpp`, `VSMClusterCull.hlsl`, `VSMPageCache.cpp`
  - **Acceptance.** Trace both Hi-Z phases. Reveal a previously hidden object on its first visible frame. Off-camera and displaced shadow casters survive. Route excess inputs through a verified split or fallback.

### Batch B2

**Retests, telemetry and validation**

- [x] **M50-COMMIT-11** · M50-B2.1 · Requires 10 · `Invoke-KiteM50Step 11`
  - `feat(m50): trace instance retests and queue pressure`
  - SceneRendering — `GPUClusterDAGSelector_RecordAndQueries.cpp`, `RHISceneRenderer.hpp`, `RHISceneRendererPasses_FinalizeTelemetry.cpp`
  - **Acceptance.** Counters reconcile per view and generation after delayed readback. Camera cuts, stale history and retest overflow keep uncertain candidates. Confirm no blocking frame-path readback.
- [x] **M50-COMMIT-12** · M50-B2.1 · Requires 11 · `Invoke-KiteM50Step 12`
  - `feat(m50): guard depth and motion during visibility transitions`
  - Shaders and SceneRendering — `ForwardPBR.hlsl`, `VisibilityBufferScenePass_RasterStages.cpp`, coverage-writing raster variants
  - **Acceptance.** Test atomic transitions with a synthetic proxy on both APIs. If fades are enabled, require complementary depth-writing coverage. Unsupported variants must select the atomic switch with correct motion and IDs.
- [x] **M50-COMMIT-13** · M50-B2.2 · Requires 12 · `Invoke-KiteM50Step 13`
  - `test(m50): exercise instance capacity and fallback routes`
  - Tests — `Test_M50GPUInstancePreCull.cpp`
  - **Acceptance.** Capture 131,071, 131,072 and 131,073 input cases plus forced queue limits. Match safe reference IDs with zero drops and zero double draws. Report all fallback work.
- [x] **M50-COMMIT-14** · M50-B2.2 · Requires 13 · `Invoke-KiteM50Step 14`
  - `perf(m50): select the measured instance rejection path`
  - SceneRendering and Tests — `VisibilityBufferScenePass_DAGSelect.cpp`, `Test_M50GPUInstancePreCull.cpp`
  - **Acceptance.** Archive both 100K layouts, both backends and the M51 integration check. Require ≥10× selected-cluster reduction in the rejection case, a measured GPU gain, ≤5% all-visible regression and the image gate.

### Batch C1

**Live ownership and persistence**

- [x] **M50-COMMIT-15** · M50-C1.1 · Requires 02 · `Invoke-KiteM50Step 15`
  - `feat(m50): schedule sources and reserve cell budgets`
  - Scene — `WorldPartitionSystem.hpp`, `WorldPartitionSystem.cpp`, `Tests/CMakeLists.txt`
  - **Acceptance.** Create suite C with synthetic cells. Two sources, pins, layer changes and pressure produce the expected stable priority order. No pinned eviction, double charging or repeated load loop.
- [x] **M50-COMMIT-16** · M50-C1.1 · Requires 15 · `Invoke-KiteM50Step 16`
  - `feat(m50): stage cancellable world partition reads`
  - Scene — `WorldPartitionSystem.cpp`, `WorldPartitionSystem_Staging.cpp`
  - **Acceptance.** Inject reordered reads, duplicate callbacks, corruption, reload and shutdown. Reject stale completions, release every reservation and prove the live registry is unchanged before publication.
- [x] **M50-COMMIT-17** · M50-C1.1 · Requires 16 · `Invoke-KiteM50Step 17`
  - `feat(m50): publish and retire owned groups transactionally`
  - Scene — `WorldPartitionSystem_Lifecycle.cpp`, `Scene.cpp`, `ScenePhysicsBridge.cpp`, `SceneNavigationBridge.cpp`, `SceneAudioBridge.cpp`
  - **Acceptance.** Exercise every failure boundary including duplicate UUIDs. Verify two-pass binding, capped spawns and retirements, zero partial publication and one matching release for each subsystem registration.
- [x] **M50-COMMIT-18** · M50-C1.2 · Requires 17 · `Invoke-KiteM50Step 18`
  - `feat(m50): connect runtime streaming and isolated editor preview`
  - Runtime, Scene and Editor — `RuntimeLayer.cpp`, `CameraDirector.cpp`, `EditorSession.cpp`, `PlayModeController.cpp`
  - **Acceptance.** One tick owner handles camera fallback, source removal and teleport rollback. Check vehicle support, plugin leases, soft links and Play Exit. Save As and undo must preserve unedited regions in the two-cell fixture.
- [x] **M50-COMMIT-19** · M50-C1.2 · Requires 18 · `Invoke-KiteM50Step 19`
  - `feat(m50): journal world changes across ownership transfers`
  - Scene and Runtime — `WorldPartitionSystem_Persistence.cpp`, `SceneSerializer.cpp`, `RuntimeLayer.cpp`
  - **Acceptance.** Move an actor, destroy a collectible, evict, save and restart. Verify one owner, retained tombstone and resettable defaults. Simulate full storage, an interrupted write and an incompatible save without losing the last good generation.

### Batch C2

**Files, cooking and recovery**

- [x] **M50-COMMIT-20** · M50-C2.1 · Requires 15 · `Invoke-KiteM50Step 20`
  - `feat(m50): version cell records and retain legacy readers`
  - Core — `WorldPartitionContainer.hpp`, `WorldPartitionContainer.cpp`
  - **Acceptance.** Round-trip WPAR v2 with checked bounds and hashes. Read the original v1 payload without auto-spawning. Reject bad lengths, unknown mandatory sections and mismatched identities before publication.
- [x] **M50-COMMIT-21** · M50-C2.1 · Requires 20 · `Invoke-KiteM50Step 21`
  - `feat(m50): partition authored groups into deterministic manifests`
  - Cooker — `WorldPartitionBuilder.cpp`, `CookGraphBuilder.cpp`, `ProjectCooker.cpp`
  - **Acceptance.** Shuffle enumeration twice and require identical canonical hashes. Test negative boundaries, spanning prefab, hard-reference promotion, duplicate ownership, missing plugins and two worlds with equal coordinates.
- [x] **M50-COMMIT-22** · M50-C2.1 · Requires 21 and 19 · `Invoke-KiteM50Step 22`
  - `feat(m50): package revisioned worlds for strict VFS`
  - Cooker and export tools — `ProjectCooker.cpp`, `scripts/verify_runtime_export.py`
  - **Acceptance.** Add the world_partition export case. Inspect KTPK v2 store-only entries, dependencies and actual player reads without loose sources. A cancelled publish leaves the previous generation bootable.
- [x] **M50-COMMIT-23** · M50-C2.2 · Requires 22 · `Invoke-KiteM50Step 23`
  - `test(m50): verify state recovery and partial editing under faults`
  - Tests and Editor — `Test_M50WorldPartitionStreaming.cpp`, `EditorSession.cpp`, `PlayModeController.cpp`
  - **Acceptance.** Replay load failures, half budgets, pins and save conflicts on cooked content. Compare UUIDs, links, passive sections, undo, dirty flags and handles across unload, partial Save As and Play Exit.
- [x] **M50-COMMIT-24** · M50-C2.2 · Requires 23 · `Invoke-KiteM50Step 24`
  - `test(m50): verify packaged traversal and fresh-process recovery`
  - Tests and export tools — `Test_M50WorldPartitionStreaming.cpp`, `scripts/verify_runtime_export.py`
  - **Acceptance.** Finish the 5 × 5 packaged loop, remote jumps and restart with real subsystem inventory. Require no leaked receipts, no lost state and no unsafe spawn. Exercise delayed readiness using a test proxy.

### Batch D1

**Static proxies and Editor tools**

- [x] **M50-COMMIT-25** · M50-D1.1 · Requires 14 and 24 · `Invoke-KiteM50Step 25`
  - `feat(m50): cook typed static HLOD geometry and coverage`
  - Core and Cooker — `StaticHLODContainer.hpp`, `StaticHLODContainer.cpp`, `StaticMeshHLODBaker.cpp`, `Tests/CMakeLists.txt`
  - **Acceptance.** Create suite D. Distinguish SHLD from terrain HLOD. Verify stable coverage IDs, mirrored winding, border preservation, exclusions and deterministic Tier 0 geometry. Reject wrong reader and unsupported versions.
- [x] **M50-COMMIT-26** · M50-D1.1 · Requires 25 · `Invoke-KiteM50Step 26`
  - `feat(m50): bake proxy atlases and invalidate dependent tiers`
  - Cooker and Tests — `StaticMeshHLODBaker.cpp`, `TextureCooker.cpp`, `DerivedCacheStore.cpp`, `Test_M50OpenWorldScaleScorecard.cpp`
  - **Acceptance.** Register D GPU cases. Meet the proxy error, silhouette and color limits on both backends. No-op recook reuses identical output. Mesh or material edits invalidate exactly the affected groups and enabled ancestors.
- [x] **M50-COMMIT-27** · M50-D1.2 · Requires 26 · `Invoke-KiteM50Step 27`
  - `feat(m50): switch HLOD through accepted render snapshots`
  - Scene and SceneRendering — `WorldPartitionSystem_HLOD.cpp`, `SceneExtraction.cpp`, `RenderSnapshotQueue.cpp`, `VSMPageCache.cpp`
  - **Acceptance.** Delay geometry and texture uploads, reject a snapshot, toggle layers and reverse direction. Observe zero gaps or duplicates in required coverage, no stale resurrection and no release before fences.
- [x] **M50-COMMIT-28** · M50-D1.2 · Requires 27 · `Invoke-KiteM50Step 28`
  - `feat(m50): expose world editing and streaming diagnostics`
  - Editor and EditorUI — `EditorMenuBar.cpp`, `EditorSession.cpp`, `ViewportController.cpp`, `ProfilerPanel.cpp`
  - **Acceptance.** Add the Editor verification switch. Exercise region commands, layer overrides, debug views, cancel and undo. Preserve source data on failure and trace one blocked group from source through snapshot.

### Batch D2

**Shipping checks and evidence**

- [x] **M50-COMMIT-29** · M50-D2.1 · Requires 28 · `Invoke-KiteM50Step 29`
  - `feat(m50): validate world products and prewarm shader variants`
  - Cooker and Tests — `AssetLinter_OpenWorld.cpp`, `ShaderPrewarmer_OpenWorld.cpp`, `Test_CookerLint.cpp`
  - **Acceptance.** Prove positive and negative H001–H004 diagnostics and clean W004–W006 regression fixtures. Validate all shipping DXIL/SPIR-V variants, descriptor layouts and root budgets. Repeat the M51 checks.
- [x] **M50-COMMIT-30** · M50-D2.1 · Requires 29 · `Invoke-KiteM50Step 30`
  - `test(m50): automate the open-world scorecard and packaged faults`
  - Tests and export tools — `Test_M50OpenWorldScaleScorecard.cpp`, `scripts/verify_runtime_export.py`
  - **Acceptance.** Implement the release CLI and record schema. Test actual packaged forward and reverse swaps, fault replay and independent counters. Match headless and Editor hashes. Cancellation must preserve the prior build.
- [ ] **M50-COMMIT-31** · M50-D2.2 · Requires 30 · `Invoke-KiteM50Step 31`
  - `test(m50): record integrated release evidence on both backends`
  - Tests and reviews — `M50_OPEN_WORLD_SCORECARD.md`, captured run manifest
  - **Acceptance.** Run the full release block and Editor walkthrough. Archive three 1,000-frame trials per API, all mandatory suites and independent image, memory and timing checks. No missing runs or failed budgets.
- [ ] **M50-COMMIT-32** · M50-D2.2 · Requires 31 · `Invoke-KiteM50Step 32`
  - `docs(m50): publish the world guide and close verified gates`
  - Documentation — `OPEN_WORLD_GUIDE.md`, `M50_CLOSURE_REPORT.md`, `PLAN.md`, `ARCHITECTURE.md`, `ROADMAP.md`, `docs/milestones/README.md`
  - **Acceptance.** Audit evidence against the tested revision. Confirm all preceding entries, all 16 checkpoints including this review, 12 requirements, 10 gates and no mandatory NOT RUN. Publish the guide and align every status only on success.

## 3. Requirement traceability

The labels below map to the four planned executable targets. Each target has a CPU entry. GPU-capable executables also register distinct validation cases for D3D12 and Vulkan. Use CTest labels `m50` plus `cpu` or `gpu`. The base CPU test names equal their executable names. From commit 06, suite A also has three mandatory serial CPU cases with suffixes `_dense`, `_sparse` and `_large`. Each creates 100,000 mesh entities and exercises all three camera positions. B and D each register the suffixes `_GPU_D3D12` and `_GPU_Vulkan`. Keep routine smoke runs short and opt into the full release workloads separately.

| Suite | Executable | Fixture owner |
|---|---|---|
| A | `KiteM50CullingContractsAndBroadphaseTests` | `Tests/src/Test_M50CullingContractsAndBroadphase.cpp` |
| B | `KiteM50GPUInstancePreCullTests` | `Tests/src/Test_M50GPUInstancePreCull.cpp` |
| C | `KiteM50WorldPartitionStreamingTests` | `Tests/src/Test_M50WorldPartitionStreaming.cpp` |
| D | `KiteM50OpenWorldScaleScorecardTests` | `Tests/src/Test_M50OpenWorldScaleScorecard.cpp` |

| ID | Required result | Owning checkpoints | Architecture | Evidence | Status |
|---|---|---|---|---|---|
| `C50-01` | Backward-compatible metadata, world settings and codecs | M50-A0.1, M50-A1.2 | §3, §4.1 | A, C | A and C fixtures passed |
| `C50-02` | Multi-view grid parity and bounded scratch | M50-A0.2, M50-A1.2 | §4.1 | A, D | A passed, D used the grid without fallback, district masks pending |
| `C50-03` | Conservative LWC distance and screen thresholds, CPU counters | M50-A1.1, M50-A1.2 | §4.1 | A, B | A and B passed |
| `C50-04` | GPU ABI, full/delta parity and indirect instance culling | M50-B1.1, M50-B2.2 | §4.2 | B | B passed |
| `C50-05` | Real BVH seed rejection, two-phase recovery, VSM and overflow | M50-B1.2, M50-B2.2 | §4.2 | B, D | B passed, full-scene shadow comparison pending |
| `C50-06` | Reconciled GPU counters and safe optional transitions | M50-B2.1, M50-B2.2 | §4.2, §4.4 | B, D | B and D fixture counters passed, production coverage pending |
| `C50-07` | Bounded activation, failure recovery and complete retirement | M50-C1.1, M50-C2.2 | §4.3.2–4.3.3 | C, D | Hierarchy fixtures passed, pump p99 failed |
| `C50-08` | Live sources, layer control, plugins, persistence, Runtime and Editor | M50-C1.2, M50-C2.2 | §4.3–4.5 | C, Editor walkthrough | C passed for source, journal and preview fixtures, walkthrough pending |
| `C50-09` | Deterministic ownership, WPAR v2, compatibility and packaged VFS | M50-C2.1, M50-C2.2 | §4.3.1 | C, export | C and packaged grid passed, production dependency coverage pending |
| `C50-10` | Static HLOD baking, appearance and incremental invalidation | M50-D1.1, M50-D2.1 | §4.4 | D, lint | Tier 0 fixtures passed, mixed district pending |
| `C50-11` | Render-ready coverage, editing, diagnostics and recovery | M50-D1.2, M50-D2.1 | §4.4–4.5 | D, Editor walkthrough | Automated checks passed, human review pending |
| `C50-12` | Shader and lint checks, dual-backend scorecard, export and closure | M50-D2.1, M50-D2.2 | §4.5 | D, lint, architecture, export | Timings failed, release on hold |

## 4. Acceptance workloads

### Fixtures and independent oracles

Store fixture generators, expected IDs and scripted camera paths under version control. Derive expected membership from source records and a separate geometric reference. Comparing two backends running the same algorithm cannot detect a shared error.

| Fixture | Required exercise and evidence |
|---|---|
| Legacy and two-cell | Render an unchanged small scene with all M50 options off. Compare serialized defaults, IDs, images and timing. In a second scene place a prefab across x = 0, an always-loaded source, a soft link, collider, navigation obstacle, looping sound, script, delayed material and persistent collectible. Cross both ways, delete the collectible, move an actor, save and reload. Assert one owner, no duplicate callbacks, no resurrection and unchanged unseen data. |
| Visibility 100K | Use separate all-visible and rejection layouts. In the rejection layout use equal-cost, single-submesh objects with 5% visible, 25% outside policy distance, 25% subpixel, 20% outside frustum and 25% fully hidden by an opaque occluder. Construct disjoint final reasons. Freeze camera, LOD and input order. Compare against the same admitted inputs with the tested instance filters bypassed, retaining downstream cluster tests. Record a GPU-only feed and a separate real frame path. |
| Capacity and deformation | Exercise 131,071, 131,072 and 131,073 DAG inputs, multi-submesh expansion, recycled slots and forced small node, draw and deferred buffers. Compare rendered IDs against a safe batched reference. Include displaced M51 silhouettes, foliage, WPO, cutouts, transparent fallback, virtual pages, camera cuts and moving occluders. |
| Packaged 5 × 5 | Use 256 m cells spanning 1.28 km per side. Traverse a 10 km **cumulative loop through populated cells**, plus a separate excursion into empty coordinates and jumps to ±50 km. Include two anchors, two layers, shared terrain/foliage resources and one unavailable optional plugin. Inspect the archive directory and actual player reads, UUIDs, collision, shadows, audio, navigation and state after restart. |
| Fault injection | Delay each asynchronous stage. Cancel during activation, duplicate a completion, corrupt a cell, remove an atlas, fail an upload, invalidate history, reject a snapshot, force memory pressure, interrupt a save and close a scene during I/O. Replay with different worker completion orders. For identical final demand and inputs require identical settled owner sets, hashes and state. Record any allowed timing differences. |
| Open world 1M | Deterministically distribute 1,000,000 authored objects across 16 × 16 populated cells, with 64 cells of 3,907 and 192 of 3,906. Include a dense skyline, small props, repeated instances and ordinary independent meshes. Publish a category histogram. Count procedural terrain, foliage, proxies and submeshes separately. Script street, aerial, boundary oscillation, high-speed, teleport and revisit segments. Require actual streaming, evictions and handoffs in the measured run. |

**Capacity planning.** At 128 spawns per simulation tick a uniform 3,906-entity cell needs at least 31 ticks. Four such cells need at least 123 ticks with a shared budget, or 2.05 s at 60 Hz before I/O. Use instancing, predictive reads and ready proxies, then measure the actual time to safety and time to detail. Report authored objects, loaded groups, live entities, instances, per-view candidates, DAG inputs, traversal roots, selected clusters, fallback draws and final visible IDs separately. A million authored objects is a world size, never a single-dispatch requirement.

### Desktop reference profile

The following are **proposed release targets**. The [Wave 1 measurements](IMPLEMENTATION_LOG.md#measurement-setup) cover visibility stages and deterministic frame captures. Release traversal remains open. Use the [M49 reference class](../../reviews/M49_GPU_TERRAIN_SCORECARD.md) of RTX 3070, 8 GiB VRAM and 16 hardware threads with local SSD storage. Record the exact CPU, RAM, disk, OS and driver. Publish a versioned settings manifest for 1920 × 1080 native High, 60 Hz simulation, fixed resolution, fixed exposure and random seeds, VSync off, temporal history policy and a fixed camera trace. Export the effective settings for both backends. Fix any profile change in a reviewed revision before measuring it. Never adjust gates after seeing a result without reporting both runs.

| Metric | Proposed gate on the frozen reference |
|---|---|
| Frame pacing | Measure wall-clock presentation intervals, CPU and GPU times separately. Each backend and trial must achieve p95 ≤ 16.67 ms and p99 ≤ 25 ms during continuous traversal. No streaming-attributed frame above 50 ms. Retain all outliers. Report startup and explicit loading-screen waits separately with their durations and counts. |
| Main-thread streaming | Across all sources, cap at four concurrent reads, four activation advances, 128 entity spawns and 128 retirements per simulation tick. Time-slice activation and retirement together to 2 ms per presented frame, including catch-up ticks. Record individual overruns. Require p99 ≤ 2 ms and no unbounded synchronous wait. |
| Residency | Start with a 256 MiB payload pool inside a 1 GiB partition CPU cap including staging and retirements. Cap partition-attributed GPU allocations at 1 GiB including 256 MiB proxy cache. Limit outstanding decoded data to 64 MiB, uploads to 16 MiB/frame and use 90%/75% high/low watermarks. Charge shared assets once, publish whole-process RAM/VRAM separately and respect device headroom. Exercise half-budget and impossible-budget profiles. |
| Readiness | For the scripted 30 m/s route require zero missed safety deadlines, zero cold holes and p95 request-to-detail ≤ 2 s for in-range cells under normal demand. Report cold start, cancellation and high-speed separately. A local destination ticket must become safe within 5 s in the normal teleport fixture. Injected failure must terminate with an error and the prior safe location intact by its configured deadline. |
| Visibility | Zero missing contributors against reference masks, including shadows and probes. In the 100K rejection fixture require at least 10× fewer **selected clusters before downstream culling** relative to the unfiltered input reference. Require a nonzero baseline and real GPU time improvement beyond the run-to-run noise floor. Count fallback costs and verify IDs. In the all-visible fixture cap total rendering p95 regression at 5%. |
| Compatibility | Legacy opt-out output must retain the same object IDs, state and fixed-scene coverage. Allow at most 2% p95 CPU or GPU regression in matched repeated runs, reporting the noise floor. Re-measure inconclusive comparisons. No extra per-frame allocations in the warmed grid path. |
| Images and proxies | Require D3D12/Vulkan PSNR ≥ 45 dB for matched deterministic frames using the same normalized color space and exposure. Compare static proxies separately to full detail at the nearest switch. Require projected geometric error ≤ 2 px, silhouette intersection-over-union ≥ 0.98 and mean absolute normalized RGB error ≤ 0.05 on the object mask. Inspect per-group outliers and transition frames. Zero missing or duplicate ownership samples on the coverage fixture. |
| Lifetime | After warming caches, repeat at least three complete load/evict loops, drain workers, release pins and retire GPU fences. Require zero leaked entities, requests, handles and attributable RAM/VRAM bytes against the same drained baseline. Report allocator high water and bounded cache retention separately. Fail increasing unaccounted residency, GPU validation errors or any NRI error. |

For each backend, record cold startup before warmup. Use at least 120 warmup frames and **three trials of at least 1,000 measured frames each** in Release. A trial must finish its scripted route and required transitions even if this takes more frames. Run validation separately from timing. Include all per-frame measurements, p50/p95/p99/max, peak and drained memory, time to collision and time to full detail. Retain the full dataset, frame indices and reason for each scene cut. Averages cannot override a failed backend or trial.

## 5. Verification procedure

Run from the M50 checkout in PowerShell. Use the [watchdog](../../../scripts/run_with_watchdog.py) with a 120 s inactivity limit for builds, exports, tests and captures. CPU jobs use up to eight parallel slots in the commands below. GPU work uses one slot and exclusive access to the device. Set timeouts for heavy workloads explicitly, stream real progress and fail on empty test selections. The snippets assume the project defaults with Editor, Runtime and Tests enabled.

### Existing baseline commands

```powershell
$ErrorActionPreference = 'Stop'
function Invoke-KiteM50Checked {
    python scripts/run_with_watchdog.py --msvc-env --inactivity-timeout 120 -- @args
    if ($LASTEXITCODE -ne 0) { throw "M50 verification failed with exit code $LASTEXITCODE" }
}
Invoke-KiteM50Checked cmake --preset ninja -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
Invoke-KiteM50Checked cmake --build build --config Debug -j 8 --target KiteM43WorldPartitionAndGridTests KiteM43InfiniteOpenWorldCPUTests KiteCookerLintTests KiteM44LiveVPAGAndLWCTests KiteM49TerrainContractsAndStagingTests
Invoke-KiteM50Checked ctest --test-dir build -C Debug -L cpu -j 8 --no-tests=error --output-on-failure -R '^(ArchitectureBoundaryChecks|M43WorldPartitionAndGridTests|KiteCookerLintTests|KiteM44LiveVPAGAndLWCTests|KiteM49TerrainContractsAndStagingTests)$'
Invoke-KiteM50Checked ctest --test-dir build -C Debug -L cpu -j 8 --no-tests=error --output-on-failure -V -R '^M43InfiniteOpenWorldCPUTests$'
```

### Per-commit verification

Run the baseline first. Define the two functions below and the [release function](#commands-to-support-during-implementation) once in the same PowerShell session as `Invoke-KiteM50Checked`. Suite A is registered. Later commands become runnable as their targets land. A new suite must be registered with a real passing case in its **first** change. Later commits extend it cumulatively. CPU cases start at 01, 07, 15 and 25. B and D register both GPU cases at 08 and 26 respectively. Each command builds the current suite and runs exact test names so an unavailable backend cannot be hidden by the other one.

Run the row’s checks on its actual branch with its declared prerequisites. The M51 checks at 14, 27 and 29 use the tests present at the recorded baseline. Add any new affected targets discovered on the integration revision. Follow the [M51 conflict procedure](ARCHITECTURE.md#working-alongside-m51) and keep the previous test inventory. Use a fresh output directory for each run.

```powershell
function Invoke-KiteM50Suite {
    param([string]$Target, [switch]$Gpu)
    Invoke-KiteM50Checked cmake --build build --config Debug -j 8 --target $Target
    Invoke-KiteM50Checked ctest --test-dir build -C Debug -L '^cpu$' -j 8 --no-tests=error --output-on-failure -R "^${Target}$"
    if ($Target -eq 'KiteM50CullingContractsAndBroadphaseTests') {
        foreach ($layout in 'dense','sparse','large') {
            Invoke-KiteM50Checked ctest --test-dir build -C Debug -L '^cpu$' -j 8 --no-tests=error --output-on-failure -V -R "^${Target}_${layout}$"
        }
    }
    if ($Gpu) {
        Invoke-KiteM50Checked cmake --build build --config Release -j 8 --target $Target
        $suffixes = if ($Target -like 'KiteM50*') { '_GPU_D3D12','_GPU_Vulkan' } else { '_GPU' }
        foreach ($suffix in $suffixes) {
            Invoke-KiteM50Checked ctest --test-dir build -C Release -L '^gpu$' -j 1 --no-tests=error --output-on-failure -V -R "^${Target}${suffix}$"
        }
    }
}

function Invoke-KiteM50Step {
    param([Parameter(Mandatory)][ValidateRange(1,32)][int]$Id)
    git diff --check HEAD
    if ($LASTEXITCODE -ne 0) { throw 'Review the pending diff' }
    Invoke-KiteM50Checked python scripts/check_architecture.py --root .
    if ($Id -eq 31) {
        Invoke-KiteM50Release
        return
    }
    if ($Id -eq 32) {
        foreach ($path in 'docs/reviews/M50_OPEN_WORLD_SCORECARD.md',
                          'docs/reviews/M50_CLOSURE_REPORT.md',
                          'docs/guides/OPEN_WORLD_GUIDE.md',
                          'ROADMAP.md','docs/milestones/README.md') {
            if (!(Test-Path -LiteralPath $path -PathType Leaf) -or !(Get-Item -LiteralPath $path).Length) {
                throw "Missing closure document $path"
            }
        }
        Write-Output 'Review all evidence and status links against the tested revision before closure.'
        return
    }
    $a = 'KiteM50CullingContractsAndBroadphaseTests'
    $b = 'KiteM50GPUInstancePreCullTests'
    $c = 'KiteM50WorldPartitionStreamingTests'
    $d = 'KiteM50OpenWorldScaleScorecardTests'
    if ($Id -in 18,19,22,23,24,27,28,29,30) {
        Invoke-KiteM50Checked cmake --build build --config Debug -j 8 --target KiteRuntime KiteEditor
    }
    if ($Id -in 21,22,23,24,25,26,28,29,30) {
        Invoke-KiteM50Checked cmake --build build --config Debug -j 8 --target KiteCooker
    }
    if ($Id -le 6) { Invoke-KiteM50Suite $a }
    elseif ($Id -le 14) { Invoke-KiteM50Suite $b -Gpu:($Id -ge 8) }
    elseif ($Id -le 24) { Invoke-KiteM50Suite $c }
    else { Invoke-KiteM50Suite $d -Gpu:($Id -ge 26) }

    if ($Id -in 14,27,29) {
        Invoke-KiteM50Suite $a
        if ($Id -ne 14) { Invoke-KiteM50Suite $b -Gpu }
        Invoke-KiteM50Suite KiteM51MaterialContractsAndImporterTests
        Invoke-KiteM50Suite KiteM51MaterialParallaxParityTests -Gpu
        Invoke-KiteM50Suite KiteM51UEFidelityTests -Gpu
        Invoke-KiteM50Suite KiteM51TessellationAndTerrainSyncTests -Gpu
        Invoke-KiteM50Suite KiteM51MaterialScorecardTests -Gpu
    }
    if ($Id -in 20,24,29) {
        Invoke-KiteM50Checked cmake --build build --config Debug -j 8 --target KiteM43WorldPartitionAndGridTests
        Invoke-KiteM50Checked ctest --test-dir build -C Debug -L cpu -j 8 --no-tests=error --output-on-failure -R '^M43WorldPartitionAndGridTests$'
    }
    if ($Id -eq 29) {
        Invoke-KiteM50Suite KiteCookerLintTests
        Invoke-KiteM50Checked cmake --build build --config Debug -j 8 --target KiteM43InfiniteOpenWorldCPUTests
        Invoke-KiteM50Checked ctest --test-dir build -C Debug -L cpu -j 8 --no-tests=error --output-on-failure -V -R '^M43InfiniteOpenWorldCPUTests$'
    }
    $out = "build/m50_step_${Id}_$([guid]::NewGuid().ToString('N'))"
    if ($Id -in 22,24,28,30) {
        Invoke-KiteM50Checked cmake --build build --config Release -j 8 --target KiteRuntime KiteEditor KiteCooker
        if ($Id -in 28,30) {
            Invoke-KiteM50Checked build/Editor/Release/KiteEditor.exe --verify-world-partition --output "$out/editor"
        }
        if ($Id -in 22,24,30) {
            Invoke-KiteM50Checked python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output "$out/export" --configuration Release --cases world_partition
        }
    }
}
```

**Wave 1 reproduction.** The registered backend checks use validation. For the full comparison, run the following after Step 14 in the same PowerShell session, serially on an idle GPU. Each benchmark cycles the order of bypass, fused and compacted dispatch. It warms up each mode for 120 frames per layout, then measures three consecutive 1,000-frame blocks. Frame captures use the renderer with the minimal deterministic test settings. The performance trace measures the visibility stages on a frozen GPU feed. The release scorecard separately measures complete frames at High.

```powershell
Invoke-KiteM50Checked python scripts/check_m50_cull_layout.py
foreach ($backend in 'D3D12','Vulkan') {
    Invoke-KiteM50Checked build/Tests/Release/KiteM50GPUInstancePreCullTests.exe --frame $backend
    Invoke-KiteM50Checked build/Tests/Release/KiteM50GPUInstancePreCullTests.exe --benchmark $backend
}
Invoke-KiteM50Checked python scripts/report_m50_visibility.py --frames
Invoke-KiteM50Checked python scripts/report_m50_visibility.py --benchmark --frames
```

**Additional evidence.** At 13–14 include the capacity and 100K comparison in the B backend cases. At 22 the export case must exercise the real partitioned player. At 24 it must include save/restore and the delayed test proxy. At 30 it must use baked proxies and the full release assertions. At 31 run the Editor walkthrough in addition to the automated release function. At 32 inspect the artifact contents, verify the diff against the tested SHA contains documentation only and reconcile the release table. File existence alone cannot close M50.

### Commands to support during implementation

Define both functions below before running `Invoke-KiteM50Step 31`. Build all registered tests in both configurations and match the expected inventory before executing both labels. Archive the output directory and the revision tested. The release block stops on a broken prerequisite. A diagnostic rerun of selected commands still requires a full same-revision verification before sign-off.

```powershell
function Invoke-KiteM50Recorded {
    param([string]$Log, [string[]]$Command, [switch]$CollectTrial)
    python scripts/run_with_watchdog.py --msvc-env --inactivity-timeout 120 --log-file $Log -- @Command
    $code = $LASTEXITCODE
    if (!(Test-Path -LiteralPath $Log -PathType Leaf)) { throw "Missing log $Log" }
    if (Select-String -LiteralPath $Log -Pattern '\[NRI Error\]|RHI DEVICE_LOST|Validation Error:|VK_ERROR_DEVICE_LOST' -Quiet) {
        throw "Graphics error in $Log"
    }
    if ($code -ne 0) {
        if ($CollectTrial -and $code -eq 1 -and
            (Select-String -LiteralPath $Log -SimpleMatch '[M50] FAIL scorecard budget or transition failed' -Quiet)) {
            Write-Warning "Trial failed, preserving measurements in $Log"
            return
        }
        throw "Command failed with exit code $code in $Log"
    }
}

function Invoke-KiteM50Release {
    $runRoot = "build/m50_release_$([guid]::NewGuid().ToString('N'))"
    New-Item -ItemType Directory -Path $runRoot -ErrorAction Stop | Out-Null
    git rev-parse HEAD | Set-Content -LiteralPath "$runRoot/revision.txt" -Encoding UTF8
    if ($LASTEXITCODE -ne 0) { throw 'Could not identify the release revision' }
    foreach ($cfg in 'Debug','Release') {
        Invoke-KiteM50Checked cmake --build build --config $cfg -j 8
        $cpu = @(
            'KiteM50CullingContractsAndBroadphaseTests'
            'KiteM50GPUInstancePreCullTests'
            'KiteM50WorldPartitionStreamingTests'
            'KiteM50OpenWorldScaleScorecardTests'
            'KiteM50CullingContractsAndBroadphaseTests_dense'
            'KiteM50CullingContractsAndBroadphaseTests_sparse'
            'KiteM50CullingContractsAndBroadphaseTests_large'
        )
        $gpu = foreach ($suite in $cpu[1],$cpu[3]) {
            "${suite}_GPU_D3D12"
            "${suite}_GPU_Vulkan"
        }
        foreach ($label in 'cpu','gpu') {
            $expected = if ($label -eq 'cpu') { $cpu } else { $gpu }
            $listing = Invoke-KiteM50Checked ctest --test-dir build -C $cfg -N -L '^m50$' -L "^${label}$"
            $registered = foreach ($line in $listing) {
                if ($line -match 'Test\s+#\d+:\s+(\S+)') { $Matches[1] }
            }
            foreach ($test in $expected) {
                if ($registered -cnotcontains $test) { throw "Missing $cfg $label test $test" }
            }
        }
        Invoke-KiteM50Checked ctest --test-dir build -C $cfg -L cpu -j 8 --no-tests=error --output-on-failure
        Invoke-KiteM50Recorded -Log "$runRoot/$cfg-gpu.log" -Command @(
            'ctest','--test-dir','build','-C',$cfg,'-L','gpu','-j','1','--no-tests=error','--output-on-failure','-V'
        )
    }
    Invoke-KiteM50Recorded -Log "$runRoot/editor.log" -Command @(
        'build/Editor/Release/KiteEditor.exe','--verify-world-partition','--output',"$runRoot/editor"
    )
    Invoke-KiteM50Checked python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output "$runRoot/export" --configuration Release --cases empty vehicle spline terrain project world_partition
    $trialFailed = $false
    foreach ($backend in 'd3d12','vulkan') {
        foreach ($trial in 1..3) {
            $output = "$runRoot/scorecard/$backend/$trial"
            Invoke-KiteM50Recorded -Log "$runRoot/$backend-$trial.log" -CollectTrial -Command @(
                'build/Tests/Release/KiteM50OpenWorldScaleScorecardTests.exe','--gpu','--backend',$backend,
                '--profile','desktop-1080p','--objects','1000000','--grid','16','--warmup','120',
                '--frames','1000','--trial',"$trial",'--no-validation','--output',$output
            )
            $result = Get-Content -LiteralPath "$output/trial.json" -Raw -ErrorAction Stop | ConvertFrom-Json
            if ($result.measured_budgets_pass -ne $true -or $LASTEXITCODE -ne 0) { $trialFailed = $true }
        }
    }
    Invoke-KiteM50Checked python scripts/report_m50_world.py "$runRoot/scorecard"
    if ($trialFailed) { throw "At least one trial failed in $runRoot" }
}
```

The exported `world_partition` case must generate real content, cook it, inspect the package, launch the shipped player away from loose source assets, traverse, hand off proxy/detail, persist changes, exit, restart and verify restored state. Require assertions on actual mounted files and subsystem state. An Editor-only run or an unchanged empty template cannot satisfy this gate.

The release function checks verbose GPU and Editor logs for graphics errors even on exit 0. For a completed timing trial that misses a threshold, it collects the remaining trials before failing the set. Unexpected errors still stop the run. It invokes the independent analyzer after all six datasets exist. To repeat the audit, run `python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- python scripts/report_m50_world.py <scorecard-directory>` on the parent of `d3d12` and `vulkan`. Keep the generated cell payloads available for this audit. The analyzer checks the frame sequence, cell hashes, camera route and measured gates. It writes `summary.json` even when the measured limits fail. A failed run still contributes data and cannot be counted as a passing trial.

### Editor walkthrough

On a copy of the authored fixture, pin a district, preview streaming, select and move a boundary prefab, edit one layer and undo/redo. Save while another district is absent. Reopen in Load All and compare every UUID, reference, passive section and transform against the expected edit set. Test Save As with an independent world identity. Cancel a build and verify last-known-good hashes. Enter Play, collect an item, cross a boundary and exit. Verify editor selection, camera, pins, dirty state, source bytes and undo history are restored. Capture viewport overlays, profiler timings and a diagnosed missing proxy. Include both automation results and a human-reviewed capture.

## Release decision

**Release requires evidence for all 32 planned changes, 16 checkpoints, 12 canonical requirements and 10/10 gates. The [release review](../../reviews/M50_CLOSURE_REPORT.md) records a hold. No release score has been awarded.** Each dimension earns one point only when its mandatory evidence passes on the same candidate. A skip, missing artifact or unexecuted required case earns no point. No weighted average can compensate for lost data, missing geometry or unsafe gameplay.

| Gate | Must be demonstrated | Required evidence |
|---|---|---|
| 01 · Compatibility | Old projects, settings, ABI and opt-out cost remain within bounds | A, B and matched legacy captures |
| 02 · Visibility | Reference parity across views, off-axis and LWC cases | A and per-view ID diffs |
| 03 · GPU geometry | Production seed, shadow and retest paths pass capacity and rejection cases | B, counters and traces on both backends |
| 04 · Streaming | Multiple anchors, layers, pins, budgets and teleports behave predictably | C and scheduler timeline |
| 05 · Simulation | Complete registration, safe movement and exact cleanup under faults | C and subsystem receipt inventory |
| 06 · Persistence | Save, restart, migration, rollback and entity transfer preserve state | C and fresh-process state diffs |
| 07 · Cooking and export | Repeatable hashes, correct invalidation, lint and Strict VFS player | C, D, package audit and export logs |
| 08 · Visual continuity | Correct proxy type, quality, coverage and reverse swap under delay | D, masks and frame captures |
| 09 · Authoring | Partial edits, builds, cancellation, Play isolation and diagnosis | Editor automation and reviewed walkthrough |
| 10 · Performance and reliability | Both backend budgets, leak checks and integrated regressions pass | D, raw timings, memory ledger, shader and architecture audits |

**Closure artifacts.** Archive `docs/reviews/M50_OPEN_WORLD_SCORECARD.md` and `docs/reviews/M50_CLOSURE_REPORT.md`. Link run IDs, commit, binaries, fixture and profile hashes, commands, JSON/CSV traces, captures, before/after file lengths and a pass/fail/NOT RUN row per requirement and gate. Publish `docs/guides/OPEN_WORLD_GUIDE.md` with project setup, authoring, data layers, runtime API examples, saving, migration, budget tuning and recovery. A missing mandatory result keeps M50 open. Optional Tier 1, dither and second-vendor hardware may remain explicitly NOT RUN if disabled or unavailable. Any enabled optional feature must pass its corresponding checks.
