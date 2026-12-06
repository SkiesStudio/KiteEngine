# Milestone 42 Closure Report — Spline System 2.0 (`M42-A0`..`M42-D2`)

- **Milestone:** `MILESTONE_42_SPLINE_SYSTEM_2_0` (Phases `71.0`–`71.3`, `main` branch)
- **Status:** **Completed & Verified** (`4` Waves / `8` Batches / `16` Atomic Checkpoints)
- **Canonical Plan:** [`PLAN.md`](../milestones/MILESTONE_42_SPLINE_SYSTEM_2_0/PLAN.md)
- **Architecture Spec:** [`ARCHITECTURE.md`](../milestones/MILESTONE_42_SPLINE_SYSTEM_2_0/ARCHITECTURE.md)

---

## 1. Commit Ledger (`M42-A0`..`M42-D2`)

| Batch | Commit | Summary |
|---|---|---|
| `M42-A0` | `5a331ac9` | Right-handed spline math (`det = +1`, `FrameToQuaternionWxyz` yaw, Hermite `-TangentIn`, Centripetal CR, closed-loop holonomy, Deformer `forwardIsZ`), `spline-native-v3` (`TangentMode`, `HeightScale`, `CustomAttributes[8]`), and curve ops (`InsertPointOnSegment`, `Reverse`, `Resample`, `SimplifyRDP`, `Smooth`). |
| `M42-A1` | `c420b719` | `(GeometryRevision, TransformHash)` cached LUTs & segment AABB BVH (`1265.58x` lookup speedup), source-mesh RAM cache, modular 4-TU `SplineRuntime` split (`<= 950` lines/TU), and `KiteM42SplineMathAndCacheTests`. |
| `M42-B1` | `39184945` | `SDK::EditorViewportToolServiceId = 8` extensions (`DrawOverlayLines`, `ManipulatePointGizmo`, `ViewportMouseStatePOD::KeyFlags`) and interactive viewport curve/tangent/gizmo authoring with release-coalesced Undo. |
| `M42-B2` | `4c706e90` | Modular 3-TU `SplineEditor` split, complete multi-component Inspector/`ViewportToolbar`/CreateEntity UI (`Spline`, `SplineFollower`, `Junction`, `WaterRibbon`, `SplineScatter`), and `KiteM42SplineEditorAuthoringTests` (`8/8` checks). |
| `M42-C1` | `078525a3` | Spatial-chunked multi-LOD (`LOD0/1/2`) & multi-material (`MaterialSlots[]`) `SplineExtruder`, `CreaseAngleDeg` sharp normals, Start/End Caps, `SplineMeshDeformer` 2.0, and GPU-instanced `kite.spline/SplineScatter` (`UpsertInstancedBatch`). |
| `M42-C2` | `a7edcad0` | `SplineFollower` 2.0 (Edit preview, `Duration`, `SplineEaseMode`, `SplineFollowerEventV1`), rotated `Junction` 2.0 (arm snap, zero Z-fighting), physical `WaterRibbon` 2.0 (`ShorelineBlendWidth`, `ClosedLoop`, zero-alloc volume buoyancy + drag), and `KiteM42SplineOpenWorldTests`. |
| `M42-D1` | `371dd653` | `StructSize`-tiered `SDK::WorldQueryServiceId = 9` & non-virtual `ScriptableEntity` ABI v5 Read/Write spline helpers (`KITE_SCRIPT_ABI_VERSION == 5`), `SplineCooker` Centripetal/profile parity, 3D vertical-clearance `T003` overpass check, `CookGraphBuilder` + `NavigationGeometryAdapter` tracking for `Junction`/`SplineScatter`, and Strict VFS `.kitephys` `SplineRoadMesh` fast-path restoration via `CookManifest`. |
| `M42-D2` | *(HEAD — closure commit)* | `KiteM42SplineGameplayAndCookerTests` (`M42SplineGameplayAndCookerTests`), `Plugins/Spline/Spline.kiteplugin` (`2.0.0`), `Plugins/Spline/README.md`, `ROADMAP.md` & milestone docs cutover, and this closure report. |

---

## 2. Canonical Requirement Traceability (`C42-01`..`C42-14`)

