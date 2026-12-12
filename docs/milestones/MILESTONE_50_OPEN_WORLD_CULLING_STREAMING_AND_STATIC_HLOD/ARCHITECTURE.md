# Milestone 50 — Open-World 5-Tier Culling, Live World Partition Streaming & Static Mesh HLOD Architecture

**Status — In progress, Phase 79.0–79.3.** Four release waves, eight batches, sixteen checkpoints, [32 planned commits](#commit-ownership) and twelve canonical requirements. [PLAN.md](PLAN.md) defines the order, fixtures, acceptance thresholds and evidence. This document specifies behavior. The baseline observations refer to `58f99013`. The [implementation log](IMPLEMENTATION_LOG.md) tracks verified changes. Wave 0 covers authored metadata, CPU candidate selection, projected bounds and per-view counters. Wave 1 adds GPU admission, retests, capacity accounting and an atomic representation switch. Wave 2 adds live hierarchy streaming, gameplay saves and packaged world traversal. Wave 3 implements a bounded Tier 0 SHLD path, an Editor preview, shader and package checks and the [Release traversal](../../reviews/M50_OPEN_WORLD_SCORECARD.md). The following sections describe the target architecture. The [implementation log](IMPLEMENTATION_LOG.md#wave-3-implementation-and-measured-results) distinguishes verified behavior and open requirements.

## 1. What an open world must guarantee

A player can enter a cooked world, drive across tile boundaries, return to a changed location, teleport and reload a save. The player must have a usable simulation around them. Artists can inspect one district, edit it and save without deleting unseen districts. A missing optional proxy can cost performance. It must never change gameplay state.

| Tier | Unit of work | Decision | Output |
|---|---|---|---|
| 1. World Partition | Persistent group and cell | Which data and simulation are needed by all sources within budget? | Pinned root, resident owners, pending work and a bounded set of proxy requests |
| 2. Representation | Coverage group | Which ready geometry represents this group in this snapshot? | Full detail, static HLOD or the existing terrain/foliage representation |
| 3. Extraction and instancing | Conservatively bounded candidates | Which views need this object, and can repeated content use the existing instance path? | Stable render records with view membership and instance indices |
| 4. Instance rejection | View and instance | Can the renderer prove exclusion by policy, bounds or current depth? | Survivors and a bounded queue for uncertain occlusion |
| 5. Geometry and shading | BVH node, cluster and raster sample | Which detail is needed after instance rejection? | Nanite, discrete and forward draws, shadows, depth and motion |

**Invariants**

- Each persistent UUID has one owner within a world. A cell file, an in-flight request and a visible proxy each have different identities. Loading a cell twice must never create two live copies.
- Simulation readiness and render readiness advance independently. A player cannot use a proxy for collision. A visible group in the required coverage range has exactly one committed representation per pass, except for explicitly complementary sample masks.
- Rendering decisions cannot unload gameplay entities. Hidden gameplay objects may still provide collisions, audio or script state. Camera culling must preserve off-camera contributors to other views.
- No worker mutates the live ECS. No snapshot can dereference a retired resource. Saved gameplay changes and authored scene edits must survive eviction, errors and process restart.
- All additional work is opt-in. Old scenes default to partitioning, grid extraction, global small-feature culling and fades **off**. Explicit per-mesh thresholds work in an ordinary scene. Existing terrain, foliage, water, spline, RT and material paths retain their ownership.

## 2. Integration boundaries

Follow [architecture_rules.json](../../../scripts/architecture_rules.json). The application connects services. Lower layers expose data and events, with no upward includes.

| Owner | Contract and integration points |
|---|---|
| Core and SceneData | [WorldPartition.hpp](../../../Engine/SceneData/include/Kite/WorldPartition.hpp), [WorldPartitionContainer](../../../Engine/Core/include/Kite/WorldPartitionContainer.hpp), passive document codecs, typed IDs, manifest and save records, versioned readers, byte accounting. No renderer, live Scene, plugin implementation or UI dependencies. |
| Scene | [Scene](../../../Engine/Scene/include/Kite/Scene.hpp) owns one [WorldPartitionSystem](../../../Engine/Scene/src/WorldPartitionSystem.cpp) per world. It owns source resolution, ownership, jobs, safe publication, adapter receipts, pinning and save deltas. Integrate [SceneCommandBuffer](../../../Engine/SceneData/include/Kite/SceneCommandBuffer.hpp) at allowed mutation boundaries. No RHI or Cooker dependency. |
| Renderer and SceneRendering | [RenderWorld](../../../Engine/Renderer/include/Kite/RenderWorld.hpp) carries immutable render data. Extraction, GPU upload, view-specific visibility, proxy resource readiness, snapshot leases and retirement stay on the rendering side. Report readiness by opaque keys to the host. |
| Runtime, Editor and plugin hosts | Supply cameras, user save storage, time, readiness acknowledgements and lifecycle adapters. Use [versioned contracts](../../../Engine/PluginSDK/include/Kite/Contracts/WorldPluginContracts.hpp) for plugin work. No direct plugin object pointers in a cell. |
| Cooker and tools | Build from a [passive scene document](../../../Engine/SceneData/include/Kite/SceneDataDocument.hpp) and declared dependencies. Share partitioning, baking, validation and reporting between headless cook and Editor. The new builder must run without a live Scene, ImGui or a GPU. |

### Existing behavior that constrains the design

| Observation | Consequence |
|---|---|
| [Activation](../../../Engine/Scene/src/WorldPartitionSystem.cpp#L225) currently caches a payload. [The M43 fixture](../../../Tests/src/Test_M43WorldPartitionAndGrid.cpp#L355) uses a comment as scene delta. | Keep M43 payload compatibility tests. Add a real world with hierarchy, scripts and subsystem handles. |
| [SceneDataDocument::Deserialize](../../../Engine/SceneData/src/SceneDataDocument.cpp#L20) clears its destination. [Scene destruction](../../../Engine/Scene/src/Scene.cpp#L129) is recursive. | Decode into isolated data, merge by stable UUID and retire only owned subtrees. |
| [SceneExtraction](../../../Engine/SceneRendering/src/SceneExtraction.cpp#L662) iterates the mesh view. [VSM](../../../Engine/SceneRendering/src/VSMPageCache.cpp#L498) and [shadow depth](../../../Engine/SceneRendering/src/RHIShadowDepthAtlas.cpp#L505) consume the shared mesh list. | A main-camera query alone cannot define the shared world. |
| [The selector](../../../Engine/SceneRendering/src/GPUClusterDAGSelector.cpp#L279) compiles BVH entry points. [RecordSelect](../../../Engine/SceneRendering/src/GPUClusterDAGSelector_RecordAndQueries.cpp#L153) seeds groups of 64 threads. | Measure work at the actual seed, deferred queue and traversal. Legacy shader compilation is insufficient runtime evidence. |
| [The existing cooker](../../../Engine/Cooker/src/ProjectCooker.cpp#L1567) can package supplied cells. [Terrain](../../../Engine/Cooker/src/TerrainCooker.cpp#L1033) already produces HLOD payloads. | Add automatic partitioning and a distinct static HLOD type. Retain legacy paths and readers. |

## Selective backward compatibility

**Direction.** The M50 editor and player must consume supported earlier authoring data. An older editor opening a newly authored partitioned world is outside this guarantee. Preserving a project means preserving user content and behavior. Generated caches may be replaced. Test copies from the pre-M50 baseline and the M51 integration revision with partitioning disabled first.

| Boundary | Required behavior | Allowed change and recovery | Prove at commits |
|---|---|---|---|
| `.kiteproj`, `.kitescene`, prefabs, `.kiteasset` | Open without conversion prompts, preserve UUIDs, hierarchy, dependencies, original transforms and passive plugin sections. Merely opening an old project writes nothing. | Add optional fields with neutral defaults. Resolve missing world identity only on explicit enable or conversion. Save As gives an independent world a new identity. Refuse unsupported mandatory data before modifying files. | 01–03, 18, 23, 28 |
| Materials, Material Graph, M44 geometry, M45 foliage and M49 terrain | Preserve existing material references, displacement, height, UVs, shading, shadow silhouettes and non-partitioned visibility. Preserve existing plugin ownership. | Extend extraction and side metadata. Rebuild dependent geometry or material derivatives only through versioned cook inputs. No bulk material rewrite. | 05, 08–14, 26–29 |
| GPU, SDK and serialized contracts | Preserve 256 B `GPUInstanceData`, 32 B `DAGInstanceInput`, existing offsets, public plugin ABI and persistent IDs. | Add a 16 B sidecar. Negotiate a new version for public extensions. Unknown mandatory versions produce a diagnostic and leave the old product available. | 07–09, 17, 20, 29 |
| Existing WPAR v1, KTPK v2 | Keep the registered v1 payload reader and legacy path resolution for existing consumers. KTPK v2 remains readable. | Live activation needs verified ownership data. If unavailable, rebuild v2 from the authored source. If the source is missing, keep legacy access and report the missing input. Never infer ownership from an arbitrary delta. | 20–24 |
| Terrain HLOD, static proxies, DDC, cooked geometry and shaders | Preserve the terrain `HLOD` reader and type-check every proxy. Keep the last verified package while rebuilding. | Static proxies use `SHLD`. Invalidate incompatible derivatives by schema, source and producer version. Rebuild affected descendants or parent tiers as required. Never clear another worktree’s cache. | 21–22, 25–30 |
| Gameplay saves and loaded ownership | Preserve stable identities, tombstones, movement and the last valid save. Sessions without prior deltas use authored defaults. | Apply explicit, idempotent migrations on a copy. Reject an unknown save schema, a different world or an unmapped base revision without replacing the original. A recook cannot recover gameplay changes. | 19, 23–24, 30 |
| Internal C++ APIs, queues, spatial queries and culling algorithms | Keep a working fallback while rolling out. Preserve call-site behavior, public API guarantees and observability. | Refactor private types, replace algorithms and remove obsolete internal branches once all callers migrate and parity is measured. Keep the independent reference oracle for regression tests. | 03–14, 15–17, 31 |

### Conversion and rollback

1. Inspect versions without mutating the project. Classify each product as directly readable, eligible for explicit migration, requiring recook, or unsupported. Report the path, detected version, required action and missing dependencies.
2. For an opted-in conversion, stage the new world configuration and derived products outside the source. Verify UUID and owner sets, passive section hashes, dependencies, proxy kinds and package integrity. Test the legacy and new readers on separate copies. Repeating conversion must produce the same result for the same world ID.
3. Publish the validated generation atomically. Keep prior content and save generations until the player has mounted the new world successfully. On partial failure, discard only the failed staging generation and retain the previous manifest. Disabling partitioning uses the complete authored scene. It cannot reconstruct a world from the cooked AlwaysLoaded root alone.
4. Test open without writes, round-trip, failed conversion, interrupted recook, repeat conversion and restore. Diff original authored content independently from generated outputs. Log expected new fields and reject any unrelated mutation.

## Working alongside M51

M51 owns material semantics and packing. M50 owns streaming, visibility policy, instance admission and representation choice. The integration is valid for the specific commits tested. Record both revisions when comparing results.

| Shared area | M50 integration rule | Evidence after resolving a conflict |
|---|---|---|
| `SceneExtraction.cpp`, `SceneDrawListBuilder.cpp`, mesh registry and procedural meshes | Consume M51 geometry generations and conservative displacement bounds, including built-ins. Retain unknown bounds. Keep policy in dedicated M50 units with small call sites. | A and B at 05, 10 and 14. Compare displaced edges, motion, picking and off-camera shadows. |
| `space8`, `space9`, BVH, VisBuffer, VSM and forward shaders | Reflect both layouts. Reserve a collision-free sidecar range in each applicable layout. Preserve M51 relief, tessellation, depth-offset and normal behavior. No reuse of material bits or descriptor slots without an explicit versioned contract. | B, D and the available M51 material tests at 14, 27 and 29. Check D3D12 and Vulkan, shader diagnostics, depth, velocity and root cost. |
| Cooker, material imports, proxy atlases and shader prewarm | Consume canonical material outputs and include material and texture revisions in proxy keys. Keep per-milestone audit and lint translation units separate. Retain M51 registrations and diagnostics. | At 26 and 29, change a referenced material and verify only affected products change. Compare M50 and M51 lint inventories. |
| `Tests/CMakeLists.txt`, source lists, milestone indexes and sample content | Merge registrations additively by target name. Reconcile both lists on the candidate branch. Use generated M50 fixtures and dedicated output roots. Avoid editing Gemini’s working scene or generated files. | At 14, 29 and 31 compare test inventories with both parents. Require every expected name and backend to remain runnable. At 32 preserve M51 status and links. |

**Conflict procedure.** Take a committed M51 revision as the integration reference. Review overlapping hunks on the M50 branch and retain both features. Avoid whole-file conflict resolution. Rebuild affected targets in the isolated build and repeat the linked steps and the [integration checks](PLAN.md#per-commit-verification). If M51 changes a shared contract after measurement, repeat the affected tests and release verification on the new candidate. A missing required regression case keeps the corresponding gate open.

## 3. Identity and data flow

```mermaid
flowchart TD
    Source["Authored world and dependency graph"] --> Cook["Deterministic partition and bake"]
    Cook --> Root["Root and world manifest"]
    Cook --> Cells["WPAR cells and static proxies in KTPK"]
    Root --> Plan["Sources, layers, pins and budgets"]
    Plan --> Read["Read and validate immutable records"]
    Cells --> Read
    Read --> Stage["Prepare groups and resolve UUIDs"]
    Save["Versioned gameplay deltas"] --> Stage
    Stage --> Live["Publish simulation at a safe boundary"]
    Live --> Save
    Stage --> Ready["Prepare render resources"]
    Ready --> Choice["Choose full detail or proxy"]
    Choice --> Snap["Immutable leased render snapshot"]
    Snap --> Views["Per-view candidates and instance tests"]
    Views --> DAG["Seed, traverse, rasterize and retest"]
    DAG --> Feedback["Readiness, timing and retirement feedback"]
    Feedback --> Plan
```

**Stable keys.** Persist a world UUID independent of file path. Cloning an independent world issues a new UUID. A cell key contains world UUID, signed tile X/Z and stable layer ID. A group key also contains an authored root UUID. Entity references use world UUID and entity UUID. A representation key adds tier and source content hash. Never persist an EnTT handle, descriptor index or raw pointer.

**Transient keys.** Each request carries scene instance, world epoch, manifest revision, cell key and monotonically increasing request generation. Each render acknowledgement also carries representation key and resource epoch. Reject any mismatch before commit, release its reservations and count the stale result. Increment the epoch before shutdown, manifest replacement, Play transitions and scene replacement. A normal view-origin shift only changes view history.

**Spatial units.** Work in double-precision world metres until subtracting the view or cell origin. Tile coordinates use `floor(positionD.xz / CellSizeMeters)`, half-open bounds and checked signed range. Test negative edges and an exact boundary. Use group AABBs for relevance, including the footprints of groups spanning tiles. Only their owner stores the payload.

### Three independent state dimensions

| Dimension | Authoritative state | Allowed consumer |
|---|---|---|
| Residency | Absent, requested, staged, resident, retiring or failed, keyed by request generation | Streaming scheduler and memory accounting |
| Simulation | Inactive, prepared, ready or suspended, keyed by owner group | Gameplay, physics, scripts, audio and navigation |
| Rendering | No coverage required, waiting, proxy, full detail or transition, keyed by snapshot and view | Renderer and resource retirement |

For example, a building may have resident records, a ready collision shape and a visible proxy while its full material uploads. A renderer acknowledgement cannot activate scripts. A simulation callback cannot free the proxy. A single `Loaded` bit is insufficient for either decision.

## 4. Subsystem contracts

### 4.1. Authoring and conservative visibility

**C50-01–03.** Extend [MeshInstance3D](../../../Engine/Scene/include/Kite/Components.hpp), [reflection codecs](../../../Engine/Scene/src/SceneComponentCodecs.cpp#L287), [SceneRenderSettings](../../../Engine/Renderer/include/Kite/SceneRenderSettings.hpp) and the render record together. Save the world config on the authored scene, copy it into Play and export the resolved config in the root. Preserve defaults when fields are missing.

| Field | Meaning |
|---|---|
| `MaxDrawDistance = 0` | Zero is unbounded. A positive distance rejects only when the closest point of the expanded bound is strictly farther. Reject invalid negative or nonfinite values at validation. |
| `MinScreenSizePx = 0` | Negative disables the test. Zero inherits `DefaultMinScreenSizePx = 1.5` only when `EnableSmallFeatureInstanceCull` is on. Positive sets an explicit threshold in render pixels. |
| `HLODParticipation = Include` | Include eligible static surfaces, retain Exclude in its authored detail policy, reserve ProxyOnly for generated proxies. Eligibility and exclusions are reported at cook. |
| `WorldPartitionLayer = 0` | Built-in IDs are DefaultStreaming 0, AlwaysLoaded 1, SmallProps 2 and Landmarks 3. A group-level policy also covers non-mesh entities. Named project layers use stable serialized IDs with enable state, priority, distance and quality policy. |
| `HLODProxyComponent` | Store source group, tile, tier, local origin, bounds, proxy asset and source hash. Visibility is transient. Generated proxies carry no gameplay scripts, physics or persistent save identity. |

**A0.1 storage.** [WorldPartitionDocument](../../../Engine/SceneData/include/Kite/WorldPartitionDocument.hpp) writes an optional version 1 `WorldPartition` mapping before `Entities`. The owner supplies a nonzero 64-bit `WorldUUID`. Missing metadata stays absent through load, copy and save. IDs 0–3 are implicit, with 4–255 available for named layers. The reader checks the header before clearing the destination. [Group and proxy data](../../../Engine/SceneData/include/Kite/WorldPartitionComponents.hpp) use the [runtime codecs](../../../Engine/Scene/src/WorldPartitionCodecs.cpp) and remain passive in the structural scene reader. Project settings opt into grid extraction and small-feature culling independently. Applying a quality preset sets the thresholds and preserves each switch.

**Candidate generation.** With `EnableSpatialGridExtraction` and more than `SpatialGridExtractionThreshold = 4096` active meshes, collect the union of relevant view sets. Preserve per-view masks. Include main, local and directional shadow casters, VSM, DDGI, reflections, capture views, RT contributors and Editor selection. A pass with unknown or unbounded demand retains its complete eligible set. Below the threshold or on overflow, use the reference scan. Keep the no-camera path valid.

[QueryFrustum](../../../Engine/Scene/include/Kite/SceneSpatialGrid.hpp#L45) expects world planes and a finite box. Add a double-aware visitor or caller-owned output overload with [TrackedTempArena](../../../Engine/SceneRendering/src/SceneExtraction.cpp#L78) scratch. For a relative plane `n·(world − origin) + d ≥ 0`, convert the constant to `d − n·origin` in double precision or test rebased bounds against the relative plane. Never rebase both. Round bounds outward. Update on transform, hierarchy, visibility, resource generation and deformation changes. Maintain an always-included set for missing or stale bounds, editor helpers and infinite extents. A point fallback for unknown mesh bounds is unsafe.

Use the [draw-list expansion](../../../Engine/SceneRendering/src/Passes/SceneDrawListBuilder.cpp#L558) for WPO, M51 material and mesh displacement, spline sweep, interpolation and nonuniform scale. Include both motion endpoints when required. Deformed geometry with unknown limits bypasses unsafe tests. Deduplicate by stable identity, preserve deterministic ordering and measure candidate building, sorting and scratch spill. Exit to the reference scan for a large query if it costs less. No new steady-state heap allocations in the warmed grid path.

**Wave 0 implementation.** The [extraction query](../../../Engine/SceneRendering/src/SceneExtraction_Visibility.cpp) builds a temporary spatial hash in the extraction arena from current presentation poses. The simulation keeps its fixed-tick index. [GatherViewMasks](../../../Engine/Scene/src/SceneSpatialGrid.cpp) tests occupied bucket bounds and then each included mesh against the requested volumes. Collisions enlarge the bucket bound. Writing masks back by input index preserves the original extraction order and avoids a sort. Work still includes a linear bounds pass. Unknown resources and unbounded passes can keep an entire scene.

A caller can supply explicit `MeshViews` or use the camera and automatic pass requirements. Shared auxiliary cameras retain all eligible contributors while the renderer lacks tighter per-camera volumes. `ForceMeshReferenceScan` and a scratch budget below the required size both select the full scan. `RenderWorld::MeshExtraction` records candidate count, scratch use and timings. `DrawBatchStats::MeshCulling` accounts for authored static meshes before submesh expansion, including unresolved geometry. [MeshCulling.cpp](../../../Engine/SceneRendering/src/MeshCulling.cpp) computes swept bounds and classification. These CPU checks leave the GPU ABI unchanged.

**Screen bound.** Use the current unjittered view, actual render viewport and an expanded enclosing box. CPU and GPU implement the same policy. The reference test projects independently in double precision.

```text
for each of the eight corners of the enclosing box
    clip = unjitteredViewProjection * cameraRelativeCorner
    if nonfinite, w <= epsilon or the box touches the near plane, keep
    ndc = clip.xy / clip.w
extentPx = 0.5 * viewportPx * (max(ndc) - min(ndc))
sizeUpperPx = max(extentPx.x, extentPx.y) + outwardErrorPx
reject only if thresholdPx > 0 and sizeUpperPx < thresholdPx
```

Use the longer dimension so a thin horizontal structure survives. Do not clip the rectangle to the viewport before this test. Bound numerical error outward and retain ties. Skip the feature test for orthographic or invalid projections unless an explicit shadow texel policy applies. A faster analytic bound must dominate the reference projection. Radial distance is valid for distance policy but can underestimate pixel coverage off axis.

**Regression case.** A 0.09 m sphere 90 m sideways and 100 m forward at 1920 × 1080 and 60° vertical FOV projects a vertical diameter of 1.684 px. A radial estimate gives 1.252 px. At 1.5 px the object must survive. Test mirrored corners, origin shifts, viewport changes and a near-plane intersection.

Use independent per-view distance and size scales. Shadow and probe policy defaults to preserving required contributors. Do not apply main-view occlusion to another pass. Publish `InstancesCulledByBroadphase`, `InstancesCulledByDistance` and `InstancesCulledByScreenSize` through [draw-list statistics](../../../Engine/SceneRendering/src/Passes/SceneDrawListBuilder.hpp#L170) and [renderer telemetry](../../../Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp#L263). Count unique objects separately from submesh draws.

### 4.2. Instance rejection before geometry traversal

**C50-04–06.** Keep [GPUInstanceData](../../../Engine/Renderer/include/Kite/GPUInstanceData.hpp#L63) at 256 B and [DAGInstanceInput](../../../Engine/Renderer/include/Kite/ClusterDAGData.hpp#L243) at 32 B. Add an aligned 16 B `GPUInstanceCullMeta` structured buffer beside the stream. Mirror offsets in HLSL and verify reflection for DXIL and SPIR-V.

| Byte offset | Type and value |
|---|---|
| 0 | float MaxDrawDistance in metres |
| 4 | float MinScreenSizePx with the inheritance rules from §4.1 |
| 8 | float FadeStartDistance, zero for an abrupt cutoff, otherwise strictly inside the finite draw distance |
| 12 | uint CullFlags, bit 0 IsHLODProxy, bit 1 DisableHiZInstanceCull, bit 2 DisableShadowDistanceCull, higher bits zero |

[Full upload](../../../Engine/SceneRendering/src/GPUInstanceStream.cpp) and [delta upload](../../../Engine/SceneRendering/src/GPUInstanceStream_Delta.cpp) share generation, slot and capacity with the main stream. Verify metadata-only changes, tombstones, recycled slots and growth. Clear unused flags and neutralize unsupported instances. Index by original instance index even after sorting or compaction. Bind a valid neutral fallback for absent data. Allocate per-layout ranges in `space8` after reflecting existing SRVs, Hi-Z arrays and foliage. Cover both traversal layouts and both phases. Declare buffer reads, UAV barriers, indirect transitions and lifetime in the graph. Add zero graphics root DWORDs and enforce at most 64 total DWORDs per pipeline. Account for metadata capacity times all in-flight copies.

**Wave 1 implementation.** [GPUInstanceCullMirror](../../../Engine/SceneRendering/src/GPUInstanceCullMirror.hpp) tracks per-slot changes. The indirect layout reads metadata at `t3`, the seed layouts at `t25`, all in `space8`. [The ABI check](../../../scripts/check_m50_cull_layout.py) compiles both shader formats with the Vulkan target and DX memory layout used by the RHI. Each culler binds a single neutral record when metadata is unavailable or every record equals the neutral value. The mirror counts non-neutral records across edits, reuse and shrink. A size of zero inherits the view policy and requires a real binding. The neutral record uses −1 for size with all other fields zero. Slot synchronization continues in both cases. A foliage batch returning after an absent frame must refresh its range even at an unchanged offset.

[The selector](../../../Engine/SceneRendering/src/GPUClusterDAGSelector_RecordAndQueries.cpp) retains the first 16 routing words and stores per-input telemetry in words 16–31 of the same UAV. Group totals, stable ranks, compacted original indices and deferred input indices follow. The fused path tests an input in its original lane. The alternate path performs local rank, group prefix and scatter before issuing an indirect seed dispatch. Only a successful queue write counts as an admitted root. Discrete geometry can emit a draw with zero roots.

A previous-depth hit reserves one deferred input. Reservation overflow keeps that input visible. The graph retests the reserved inputs with current depth before the second cluster pass. The latter consumes the deferred clusters from phase one and the newly appended cluster range. The phase-one selected count delimits those ranges. Delayed samples carry the view key, frame and generation. The scene pass polls the completion token. Only tests wait on readback. [The implementation log](IMPLEMENTATION_LOG.md) separates the matched GPU feed, real renderer captures and remaining release checks.

Software raster dispatches of up to 65,535 groups keep one row. Larger direct and indirect dispatches use 64 groups per row and a maximum of 8,192 rows for the 524,288-record budget. The finalizer marks the unused lanes of the last indirect row with `UINT32_MAX`. All software variants bound reads by queue capacity and skip the marker before reading cluster records. The direct path uses its exact count.

**Production paths**

1. Apply shared threshold and bounds logic in [GPUFrustumLODCull](../../../Engine/Resources/Shaders/GPUFrustumLODCull.hlsl) and [CSSeedRootQueue](../../../Engine/Resources/Shaders/BVHTraverseLevel.hlsl#L414) before root push, legacy chunks or discrete emission. Preserve foliage-specific limits, M51 silhouette inflation, skinned and WPO exceptions. The forward and capacity fallback paths respect the same policy.
2. Compare fused seed rejection with a separate `ClusterDAGInstancePreCullCS` producing stable compacted inputs and `DispatchIndirect` arguments. Keep original instance, material, submesh, VPAG and picking indices. Benchmark dispatch, barriers and memory together. Ship the faster safe path per measured workload. If the legacy [CSSelectCut](../../../Engine/Resources/Shaders/ClusterDAGCutSelect.hlsl) path is used, feed it survivors only. Retain both paths in parity tests.
3. For [VSM CSSeedRoots](../../../Engine/Resources/Shaders/VSMClusterCull.hlsl#L584) test per light or cascade against conservative caster influence. Use explicit `ShadowDistanceScale` and `ShadowScreenSizeScale` with shadow projection or page texel density. Include off-screen casters and displaced silhouettes. Invalidate old and new page coverage on residency or representation changes. Preserve RT participation separately.
4. Enforce admission **before** [CPU input packing](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass_DAGSelect.cpp#L386). The baseline limits are [131,072 inputs and 1,048,576 queue nodes](../../../Engine/Renderer/include/Kite/ClusterDAGData.hpp#L43) and [524,288 draw records](../../../Engine/Renderer/include/Kite/VisibilityBufferData.hpp#L28). One object may need several submesh inputs. Reserve capacity per group, split into bounded batches with independent lookup ranges, or explicitly route the whole group to a tested fallback. Reserve conservative output ranges or replay overflowed groups without double emission. Never silently truncate. Record requested, admitted, deferred, replayed and fallback counts. A fallback draw still counts toward total cost.

**Two-phase reversed-Z.** [DAG flag assembly](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass_DAGSelect.cpp#L736) and [selector bindings](../../../Engine/SceneRendering/src/GPUClusterDAGSelector.cpp#L547) must explicitly agree on `kDAGCutFlagEnableHiZ`. Wire the instance retest into the render graph. The [existing cluster retest](../../../Engine/SceneRendering/src/Passes/VisibilityBufferScenePass_RasterStages.cpp#L519) does not by itself prove this path ran.

- Use previous transforms and a correctly rebased history matrix. A history hit only **defers** an instance. Draw survivors, build current depth, retest deferred bounds with current transforms, then seed and draw newly visible survivors in the same frame. Keep instance and cluster queues separate with a single owner per item. Prove the current-pyramid binding and phase-two execution with counters and capture.
- Test the entire expanded projected rectangle. Reject only when the nearest reversed-Z object depth is strictly below the minimum covered depth minus bias. Invalid history, camera cuts, unsafe rebases, resolution or view changes, missing occluders, sky samples and uncertain bounds retain candidates. If the retest cannot run, schedule all deferred items through the visible path.
- For a final reject require zero **admitted traversal roots**, selected clusters, fallback draws and shaded samples for that view. Track seed threads, provisional deferred entries and actual indirect groups independently. A group of 64 mixed threads cannot be attributed to one input. Empty compacted lists dispatch zero traversal work.
- Read back delayed counters per view, frame and generation. Export `GPUInstancesTested`, exclusive final reasons `CulledDistance`, `CulledMinScreenSize`, `CulledFrustum`, `CulledHiZ`, retest recoveries, visible results and timings. A deferred item has no final reason until resolved. Reconcile total tested with survivors and final rejects at the same granularity.

### 4.3. Live world, storage and recovery

**Wave 2 implementation.** [WorldPartitionPlanner](../../../Engine/Scene/src/WorldPartitionSystem_Planner.cpp) indexes occupied X/Z tiles and charges one shared dependency reservation per path. [WorldStream](../../../Engine/Scene/include/Kite/WorldStream.hpp) lives in the scene registry context. The fixed-controls phase calls it after command execution and before spatial and significance updates. Active camera selection follows the director with a fallback to the primary camera. Destinations and external pins use separate identifiers so releasing one cannot evict an independently retained cell. Legacy explicit registrations still use the M43 payload-only reader. A packaged scene needs an enabled world document and a matching manifest before mounting. The Editor keeps the complete source scene and can isolate keyed edits using [WorldRegionSession](../../../Editor/src/Services/WorldRegionSession.hpp).

[Worker jobs](../../../Engine/Scene/src/WorldPartitionSystem_Staging.cpp) return passive text records through a weak inbox. A replaced session cancels its reads and drains its own jobs. The owner checks epoch, revision, cell and generation before accepting results. [Activation](../../../Engine/Scene/src/WorldPartitionSystem_Lifecycle.cpp) reserves IDs, decodes each hierarchy privately and copies its components and parent links in two passes. The publication unit is one complete hierarchy. After resolving links, activation refreshes leaf-to-root transform paths and propagates effective state from each new root before binding the group. The regular fixed phase reconciles scene topology. Complete groups may participate in the scene while a multi-group cell activates. Oversized groups are promoted by the builder or rejected if the active budget is smaller. Retirement detaches independent children before recursive destruction. The host can delay render readiness separately. The current Tier 0 handoff uses the scoped [coverage receipts](../../../Engine/SceneRendering/src/WorldPartitionSystem_HLOD.cpp).

The [gameplay journal](../../../Engine/Scene/src/WorldPartitionSystem_Persistence.cpp) stores serialized records for persistent groups and empty records for tombstones. Transfers require a ready destination. Restore validates a SHA-256 envelope, schema, world and manifest revision before the first request. The save barrier checks the prior generation and uses atomic file replacement. A slot requires a single writer. The caller supplies the path. Full-scene serialization during capture and the extra copies used for validation still need profiling on the 1M route.

The [builder](../../../Engine/Cooker/src/WorldPartitionBuilder.cpp) emits a sorted root, a checksummed KWM2 manifest and store-only cells. The manifest carries a global revision and a content revision per cell. A change to one cell preserves unrelated cell bytes. [WPAR v2](../../../Engine/Core/src/WorldPartitionContainer.cpp) uses mandatory META and DATA sections at schema 2. DATA encapsulates the original compressed v1 payload, retaining its terrain, foliage and spline tables. A v1-only reader cannot activate a live cell. [The evidence log](IMPLEMENTATION_LOG.md#wave-2-verification) identifies the supported cases and remaining release checks.

#### 4.3.1. Build the world once

**C50-07–09.** [ProjectCooker](../../../Engine/Cooker/src/ProjectCooker.cpp) reads the complete authored scene using the [passive codec pattern](../../../Engine/Cooker/src/CookGraphBuilder.cpp#L1612). Keep the original authoring source intact. Validate before writing any output.

1. Resolve the full hierarchy and world transforms in double precision. Use reflected metadata or a shared passive reader for mesh policies. Compute connected components for prefab roots, hierarchy edges, explicit inseparable links, joints and required hard references. Preserve local transforms and original UUIDs. Promote a group to AlwaysLoaded if it depends on always-present state that cannot be resolved safely across boundaries. Root cameras, global lights, sky, player controllers, managers and persistent sources stay resident. Reject conflicting layer requirements, duplicate UUIDs and missing mandatory targets with an actionable path.
2. Sort by stable UUID, choose a deterministic group root and assign one owner cell. Record overlapping tile references and aggregate bounds for discovery. A large landmark spanning tiles has one payload. Flag oversized groups and root promotions with estimated costs. Soft references retain UUID and an explicit unresolved state. Resolve after both sides commit and invalidate before either unloads. Fail cooking for opaque required references without a declared resolver.
3. Write an AlwaysLoaded root and a versioned manifest under `worlds/<worldUUID>/`. Store per-layer cells at `world_cells/<layer>/cell_<tx>_<tz>.kitecell` relative to that folder. The manifest records world ID, schema, build revision, grid, layer definitions, bounds, owners and memberships, dependency paths and hashes, payload bytes, estimated expansion and proxy keys. Include transitive mesh, material, texture, VPAG, script, plugin and collision assets in the cook graph. Validate bootstrap references before mounting. Two worlds sharing tile coordinates must coexist.
4. Extend [KTDC WPAR v1](../../../Engine/Core/include/Kite/WorldPartitionContainer.hpp) to v2 with world and cell key, cell size, double bounds, schema, payload hash, group and dependency table, `HLODAssetPath` and source digest. Retain `SceneDeltaText`, terrain and foliage references and embedded spline UUIDs. Hash canonical source and versioned inputs before adding output references to avoid circular proxy hashes. Bound counts, decompressed size, offsets and paths before allocation. Reject mismatched keys, missing mandatory sections, bad hashes and unsupported versions. Unknown optional sections are skipped.
5. Continue reading registered v1 payloads and explicit legacy paths with their existing payload-only semantics. Live migration requires a validated owner manifest and a decodable delta, otherwise request a recook with a precise diagnostic. Package cells store-only in KTPK v2. Stream through Strict VFS with no source-directory fallback. Publish the root, manifest and assets as one verified generation. Failed or cancelled cook preserves the previous generation.

#### 4.3.2. Sources, layers and admission

Start with the existing defaults of 256 m tiles, 512 m stream-in, 640 m stream-out, four concurrent loads, four cell activations per tick and 256 MiB payload budget. Add configurable entity, teardown, worker-byte, upload-byte, time, full-residency and proxy budgets. The proposed desktop fixture in [PLAN.md](PLAN.md#desktop-reference-profile) supplies explicit test values. Validate finite distances, positive sizes, valid priorities and a hysteresis gap before resolving each profile.

- The host collects active `WorldStreamingSourceComponent` entries with stable ID, `RadiusScale`, `Priority`, `FollowMainCamera`, position, velocity and purpose. Follow cameras through CameraDirector. Without explicit sources use the active player camera in double precision. An absent camera preserves mandatory pins and the last safe state until a valid source arrives. A spectator or a reflection view cannot evict a player's support cell.
- Expose requests to add, update and release a source, pin or unpin an area by owner token, change a named layer, prefetch a destination and query status or errors. A request returns a generation-scoped handle. Completion is pollable with states Pending, Ready, Failed and Cancelled. Release is idempotent. The same API drives Runtime, Editor preview, scripts and automated traversal.
- Query a sparse tile index around current and predicted positions plus the current resident and in-flight sets. Avoid walking all authored cells per tick. Use minimum point-to-group-AABB distance over sources. Union demand, use the strongest required residency and retain while any source is inside its stream-out range. Rank by safety pins, priority, predicted time to entry, wait age, distance and stable key. Bound speculative lookahead and starvation. Batch simultaneous layer changes atomically. Reject deactivation of a mandatory dependency or safety pin with a reason.
- Reserve incoming memory before enqueueing work. Charge pending I/O, parsed records, partial spawns, live ECS and subsystem receipts, proxy cache, shared assets once, pending retirements and upload/VRAM leases. Reconcile estimates against actual bytes before publishing. Reuse the existing `WorldPartitionCells` telemetry domain, add `StaticHLODCache` and split logical ownership from physical allocations. Report peak, blocked reason and oldest wait. Coordinate with texture and virtual geometry streaming budgets.
- At the high watermark, stop speculative reads, evict unpinned least-recently-needed groups with distance and stable-key tie breaks, and trim optional tiers to the low watermark. Protect both sides of an active handoff. Over-budget required content emits a bounded failure or loading state and preserves the last safe position. Do not repeatedly load and evict the same cell.
- A teleport first reserves a destination ticket, collision support and required representations. Cancel outdated speculative requests. Keep the prior safe world or a loading screen until the destination is usable. On timeout or irrecoverable failure return an error and keep the prior safe state. Apply the same guard to a vehicle overtaking its streaming frontier.

**Scheduling and observability.** Compute a required lead distance from the source’s projected speed, measured p95 request-to-ready latency and safety margin. Clamp speculative distance to the configured lookahead and keep a separate non-evictable collision region. For example, 30 m/s and 2 s require 60 m of lead before the margin. Track the time spent in I/O, decoding, queue wait, spawn, registration and GPU upload separately. A radius change cannot compensate for a sustained arrival rate above the processing budget. Expose that deficit and slow optional work first.

#### 4.3.3. Transactional activation and eviction

```mermaid
stateDiagram-v2
    [*] --> Unloaded
    Unloaded --> Queued
    Queued --> Reading
    Reading --> Staged
    Staged --> Activating
    Activating --> Resident
    Resident --> Retiring
    Retiring --> Unloaded
    Queued --> Rollback
    Reading --> Rollback
    Staged --> Rollback
    Activating --> Rollback
    Rollback --> Unloaded
    Rollback --> Failed
    Failed --> Queued
```

| Boundary | Required behavior |
|---|---|
| Request and read | A worker holds immutable request data and lifetime-safe service leases. Read through VFS, validate, parse to isolated passive records and return a completion. No live ECS, renderer, script callbacks or synchronous game-thread file reads. Discard stale completions even if a new request uses the same coordinates. |
| Stage and activate | At an owner-thread mutation boundary after parallel readers join, reserve UUIDs, create inactive records, restore parent links in a second pass and resolve required links. Enforce one global `MaxEntitySpawnsPerTick = 128` and time budget across all cells. Carry a cursor between ticks. A hidden partial batch is excluded from queries, scripts, rendering and save capture. Use a staging registry or explicit publication barrier for every consumer. |
| Publish | Apply saved changes before subsystem registration. Prepare required receipts, then publish the complete group once at the safe simulation boundary before iteration. Record `SpawnedEntityUUIDs` and ownership for the current generation. Mark the physics broadphase dirty once per changed batch. Expose gameplay readiness only after required collision and navigation are usable. Render readiness follows §4.4 separately. |
| Cancel or fail | Reverse prepared registrations, release reservations and remove only records created by that request. Preserve unrelated entities on duplicate IDs. Use bounded retries with backoff for transient I/O. Quarantine corrupt content until its revision changes. Return a typed error including world, tile, layer, stage and dependency. |
| Retire | Secure replacement coverage, capture dirty state, invalidate soft references, stop new callbacks, unregister adapters and remove owned roots through the Scene lifecycle exactly once. Budget teardown separately. Keep old snapshot resources until retirement fences signal. A request returning during retirement either cancels before the irreversible boundary or queues a new generation after cleanup. |
| Stop or reload | Invalidate outstanding requests, stop scheduling, cancel or drain workers, roll back partial groups and release every receipt before destroying service owners. The Scene performs explicit shutdown while its registry still exists. The destructor with a null Scene cannot be the live cleanup path. |

**Readiness queries.** Keep `IsCellResident` for payload diagnostics. Expose separate queries for a group’s simulation readiness and its accepted representation, including generation, blocking dependency, error and progress. Emit source, state and ownership changes on the owner thread in deterministic order. Defer actions requested by a callback to the next mutation boundary. Releasing a subscription or unloading its plugin must prevent late calls.

**Subsystem receipts.** Each successful registration yields an owner, generation and idempotent release operation. Use the normal [physics](../../../Engine/Scene/src/ScenePhysicsBridge.cpp), [navigation](../../../Engine/Scene/src/SceneNavigationBridge.cpp) and [audio](../../../Engine/Scene/src/SceneAudioBridge.cpp) bridges. Include spatial grid and significance updates, script begin/end, nav tiles and obstacles, pending paths, sound emitters and plugin subscriptions. Share terrain tiles, foliage cells, water and spline resources by reference count. Unload only after their last owning cell releases them. A missing required plugin fails staging. An absent optional plugin preserves passive data and records degraded behavior. Avoid double teardown between adapter callbacks and recursive Scene destruction.

#### 4.3.4. Persist changes without changing authored content

**Three stores.** Authoring owns the complete editable scene. Cooked content is immutable. A gameplay save stores versioned changes keyed by world, save slot, base revision, stable owner and entity UUID. The host supplies a writable per-user location, using [Project::GetSavedDirectory](../../../Engine/Project/src/Project.cpp#L78) when appropriate. Never write gameplay changes into the package or source scene.

- Declare a persistence policy per entity or group. Resettable content returns to authored defaults. Persistent content uses registered, versioned component and script codecs for changed properties, spawn records, destroyed-object tombstones, transforms, active layers and custom state. Transient effects, native handles and generated proxies are excluded. Fail validation for unsupported required state.
- Moving groups retain their UUIDs. Pin or promote independently simulated actors while moving. Transfer ownership at a safe boundary with one transaction covering the old-owner tombstone and new-owner record. Load the ownership index before either cell. Do not resurrect a moved actor when its original cell reloads. Invalidate affected proxy coverage on persistent destruction, movement or material change.
- Capture dirty deltas before eviction in a budgeted world journal. A save barrier combines unloaded deltas with a consistent snapshot of live groups. Write a checksummed generation to temporary storage and atomically publish the index after validation. Keep the last good generation. A failed write retains dirty state, applies backpressure when the journal is full and reports the error. Never acknowledge an incomplete save.
- On restart, verify world and revision, run explicit schema migrations or return a compatibility error with the original save intact. Apply each change once before gameplay callbacks. Test out-of-order loads, old saves, interrupted writes, full storage and a fresh process. A Play session uses a disposable journal unless explicitly saving a game.

### 4.4. Static HLOD and render-ready handoff

**C50-10–11.** The proposed `StaticMeshHLODBaker` runs offline in Cooker and from the Editor build action. Reuse the geometry and texture cooking paths. Keep [TerrainHLOD](../../../Engine/Cooker/src/TerrainCooker.cpp#L829) and foliage impostors independent.

**Coverage and eligibility.** Partition eligible immutable opaque geometry into homogeneous coverage groups by layer, spatial owner, material capability, shadow policy and persistence. Record the exact sorted source UUID and submesh set. Exclude movable, interactive, destructible, skinned, unsupported translucent, animated WPO and unsupported material-graph surfaces unless an equivalent representation has been validated. A group with runtime edits that would invalidate the bake needs independently suppressible geometry or a maintained full-detail substitute. Never show a destroyed building in a stale proxy. Report every exclusion and its distant visibility policy.

**Bake.** Transform vertices from double world coordinates into cell-local coordinates, correct mirrored winding, preserve tangent frames, UV seams, hard edges and shared borders. Merge by compatible material and simplify via `meshopt_simplifyWithAttributes` against a projected geometric-error bound at the nearest proxy distance. Target 1,500–4,000 triangles per proxy. Preserve quality by splitting an oversized proxy or reporting a budget failure. Atlas albedo, normal, roughness, metallic and required masks into 512–1024 px mipmapped `.kitetex` pages with gutters, correct color space and BC7/BC5 encoding. Validate UV bleed, silhouette and material error. Do not silently flatten unsupported effects.

**Storage.** Use a typed static mesh HLOD payload with its own KTDC domain `SHLD`, version 1, and manifest kind `StaticMeshHLOD` under `worlds/<worldUUID>/hlod/`. Keep the `.kitehlod` extension and existing terrain `HLOD` reader unchanged. Validate type before decoding. Include local origin, bounds, tier, coverage digest, geometry, atlas dependencies, error and revision. Key [DerivedCacheStore](../../../Engine/Cooker/src/DerivedCacheStore.cpp) by canonical geometry, transforms, material graph and texture content, coverage, settings, algorithm and codec versions. Rebuild only affected groups and ancestor proxies. A no-op recook must yield identical payload and manifest hashes.

**Selection.** Tier 0 covers one cell. Optional Tier 1 covers a 2 × 2 set of eligible children with identical layer policy. Use distinct near and far thresholds with hysteresis and a bounded `HLODDrawDistanceMeters`. Select a disjoint cut of the coverage hierarchy. Replace a parent only when every required child has a ready replacement, including any full-detail children. Partial overlap, disabled layers or changed members invalidate that parent. Always retain an eligible alternative within required coverage.

| Situation | Publication rule |
|---|---|
| Approaching a cold cell | Prefetch proxy and detail independently. Keep the ready ancestor or last valid coverage until the replacement is ready. At initial spawn or teleport, hold the loading boundary for mandatory uncovered groups. |
| Final entity batch created | Wait for mesh and material residency, minimum texture mips, required root geometry pages, descriptor generations, upload completion and a valid draw path. A fallback counts only when it covers the entire required group. |
| Replacement ready | The rendering host sends a matching readiness receipt. Build one immutable [RenderSnapshotTicket](../../../Engine/SceneRendering/include/Kite/RenderSnapshotQueue.hpp) with the new coverage and matching shadow, motion, depth, picking, reflection and RT policy. Retain the old leases until accepted and all old GPU uses retire. A dropped or rejected ticket cannot advance the committed generation. |
| Eviction or failed upload | Make the reverse handoff first. Preserve the last valid geometry on missing, stale or delayed proxies. Retry within budget or surface a blocking coverage error. Release gameplay owners separately once safety pins allow it. |

Use an atomic switch as the baseline. For an optional 0.25 s fade, complementary 4 × 4 Bayer masks must decide coverage **before** visibility and depth writes in hardware raster, software raster, programmable and forward paths. Preserve single-surface samples outside the overlap and handle shadow, velocity and temporal history consistently. [VisMaterialEvaluate](../../../Engine/Resources/Shaders/VisMaterialEvaluate.hlsl#L667) consumes an existing winner and cannot restore discarded background samples. If any required pass lacks compatible masks, use the atomic switch for the entire group. Test sample ownership, normal/depth continuity and transition frames with dissimilar silhouettes.

**Implemented scope at `c6523b29`.** The authored path admits up to 256 opaque, solid-color, independent members per cell. World cell reads supply the SHLD and its three optional pages. The worker validates membership, then the owner records a surface stamp for those members. The first extraction can initiate uploads. An immutable receipt with a monotonically increasing sequence commits the representation after successful rendering. Members retain detail when coverage or view masks disagree. Independent far-field residency, higher tiers, graph baking, and complete detail-ready tracking remain open. The [guide](../../guides/OPEN_WORLD_GUIDE.md) covers the current controls.

### 4.5. Editor, operations and release evidence

**C50-08, C50-11–12.** [RuntimeLayer](../../../Runtime/src/RuntimeLayer.cpp) and [EditorSession](../../../Editor/src/Services/EditorSession.cpp) supply sources and service adapters. One Scene owner processes the resolved request set once per simulation tick. Editor preview has a separate bounded pump. Pausing simulation permits resource preparation without advancing gameplay. [PlayModeController](../../../Editor/src/Services/PlayModeController.cpp) isolates preview and Play worlds, jobs, save slots and histories.

**Authoring workflow**

1. Enable World Partition on an authored scene. Preview cell boundaries, estimated costs, dependency promotions and unsupported HLOD materials before building. Edit layer membership, radii, pins and per-object overrides with undo/redo. Provide **Load All**, **Load Selected Region**, **Unload Unpinned** and **Preview Streaming**. Refuse unaffordable requests with diagnostics. Keep dirty regions pinned or safely journaled.
2. Keep an authoritative document or indexed backing store of unchanged records outside the transient preview registry. Save and Save As merge only explicit keyed edits and deletions. Preserve unseen cells, passive plugin sections and original references. Validate a temporary output and replace atomically. An unload can never imply deletion. Cancel, failed save and Play Exit restore source content, selection, camera, layer visibility, pins, undo history and dirty state. Detect external revision conflicts before overwriting.
3. Run **Build World Partition & HLOD** for dirty groups or the full world through the same deterministic cooker. Provide progress, cancellation, per-cell diagnostics and last-known-good output. The viewport shows StreamingRings, CellResidency, ownership and dependencies, HLODActiveProxies and CulledByScreenSize. A selected cell exposes request age, wait reason, memory, pins, source, coverage ID, proxy generation and retries.
4. [ProfilerPanel](../../../Editor/UI/src/ProfilerPanel.cpp) displays authored groups, resident entities, queued/staged bytes, CPU activation and teardown times, resource waits, eviction churn, real GPU admission, retests, fallbacks and frame percentiles. Export a machine-readable timeline keyed by world, tick, request, view, snapshot and backend. Record camera and layer inputs, seeds, completion order and injected failures for replay.

**Lint and export.** Integrate dedicated Cooker units with [AssetLinter](../../../Engine/Cooker/src/AssetLinter.cpp), [ShaderPrewarmer](../../../Engine/Cooker/src/ShaderPrewarmer.cpp) and [runtime export verification](../../../scripts/verify_runtime_export.py). Give every diagnostic a stable code, world/cell or source path, cause and repair. Keep existing W004–W006 coverage.

| Code | Release behavior |
|---|---|
| H001 | Error on invalid config, unsafe dependency or layer resolution, duplicate owner, manifest/key mismatch, broken mandatory references or impossible mandatory budgets. |
| H002 | Error on stale or invalid required proxy, wrong payload kind, invalid coverage, missing atlas or hash mismatch. Report optional fallbacks. |
| H003 | Actionable warning for costly unbounded small props, root promotions, oversized groups, excluded surfaces and churn. Include counts, cost and author override. Require a clean fixture and disposition of shipping warnings. |
| H004 | Error on missing production variants, DXIL/SPIR-V mismatch, invalid bindings or root budget. Audit BVH seed and retest, compaction, indirect, VSM, active raster, forward and material variants with `AuditM50OpenWorldShaders`. |

**Operating limits.** Preserve the 256 B instance ABI, 16 B sidecar, D3D12 and Vulkan 1.3 parity and zero architecture violations. Keep each new or extracted implementation unit at most 1,000 lines. Split oversized touched units behind existing facades and record before/after sizes. Do not claim the original 1,000-line ceiling while an affected unit exceeds it. Ship no unbounded queue, uncapped retry, live registry mutation from a worker, blocking GPU readback on the frame path or write into shipped content.

## Commit ownership

[The implementation plan](PLAN.md#implementation-commits) owns the order, proposed commit subjects, build commands and pass conditions. This map owns the interface that each change can modify. Each row names its primary checkpoint. Stabilize that interface before dependent work consumes it. New file names in the plan are proposed integration points.

| Planned change | Checkpoint | Interface and handoff |
|---|---|---|
| [M50-COMMIT-01](PLAN.md#batch-a0) | M50-A0.1 | SceneData owns world and layer IDs. Expose a passive, versioned config to Scene and Cooker. |
| [M50-COMMIT-02](PLAN.md#batch-a0) | M50-A0.1 | Scene codecs project authored mesh policy into Renderer values. Runtime visibility and memory handles stay transient. |
| [M50-COMMIT-03](PLAN.md#batch-a0) | M50-A0.2 | The spatial index provides a superset to extraction. Preserve per-view masks and an allocation-safe full-scan fallback. |
| [M50-COMMIT-04](PLAN.md#batch-a1) | M50-A1.1 | A view-local policy converts expanded bounds into conservative pixel and distance decisions. |
| [M50-COMMIT-05](PLAN.md#batch-a1) | M50-A1.1 | M51 supplies displacement limits. M50 expands candidate bounds and publishes reasons without changing material evaluation. |
| [M50-COMMIT-06](PLAN.md#batch-a1) | M50-A1.2 | The independent CPU oracle freezes expected view membership and cost baselines for B and D. |
| [M50-COMMIT-07](PLAN.md#batch-b1) | M50-B1.1 | The instance stream owns the sidecar lifetime and generation. Layouts in existing instance and DAG records remain fixed. |
| [M50-COMMIT-08](PLAN.md#batch-b1) | M50-B1.1 | The indirect culler consumes a reflected space8 range with neutral bindings for legacy content. |
| [M50-COMMIT-09](PLAN.md#batch-b1) | M50-B1.2 | Both seed strategies preserve original input identity through VPAG, legacy CDAG, discrete and indirect dispatch. |
| [M50-COMMIT-10](PLAN.md#batch-b1) | M50-B1.2 | History can only defer work. Current depth resolves it. Each shadow view independently decides caster relevance. |
| [M50-COMMIT-11](PLAN.md#batch-b2) | M50-B2.1 | Only final outcomes contribute reject counts. Transfer asynchronous results with frame, view and generation IDs. |
| [M50-COMMIT-12](PLAN.md#batch-b2) | M50-B2.1 | Visibility and depth writers share the transition decision. Material resolve consumes an already selected sample. |
| [M50-COMMIT-13](PLAN.md#batch-b2) | M50-B2.2 | Capacity is enforced before CPU packing. Overflow tests observe both the primary and recovery paths. |
| [M50-COMMIT-14](PLAN.md#batch-b2) | M50-B2.2 | Choose a verified strategy from total GPU costs. Preserve the alternate strategy for parity tests and regression analysis. |
| [M50-COMMIT-15](PLAN.md#batch-c1) | M50-C1.1 | Scene combines source demand using stable keys. The scheduler reserves memory before issuing an I/O request. |
| [M50-COMMIT-16](PLAN.md#batch-c1) | M50-C1.1 | Workers return immutable records tagged with world epoch, cell and generation. No worker holds a live registry pointer. |
| [M50-COMMIT-17](PLAN.md#batch-c1) | M50-C1.1 | Scene is the sole simulation publisher. Receipts cover physics, grid, navigation, scripts, audio and plugin adapters. |
| [M50-COMMIT-18](PLAN.md#batch-c1) | M50-C1.2 | Hosts supply inputs and consume readiness. Preview and Play have separate epochs and cannot overwrite the authoring document. |
| [M50-COMMIT-19](PLAN.md#batch-c1) | M50-C1.2 | The gameplay journal overlays immutable content by UUID. Commit source tombstone and destination record together. |
| [M50-COMMIT-20](PLAN.md#batch-c2) | M50-C2.1 | Core validates bytes and versions. Only a verified manifest may promote a legacy payload into live ownership. |
| [M50-COMMIT-21](PLAN.md#batch-c2) | M50-C2.1 | The passive cooker emits one owner per group and a sparse overlap index. The source document remains authoritative. |
| [M50-COMMIT-22](PLAN.md#batch-c2) | M50-C2.1 | The manifest, root and payload set form one generation. Runtime only mounts a complete verified package. |
| [M50-COMMIT-23](PLAN.md#batch-c2) | M50-C2.2 | The authoring inventory is independent of residency. Fault replay compares settled state to an external fixture inventory. |
| [M50-COMMIT-24](PLAN.md#batch-c2) | M50-C2.2 | The player proves source-to-package parity. Delayed readiness isolates streaming behavior before static proxies exist. |
| [M50-COMMIT-25](PLAN.md#batch-d1) | M50-D1.1 | The static baker owns SHLD geometry and coverage. Terrain HLOD and foliage keep independent formats and lifetimes. |
| [M50-COMMIT-26](PLAN.md#batch-d1) | M50-D1.1 | Cache products depend on geometry, transforms, M51 material inputs, textures and settings. Tier coverage must be disjoint. |
| [M50-COMMIT-27](PLAN.md#batch-d1) | M50-D1.2 | The host matches resource receipts. Rendering commits one representation per snapshot and retires old leases after GPU completion. |
| [M50-COMMIT-28](PLAN.md#batch-d1) | M50-D1.2 | Authoring commands call the shared builder. The profiler correlates simulation and rendering by immutable IDs. |
| [M50-COMMIT-29](PLAN.md#batch-d2) | M50-D2.1 | Cooker audits production bindings, required coverage and hash freshness while retaining existing lint code ownership. |
| [M50-COMMIT-30](PLAN.md#batch-d2) | M50-D2.1 | The integrated fixture verifies package, renderer and Editor behavior against the same source records and input trace. |
| [M50-COMMIT-31](PLAN.md#batch-d2) | M50-D2.2 | One integrated code and content revision supplies all measurements. Keep validation and timing runs distinct. |
| [M50-COMMIT-32](PLAN.md#batch-d2) | M50-D2.2 | Only documentation and evidence may change after measurement. Any executable, content or profile change reopens affected checks and the integrated run. |

The [release gates](PLAN.md#release-decision) require a packaged player, Editor workflow, deterministic fault tests and measured frame and memory evidence. Distributed replication, remote content delivery and runtime mesh baking remain outside M50. Local multi-source streaming and local persistence are mandatory.
