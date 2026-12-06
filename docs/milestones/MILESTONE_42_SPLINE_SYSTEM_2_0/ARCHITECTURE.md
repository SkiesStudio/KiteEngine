# Milestone 42 — Spline System 2.0: Mathematical Correctness, Interactive Viewport Authoring, Open-World Extrusion/Scatter & Production Runtime Parity Architecture

- **Status:** **Completed & Verified (`5a331ac9`..`HEAD`)** (`Phase 71.0`–`71.3` — `4` Release Waves / `8` Batches `M42-A0`..`M42-D2` / `16` Atomic Checkpoints `M42-A0.1`..`M42-D2.2`, covering `14` Canonical Requirements `C42-01`..`C42-14`).
- **Baseline:** Post-[M33 Production Terrain & Spline](../MILESTONE_33_TERRAIN_AND_SPLINE/ARCHITECTURE.md) (`Plugins/Spline`, `SDK::ProceduralGeometryServiceId = 7`, `EditorViewportToolServiceId = 8`, `WorldQueryServiceId = 9`, `PluginBusServiceId = 10`, `AssetIOServiceId = 11`), [M34 Advanced World & Streaming](../MILESTONE_34_ADVANCED_WORLD_AND_STREAMING/ARCHITECTURE.md) (`kite.spline/Junction`, `kite.spline/WaterRibbon`, `WaterRibbonSurface`, non-destructive `TerrainSplineCarver`), [M35 Production Foliage](../MILESTONE_35_FOLIAGE_AND_VEGETATION/ARCHITECTURE.md) (`UpsertInstancedBatch` GPU indirect instancing, Foliage spline exclusion), and [M41 Plugin Editor UI Platform](../MILESTONE_41_PLUGIN_EDITOR_UI_AND_TOOL_MODES/ARCHITECTURE.md) / contextual `ViewportToolbar` (`SDK::EditorPanelServiceId = 12`, [`PluginPanelHost.cpp`](../../../Editor/src/Services/PluginPanelHost.cpp)). **Zero hard dependencies** on `M29`–`M30` or `M36`–`M39`.
- **Scheduling & Handoffs:** Runs in **Era 7** directly atop **M33–M35** and **M41**, closing every mathematical, viewport authoring, performance, open-world rendering, and Unreal/Unity/Godot feature-parity gap in `Plugins/Spline` while preserving strict C-ABI SDK boundaries (`0` `imgui.h`, `Jolt/`, `entt/`, or private `Engine/` leakage into plugins).
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture & 7 Resolved Spline Ecosystem Gaps

Auditing [`Plugins/Spline`](../../../Plugins/Spline/Spline.kiteplugin) against Unreal Engine 5 (`USplineComponent` / `USplineMeshComponent` / PCG Spline), Unity (`com.unity.splines`: `SplineContainer`, `SplineExtrude`, `SplineInstantiate`, `SplineAnimate`, `SplineData<T>`), and Godot 4 (`Path3D` / `Curve3D` / `PathFollow3D`) reveals **7 structural correctness, authoring, performance, and feature gaps**:

1. **Right-Handed Frame Correctness, Curve Math & Closed-Loop Stability (`C42-01`, `C42-02`):**
   - [`SplineCurve.cpp`](../../../Plugins/Spline/Runtime/src/SplineCurve.cpp#L220-L228) builds `baseRight = Cross(tUnit, altUp)` and `baseUp = Cross(baseRight, tUnit)`, producing a **left-handed reflection basis** (`det = -1`) for `[Right | Up | Tangent]`. Consequently, `FrameToQuaternionWxyz` collapses to the Identity quaternion `(1, 0, 0, 0)` for every horizontal spline regardless of heading (breaking `SplineFollower` and `SampleScatterTransforms` orientation), and [`SplineMeshDeformer.cpp`](../../../Plugins/Spline/Runtime/src/SplineMeshDeformer.cpp#L88-L101) mirrors meshes inside-out. Additionally, `Hermite` uses `+TangentIn` instead of `-TangentIn` in both `SplineCurve.cpp` and [`SplineCooker.cpp`](../../../Engine/Cooker/src/SplineCooker.cpp#L114-L127), `forwardIsZ = (spanZ >= 1e-3f) || (spanZ >= spanX)` forces `+X`-authored meshes onto `Z`, and `ClosedLoop` parallel transport accumulates twist seams (holonomy).
   - *Resolution:* Standardize a strictly right-handed (`det = +1`) frame table with configurable `SplineForwardAxis` (`NegZ` default `[+Right | +Up | -Tangent]` matching KiteEngine entity/camera convention, plus `PosZ` `[-Right | +Up | +Tangent]`, `PosX`, `NegX`, `PosY`, `NegY`); negate arrival tangents in `Hermite` (`m1 = -TransformVector(xf, TangentIn)`); upgrade Catmull-Rom to **Centripetal Catmull-Rom (`alpha = 0.5`)** with configurable `Tension` (`[0..1]`) to eliminate cusps/overshoots; distribute closed-loop holonomy twist `-deltaTheta * (d / L)` smoothly across arc length alongside Hermite `Width`/`RollDeg` interpolation; and replace `||` in `SplineMeshDeformer` with explicit `SplineDeformAxis` (`AutoLongest` using `spanZ >= spanX` plus explicit axis overrides).

2. **`spline-native-v3` Schema, Per-Knot Tangent Modes & Curve Operations (`C42-02`, `C42-03`):**
   - [`NativeSpline.hpp`](../../../Plugins/Spline/Runtime/include/KiteSpline/NativeSpline.hpp#L17-L40) stores only a global `Mode` and hardcodes `(-2,0,0)/(+2,0,0)` tangents on point insertion (`kite_spline_insert_point`), preventing mixed sharp/smooth corners and per-knot metadata.
   - *Resolution:* Introduce `spline-native-v3` (retaining 100% lossless migration for `spline-native-v1` and `spline-native-v2` in `NativeSpline::Read` and `SplineCooker::ParsePassiveSplinePayload`), adding per-knot `SplineKnotTangentMode::{Auto, Linear, Mirrored, Aligned, Free}`, `HeightScale`, and up to `8` named float `CustomAttributes` interpolated along arc length (analogous to Unity `SplineData<T>` / UE `USplineMetadata`). Replace hardcoded insertion tangents with `AutoComputeKnotTangents` and add `InsertPointOnSegment(distance)` (shape-preserving De Casteljau / Hermite split), `ReverseSpline`, `ResampleUniform`, `SimplifyRDP`, and `SmoothPositions`.

3. **Cached LUT Acceleration, BVH Closest-Point & Runtime Modularity (`C42-04`):**
   - [`SplinePluginRuntime.cpp`](../../../Plugins/Spline/Runtime/src/SplinePluginRuntime.cpp#L344-L357) (`1,984` lines, exceeding the `<= 1,000`-line TU standard) reconstructs `SplineArcLengthTable` from scratch on every `PluginBus`, `WorldQuery`, [`TerrainSplineCarver.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainSplineCarver.cpp#L114-L121), and [`FoliageScatterEngine.cpp`](../../../Plugins/Foliage/Runtime/src/FoliageScatterEngine.cpp#L278-L292) call, while `RebuildSplineDeformer` re-reads `.kite` files synchronously from disk on every viewport drag frame and entity `TransformComponent` edits do not propagate to linked `Junction`/`WaterRibbon`/Terrain layers.
   - *Resolution:* Cache local and world `SplineArcLengthTable` instances keyed by `(GeometryRevision, WorldTransformHash)` with world AABB pre-checks and a segment BVH + local refinement for `ClosestPoint`; cache decoded `ReadSourceMeshGeometry` buffers in RAM keyed by `(DeformerMeshPath, Revision)`; detect Edit-mode entity transform changes to trigger `NotifySplineModifiedImpl`; and decompose `SplinePluginRuntime.cpp` into 4 `<= 1,000`-line TUs (`SplineRuntimeCore.cpp`, `SplineRuntimeBusAndQueries.cpp`, `SplineRuntimeJunctionAndWater.cpp`, `SplineRuntimeExports.cpp`).

4. **SDK Viewport Overlay & 3D Gizmo Primitives + Complete 5-Component Editor UX (`C42-05`–`C42-08`):**
   - [`SplinePluginEditor.cpp`](../../../Plugins/Spline/Editor/src/SplinePluginEditor.cpp#L290-L325) draws only control-point spheres and disconnected tangent cubes (no interpolated spline curve, width corridor, or tangent arms because [`EditorViewportTool.hpp`](../../../Engine/PluginSDK/include/Kite/SDK/EditorViewportTool.hpp) lacks batched line overlay), cannot drag tangent handles or move points vertically (`Y`), fails `Shift+Click` placement in empty scenes without Terrain, spams `CaptureSnapshot` + Undo entries every slider frame, and omits Inspector/Toolbar controls for `SplineFollower`, `MaterialPath`, `TangentIn`, `CustomProfile`, `Junction::Arms`, and `WaterRibbon::TargetSplineEntityUUID`.
   - *Resolution:* Extend `SDK::EditorViewportToolServiceId = 8` (`StructSize`-tiered) with `DrawOverlayLines`, `KeyFlags` inside `ViewportMouseStatePOD::Reserved[3]` (`DeletePressed`, `EscapePressed`), and host-drawn 3D point translation gizmo handles (`ManipulatePointGizmo`); draw real interpolated curves, width edges, direction chevrons, and tangent arms in both Edit and Play modes (`UpdateBatch`); support viewport tangent handle dragging (`Mirrored`/`Aligned`/`Free`), 3D XYZ dragging, `Y = DragPlaneY`/`Y = 0` empty-scene ray fallback, `Ctrl+Click` mid-segment split, `Alt+Drag` extrude, `Delete` removal, multi-point selection, and `SurfaceSnapMode::{Off, Terrain, AnySurface}`; coalesce drag/slider Undo snapshots on release; and split `SplinePluginEditor.cpp` (`<= 1,000` lines/TU) with complete Inspector + contextual `ViewportToolbar` + Create Entity templates across all 5 components (`Spline`, `SplineFollower`, `Junction`, `WaterRibbon`, `SplineScatter`).

5. **Open-World Chunked Extrusion, Multi-Material Slots, Crease Normals & GPU-Instanced `SplineScatter` (`C42-09`, `C42-10`):**
   - [`SplineExtruder.cpp`](../../../Plugins/Spline/Runtime/src/SplineExtruder.cpp#L228-L252) emits a single monolithic proxy per spline (causing multi-kilometer roads to evaluate LOD distance against the center of a giant AABB), ignores `MaterialSlot` fields, averages normals across 90° curb corners without splitting vertices, and `SampleScatterTransforms` has no component/GPU-instancing consumer.
   - *Resolution:* Split long splines into spatial chunks (`ChunkLength`, default `64 m`) with per-chunk 3-LOD chains and tight local AABBs; honor `MaterialSlot` (`NativeSpline::MaterialSlots[]`) as separate material-bound sub-proxies; split profile vertices across hard creases (`CreaseAngleDeg`, default `35°`) and preserve tangent handedness (`Tangent[3]`); add optional Start/End Caps and closed-loop integer UV seam lock; upgrade `SplineMeshDeformer` with explicit `ForwardAxis`, `ScaleToSplineWidth`, `LateralOffset`/`VerticalOffset`, `Range [0..1]`, `StartCapMeshPath`/`EndCapMeshPath`, dedicated `DeformerMaterialPath`, and spatial chunking; and add **`kite.spline/SplineScatter`** (`spline-scatter-v1`, `AlongCurve` & `ClosedAreaFill`) backed by `SDK::ProceduralGeometryServiceId = 7` `UpsertInstancedBatch` (`GPUIndirectCuller` `space8`).

6. **Production `SplineFollower` 2.0, Rotated `Junction` 2.0 & Physically-Plausible `WaterRibbon` 2.0 (`C42-11`):**
   - `SplineFollower` lacks UI, easing, Edit-mode preview, and kinematic physics movement; `Junction` ignores entity rotation/scale and overlaps arm apron quads; `WaterRibbon` ignores `ShorelineBlendWidth` and `ClosedLoop`, fails to update material overrides live, and applies mass-independent constant buoyancy forces.
   - *Resolution:* Upgrade `SplineFollower` with `NormalizedProgress [0..1]`, `Duration` vs `Speed`, `SplineEaseMode::{Linear, EaseIn, EaseOut, EaseInOut}`, configurable `ForwardAxis`/`UpAxis`, `UseKinematicPhysics` (`MoveKinematic`), Edit-mode preview, and `PluginBus` arrival/loop events; transform `Junction` arm vectors into entity local space, eliminate overlapping apron Z-fighting, and add arm endpoint auto-snap; wire `WaterRibbon::ShorelineBlendWidth`, `ClosedLoop` canals, live material updates, and mass/volume-aware Archimedes buoyancy + linear velocity drag.

7. **Gameplay Scripting Read/Write API & Headless Cooker / Runtime `.kitephys` Parity (`C42-12`–`C42-14`):**
   - [`ScriptableEntity.hpp`](../../../Engine/Scene/include/Kite/ScriptableEntity.hpp#L350-L353) exposes only `SampleSplineAtDistance` and `ClosestPointOnSpline` (missing `GetSplineLength`, attributes, and runtime mutation); [`ProjectCooker.cpp`](../../../Engine/Cooker/src/ProjectCooker.cpp#L1416-L1459) pre-cooks `derived/phys/spline_*.kitephys` that `SplineRuntime` never loads; and [`SplineCooker.cpp`](../../../Engine/Cooker/src/SplineCooker.cpp#L343-L360) emits false `T003` self-intersection warnings for valid 3D bridges/overpasses.
   - *Resolution:* Extend `SDK::WorldQueryServiceId = 9`, [`WorldQueryRegistry.hpp`](../../../Engine/Scene/include/Kite/WorldQueryRegistry.hpp), and non-virtual `ScriptableEntity` ABI v5 (`KITE_SCRIPT_ABI_VERSION == 5` preserved) with `GetSplineLength`, `SampleSplineAtParam`, `GetSplinePointCount`, `GetSplineControlPoint`, `SampleSplineAttribute`, right-handed `Orientation` quaternion, and runtime mutation (`ClearSplinePoints`, `AddSplinePoint`, `SetSplinePoint`, `RebuildSpline`); align `SplineCooker` with `SplineExtruder` math/profiles; add 3D vertical-clearance checks to `HasDegenerateOrSelfIntersectingSegments`; load pre-cooked `.kitephys` binaries in Strict VFS Shipping builds; and wire `Junction` + `SplineScatter` into `CookGraphBuilder` and `NavigationGeometryAdapter`.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

All Milestone 42 changes obey [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) (`0` boundary violations):

| Layer | Module(s) | Owns in M42 | Must Exclude |
|---|---|---|---|
| **Level 0** | `PluginSDK` (`Engine/PluginSDK`) | `StructSize`-tiered `EditorViewportToolServiceId = 8` (`DrawOverlayLines`, `ManipulatePointGizmo`, `ViewportMouseStatePOD::KeyFlags`) & `WorldQueryServiceId = 9` (`GetSplineLength`, `SampleSplineAtParam`, `GetSplinePointCount`, `GetSplineControlPoint`, `SampleSplineAttribute`, runtime mutation endpoints), `Contracts/WorldPluginContracts.hpp` (`SplineCurveInterfaceV2` / `SplineFollowerEventV1`), and `CMakeLists.txt` SHA-256 fingerprint update. | `Scene`, `SceneRendering`, `imgui.h`, `Jolt/`, `entt/` |
| **Level 3** | `Scene` (`Engine/Scene`) | `WorldQueryRegistry` spline length/param/knot/attribute & mutation bridges + non-virtual `ScriptableEntity` ABI v5 helpers (`KITE_SCRIPT_ABI_VERSION == 5` preserved). | `Plugins/Spline`, `imgui.h`, `Editor/*`, `RHISceneRenderer.hpp` |
| **Level 4** | `Plugins/Spline` | Modular `SplineRuntime` (`<= 1,000`-line TUs: right-handed curve math, `spline-native-v3`, cached LUT/BVH, source mesh cache, spatial-chunked multi-material/crease/capped `SplineExtruder` & `SplineMeshDeformer` 2.0, GPU-instanced `SplineScatter`, `SplineFollower` 2.0, rotated `Junction` 2.0, physical `WaterRibbon` 2.0, cooked `.kitephys` load) & modular `SplineEditor` (5-component Inspectors, contextual `ViewportToolbar`, 3D gizmos, coalesced Undo). | `Engine/*` private headers, `imgui.h`, `Jolt/`, `entt/`, `Kite::Core`, `Kite::Asset` |
| **Level 5** | `PluginServices`, `Editor`, `Cooker`, `Runtime` | **`PluginServices`:** `EditorViewportToolService.cpp` (`DrawOverlayLines`, `ManipulatePointGizmo`), `WorldQueryService.cpp`, Edit-mode transform sync propagation. **`Editor`:** `ViewportSceneWindow.cpp` (`KeyFlags`, empty-plane fallback, 3D gizmo host draw, depth-tested overlay forwarding). **`Cooker`:** `SplineCooker.cpp` (math/profile parity, 3D vertical-clearance `T003` check), `CookGraphBuilder.cpp` (`MaterialSlots`, `Junction`, `SplineScatter`), `NavigationGeometryAdapter.cpp` (`Junction` walkable emission). **`Runtime`:** Strict VFS `.kitephys` spline collider fast-path. | `Cooker` excludes `Scene`/`Plugins/Spline`; `Editor` excludes direct `Plugins/Spline` includes |

---

## 3. Architecture & Data-Flow Diagram

```mermaid
flowchart LR
    subgraph EditorHost ["Editor Host & Contextual ViewportToolbar"]
        VPT["ViewportToolbar + 5-Component Inspectors<br/>(Spline, Follower, Junction, WaterRibbon, Scatter)"]
        VSW["ViewportSceneWindow<br/>(KeyFlags, 3D Gizmo, Overlay Lines, Surface Raycast)"]
    end

    subgraph SDKBridge ["Engine/PluginServices (C-ABI SDK Gateways)"]
        EVT["EditorViewportToolServiceId = 8<br/>(DrawOverlayLines, ManipulatePointGizmo, Undo)"]
        EPS["EditorPanelServiceId = 12<br/>(PluginPanelHost Drawers & Popovers)"]
        PGS["ProceduralGeometryServiceId = 7<br/>(Chunked LOD Chains + UpsertInstancedBatch)"]
        WQS["WorldQueryServiceId = 9 + PluginBus = 10<br/>(Cached Queries & Runtime Spline Mutation)"]
        AIO["AssetIOServiceId = 11 + Physics = 4 + Nav = 5"]
    end

    subgraph SplinePlugin ["Plugins/Spline (Modular <= 1,000-Line TUs)"]
        Curve["SplineCurve + Cached LUT/BVH<br/>(Right-Handed, Centripetal CR, Hermite, Holonomy)"]
        Gen["Chunked Extruder & Deformer 2.0<br/>(Multi-Mat Slots, Crease Normals, Caps)"]
        Inst["SplineScatter (GPU Instanced)<br/>+ Follower 2.0 + Junction 2.0 + WaterRibbon 2.0"]
    end

    subgraph Consumers ["Engine & World Consumers"]
        World["TerrainSplineCarver + FoliageScatter<br/>(AABB + Cached LUT, 0 Rebuilds/Query)"]
        Script["ScriptableEntity ABI v5<br/>(Read/Write Spline Gameplay API)"]
        Cook["Engine/Cooker + Strict VFS Runtime<br/>(3D Linter, Parity Extrude, .kitephys Load)"]
    end

    VPT --> EPS
    VSW <--> EVT
    EPS --> SplinePlugin
    EVT --> SplinePlugin
    Curve --> Gen
    Curve --> Inst
    Gen --> PGS
    Inst --> PGS
    SplinePlugin --> AIO
    SplinePlugin --> WQS
    WQS --> World
    WQS --> Script
    Cook --> SplinePlugin
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.6`) & Explicit Non-Goals

### 4.1 Mathematical, Schema & Caching Contracts (`M42-A0`–`A1`)
- **Right-Handed Frame & Axis Basis (`SplineCurve.hpp/.cpp`):** Every LUT entry guarantees `dot(Cross(Right, Up), -Forward) > 0.999` (or `+Forward` per `SplineForwardAxis`). `FrameToQuaternionWxyz` maps the right-handed basis matrix (`det = +1`) to unit `(w, x, y, z)` quaternions with `< 1e-4` angular error across full `360°` XZ yaw, vertical climbs, and `±360°` roll banking.
- **Curve Evaluators:** `Linear`, `CentripetalCatmullRom` (`alpha = 0.5` chord parameterization + `Tension`), `CubicBezier`, and `Hermite` (`m0 = TransformVector(TangentOut)`, `m1 = -TransformVector(TangentIn)`). Closed loops apply total holonomy twist correction `-deltaTheta * (d / L)` when `ParallelTransport` frames wrap end-to-start.
- **Schema (`spline-native-v3`):** Stores per-spline `ForwardAxis`, `Tension`, `ChunkLength`, `CreaseAngleDeg`, `StartCap`/`EndCap`, `MaterialSlots[]`, and per-knot `TangentMode`, `HeightScale`, and `CustomAttributes[8]`. `Read()` accepts `spline-native-v1`, `spline-native-v2`, and `spline-native-v3` deterministically.
- **Caching & BVH:** `SplineRuntime` caches `LocalTable` (invalidated on `GeometryRevision`) and `WorldTable` (invalidated on `GeometryRevision` or `Transform` epoch/hash change) plus a segment AABB BVH for `O(log N)` `ClosestPoint` queries and a RAM cache for `ReadSourceMeshGeometry` payloads.

### 4.2 SDK & `ScriptableEntity` ABI v5 Extensions (`M42-B1`, `M42-D1`)
- **`EditorViewportToolServiceId = 8` (`StructSize`-tiered):** Preserves `kEditorViewportToolServiceV1Size`; appends `DrawOverlayLines(user, owner, sceneId, const DebugLineDesc* lines, uint32_t count)` and `ManipulatePointGizmo(user, owner, sceneId, uint32_t op, float* inOutPos3, bool* outActive, bool* outFinished)`. Reuses `ViewportMouseStatePOD::Reserved[3]` as `KeyFlags` + `2` reserved bytes without altering struct size.
- **`WorldQueryServiceId = 9` (`StructSize`-tiered) & `ScriptableEntity` ABI v5:** Preserves `kWorldQueryServiceV1Size` and `KITE_SCRIPT_ABI_VERSION == 5` (non-virtual helpers only); appends `GetSplineLength`, `SampleSplineAtParam`, `GetSplinePointCount`, `GetSplineControlPoint`, `SampleSplineAttribute`, and runtime mutation (`ClearSplinePoints`, `AddSplinePoint`, `SetSplinePoint`, `RebuildSpline`), plus `Orientation` quaternion on `WorldSplineSamplePOD` / `SplineQuerySample`.

### 4.3 Interactive Viewport Authoring & 5-Component Editor Matrix (`M42-B1`–`B2`)

| Component | Contextual `ViewportToolbar` / Popover | Viewport Interaction & Gizmos | Inspector Role |
|---|---|---|---|
| **`kite.spline/Spline`** | Knot Tangent Mode (`Auto`/`Linear`/`Mirrored`/`Aligned`/`Free`), Add/Split/Delete, Reverse/Smooth/Resample, Snap (`Off`/`Terrain`/`AnySurface`), Profile & `CustomProfile` editor, `MaterialSlots`, Chunk/Crease/Deformer settings | Real interpolated curve, width corridor, direction chevrons, draggable `TangentIn`/`TangentOut` arms, 3D XYZ gizmo, `Shift+Click` (empty plane fallback), `Ctrl+Click` split, `Alt+Drag` extrude, `Delete`, coalesced Undo | Summary, `"Open Spline Edit Mode"`, `MaterialSlots`, Extrusion/Deformer/Physics/Nav toggles |
| **`kite.spline/SplineFollower`** | *(Driven via Inspector + live Edit-mode scrub)* | Live Edit-mode transform preview along target spline | `TargetSplineEntityUUID` picker, `Speed` / `Duration`, `Progress [0..1]`, `EaseMode`, `LoopMode`, `ForwardAxis`/`UpAxis`, `UseKinematicPhysics`, `AlignToTangent`, `ApplyBanking`, offsets |
| **`kite.spline/Junction`** | *(Driven via Inspector)* | Endpoint snap helper to connected splines | `Topology` (`T`/`X`/`Y`/`Roundabout`), `FilletRadius`, `InnerIslandRadius`, `DefaultWidth`, `MaterialPath`, `SurfaceTag`, editable `Arms[]` (`SplineEntity`, `AttachEnd`, `Width`, `RollDeg`, `Crosswalk`) |
| **`kite.spline/WaterRibbon`** | *(Driven via Inspector + `WaterFlow` debug channel)* | Flow arrows & depth preview | `TargetSplineEntityUUID` picker, `MaterialPath`, `Width`, `Depth`, `FlowSpeed`, `BuoyancyDensity`, `DragCoefficient`, `ShorelineBlendWidth`, `SurfaceOffsetY`, `EnableSensor`, `ExportNavWater` |
| **`kite.spline/SplineScatter`** | *(Driven via Inspector + reseed trigger)* | Scatter preview / exclusion bounds | `TargetSplineEntityUUID`, `DistributionMode` (`AlongCurve`/`ClosedAreaFill`), `Spacing`, `Density`, `Seed`, `MeshPath`, `MaterialPath`, random scale/yaw/jitter, `AlignToSpline`, `SnapToTerrain` |

### 4.4 Open-World Chunked Extrusion, Deformer 2.0 & `SplineScatter` (`M42-C1`)
- **Chunked Extrusion:** Curves longer than `ChunkLength` (`64 m` default, `0` = single proxy) emit contiguous spatial chunk proxies (`ProxyId` pool) with `>= 1` overlap ring at chunk boundaries for crack-free seams, tight per-chunk bounds, independent 3-LOD chains, and sub-proxies per active `MaterialSlot`.
- **Deformer 2.0:** Explicit `ForwardAxis`, `ScaleToSplineWidth`, `LateralOffset`, `VerticalOffset`, `RangeStart01`..`RangeEnd01`, `StartCapMeshPath`/`EndCapMeshPath`, `DeformerMaterialPath`, and chunked proxy emission.
- **`SplineScatter`:** Generates `FoliageInstancePOD` arrays using deterministic PCG hashing (uniform arc-length along curve or 2D polygon point-in-loop + Poisson-disk fill inside `ClosedLoop` splines), submitted through `ProceduralGeometryServiceId = 7` `UpsertInstancedBatch` onto `GPUIndirectCuller` (`space8`).

### 4.5 Follower 2.0, Junction 2.0, Physical WaterRibbon 2.0 & Cooker Parity (`M42-C2`, `M42-D2`)
- **Physical `WaterRibbon`:** Computes displaced volume fraction from entity local bounds/shape approximation, applies upward Archimedes lift `rho * g * V_submerged` + velocity-proportional linear drag `-k * v_rel` (via `PhysicsService::GetLinearVelocity` with zero heap allocations per fixed tick), and supports `ClosedLoop` canals plus `ShorelineBlendWidth` vertex fade.
- **Cooker & Runtime Parity:** `ProjectCooker` cooks `SplineRoadMesh` using identical `SplineExtruder` profile/curve math (`SplineCooker`) and writes `derived/phys/spline_<hash>.kitephys`; `SplineRuntime::Start()` checks `AssetIOService::ReadVfsBinary` for pre-cooked `.kitephys` (via `PhysicsService::CreateCookedStaticMeshBody` or cached payload fast-path) before falling back to runtime triangle mesh cooking. `HasDegenerateOrSelfIntersectingSegments` enforces XZ intersection **only when vertical clearance `|yA - yB| < ClearanceThreshold`**, eliminating false `T003` warnings on 3D overpasses and spirals.

### 4.6 Explicit Non-Goals (Out of Scope for M42)
- No raw `ImGuiContext*`, `imgui.h`, `Jolt/`, or `entt/` headers exposed across `PluginSDK` or `Plugins/Spline`.
- No separate 2D screen-space `Path2D`/`Curve2D` UI/Canvas2D spline system (M42 focuses on 3D world authoring).
- No autonomous traffic-light / vehicle-AI lane-graph simulation atop `Junction` (left to `Plugins/AI` & `Plugins/Vehicle`).
- No GPU Navier-Stokes / shallow-water heightfield fluid simulation for `WaterRibbon`.