| Req ID | Verification Evidence & Status |
|---|---|
| `C42-01` | **Verified** — `KiteM42SplineMathAndCacheTests`, `SplinePluginTests` (`det = +1`, yaw `< 1e-4`, Centripetal CR, Hermite `-TangentIn`, closed-loop twist `< 0.01°`, `SplineMeshDeformer` axis detection). |
| `C42-02` | **Verified** — `KiteM42SplineMathAndCacheTests` (`spline-native-v1/v2/v3` roundtrip, `TangentMode`, `HeightScale`, `CustomAttributes[8]`). |
| `C42-03` | **Verified** — `KiteM42SplineMathAndCacheTests` (`AutoComputeKnotTangents`, `InsertPointOnSegment`, `ReverseSpline`, `ResampleUniform`, `SimplifyRDP`, `SmoothPositions`). |
| `C42-04` | **Verified** — `KiteM42SplineMathAndCacheTests` (`1265.58x` cached BVH `ClosestPoint` speedup), `TerrainLayerAndErosionTests`, `FoliageScatterTests`, modular 4-TU `SplineRuntime` split (`<= 950` lines/TU). |
| `C42-05` | **Verified** — `ArchitectureBoundaryChecks` (`0` violations), `KiteM42SplineEditorAuthoringTests` (`DrawOverlayLines`, `ManipulatePointGizmo`, `KeyFlags`, `kEditorViewportToolServiceV1Size` preserved). |
| `C42-06` | **Verified** — `KiteM42SplineEditorAuthoringTests` (Edit & Play curve/width/chevron/tangent-arm overlay lines, tangent handle drag, 3D XYZ gizmo, empty-scene `Shift+Click`). |
| `C42-07` | **Verified** — `KiteM42SplineEditorAuthoringTests` (`Ctrl+Click` split, `Alt+Drag` extrude, `Delete`, multi-select, `SurfaceSnapMode`, `1` Undo entry per drag). |
| `C42-08` | **Verified** — `KiteM42SplineEditorAuthoringTests`, `KiteM42SplineOpenWorldTests`, `SplinePluginTests` (modular 3-TU `SplineEditor`, 5 Inspectors/Templates with `kite.spline/Spline` first). |
| `C42-09` | **Verified** — `KiteM42SplineOpenWorldTests` (chunked 3-LOD proxies, `MaterialSlot` sub-proxies, sharp `CreaseAngleDeg` split, Start/End Caps, Deformer 2.0). |
| `C42-10` | **Verified** — `KiteM42SplineOpenWorldTests` (`kite.spline/SplineScatter` `AlongCurve` & `ClosedAreaFill`, `UpsertInstancedBatch`). |
| `C42-11` | **Verified** — `KiteM42SplineOpenWorldTests`, `SplineNetworkAndWaterTests`, `SplineNetworkAndWaterTests_GPU` (`Follower` 2.0, `Junction` 2.0, `WaterRibbon` 2.0 buoyancy/drag/blend). |
| `C42-12` | **Verified** — `KiteM42SplineGameplayAndCookerTests` (`Test_ScriptableEntitySplineReadWriteAPI`: `GetSplineLength`, `SampleSplineAtParam`, `GetSplinePointCount`, `GetSplineControlPoint`, `SampleSplineAttribute`, `Orientation` `det > 0.99`, `ClearSplinePoints`/`AddSplinePoint`/`SetSplinePoint`/`RebuildSpline`). |
| `C42-13` | **Verified** — `KiteM42SplineGameplayAndCookerTests` (`Test_SplineCookerParityBridgeAndPassivePayloads`: 6 m 3D bridge clearance vs `< 2 m` intersection, `CrownedRoadWithCurbs` 9-vert topology, `Junction`/`Scatter` passive parse & nav soup; `Test_PreCookedSplinePhysicsRestoreFastPath`: `CookedShapeRestores=1` + `CastRay` hit on mounted `.kitepak` `.kitephys`), `verify_runtime_export.py`. |
| `C42-14` | **Verified** — `Plugins/Spline/Spline.kiteplugin` (`2.0.0`), `Plugins/Spline/README.md`, `check_architecture.py` (`0` violations), `.cpp` TU hygiene (`<= 950` lines), Debug/Release CPU (`16/16`), Release GPU (`2/2`), Shipping Export (`5/5`), and closure docs. |

---

## 3. Observed Verification Results

1. **Architecture Boundary Check (`scripts/check_architecture.py --root .`):**
   - **PASS** (`Files scanned: 1072; CMake files: 36; KITE_ARCH_CHECK PASS`, `0` violations).
   - Zero `<imgui.h>`, `<Jolt/...>`, `<entt/...>`, or private `Engine/*` includes inside `Engine/PluginSDK` or `Plugins/Spline/`.
2. **`Plugins/Spline/**/*.cpp` Translation Unit Hygiene (Target `<= 1,000` lines):**
   - `Plugins/Spline/Runtime/src/SplineRuntimeCore.cpp`: `950` lines
   - `Plugins/Spline/Runtime/src/SplineCurve.cpp`: `923` lines
   - `Plugins/Spline/Runtime/src/SplineRuntimeExports.cpp`: `801` lines
   - `Plugins/Spline/Runtime/src/SplineRuntimeJunctionAndWater.cpp`: `682` lines
   - `Plugins/Spline/Editor/src/SplinePluginEditor.cpp`: `608` lines
   - `Plugins/Spline/Runtime/src/SplineExtruder.cpp`: `579` lines
   - `Plugins/Spline/Editor/src/SplineEditorViewportTool.cpp`: `546` lines
   - `Plugins/Spline/Runtime/src/SplineRuntimeBusAndQueries.cpp`: `506` lines
   - `Plugins/Spline/Editor/src/SplineEditorInspectors.cpp`: `491` lines
   - `Plugins/Spline/Runtime/src/SplineJunction.cpp`: `424` lines
   - `Plugins/Spline/Runtime/src/SplineWaterRibbon.cpp`: `366` lines
   - `Plugins/Spline/Runtime/src/SplineScatter.cpp`: `311` lines
   - `Plugins/Spline/Runtime/src/SplineMeshDeformer.cpp`: `270` lines
   - `Plugins/Spline/Runtime/src/SplineFollower.cpp`: `267` lines
   - `Plugins/Spline/Runtime/src/SplineRuntimeScatter.cpp`: `193` lines
   - **Result:** `15/15` files compliant (`max = 950 <= 1,000` lines).
3. **Debug Build & CPU CTest (`cmake --build build --config Debug -j 8`):**
   - Suite run (`ArchitectureBoundaryChecks|WorldAuthoringSDKTests|KiteM41.*|M42.*|Spline.*|Terrain.*|Foliage.*`):
     - Initial 16-test Debug `-L cpu -j 8` run passed `15/16`; after fixing test harness setup (`Schema=2`, passive text token formatting, removing temporary diag output) in `Test_M42SplineGameplayAndCooker.cpp`, isolated `M42SplineGameplayAndCookerTests` re-built cleanly and passed `1/1` (`0.11s`, `CookedShapeRestores=1`).
4. **Release Build & CPU CTest (`cmake --build build --config Release -j 8`):**
   - Full `227/227` Release targets built with `0` errors.
   - `ctest --test-dir build -C Release -L cpu -j 8 -R "^(ArchitectureBoundaryChecks|WorldAuthoringSDKTests|KiteM41.*|M42.*|Spline.*|Terrain.*|Foliage.*)$" --output-on-failure`:
     - **`16/16` (`100%` tests passed, `0` failed, `5.22s`)**:
       `ArchitectureBoundaryChecks`, `WorldAuthoringSDKTests`, `SplinePluginTests`, `M42SplineMathAndCacheTests`, `M42SplineEditorAuthoringTests`, `M42SplineOpenWorldTests`, `M42SplineGameplayAndCookerTests`, `SplineNetworkAndWaterTests`, `TerrainPluginTests`, `TerrainLayerAndErosionTests`, `FoliageSDKTests`, `FoliageScatterTests`, `FoliageRenderingTests`, `FoliagePhysicsAndInteractionTests`, `KiteM41PluginPanelContractTests`, `KiteM41ActivityRailLifecycleTests`.
5. **Release GPU Parity CTests (`-L gpu -j 1`, NVIDIA GeForce RTX 3070 D3D12 + Vulkan 1.3):**
   - `ctest --test-dir build -C Release -L gpu -j 1 -R "^(SplineNetworkAndWaterTests_GPU|WorldAuthoringGPUParityTests)$" --output-on-failure -V`:
     - **`2/2` (`100%` tests passed, `0` failed, `7.71s`)** (`WorldAuthoringGPUParityTests` & `SplineNetworkAndWaterTests_GPU`).
6. **Shipping Runtime Export Verification (`scripts/verify_runtime_export.py --configuration Release`):**
   - **`5/5` (`PASS`, `704.28s`)**: `empty`, `vehicle`, `spline`, `terrain`, and `project` static runtime exports validated across `packaged-preflight`, import checks, headless `dx12` startup, `vulkan` startup, and strict `missing-package` rejection (`exit 1`).

---

## 4. `NOT RUN` Ledger

| Check | Status | Notes |
|---|---|---|
| Interactive desktop `KiteEditor.exe` GUI viewport mouse drag/gizmo visual session | `NOT RUN` | Automated headless CPU, D3D12/Vulkan GPU, SDK gizmo/overlay/undo, and packaged Shipping runtime tests all ran and passed; manual desktop window mouse/visual interaction was not launched in this session. |
