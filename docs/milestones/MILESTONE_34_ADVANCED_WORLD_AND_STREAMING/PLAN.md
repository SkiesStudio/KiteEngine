# Milestone 34 — Advanced Open-World Authoring: Non-Destructive Terrain Layers, Road/River Networks & World Streaming Plan

**Status:** **Completed & Verified (`C34-01`..`C34-09`)** — `feat/m33-terrain-spline` (`12` Checkpoints `M34-A0.1` → `M34-C2.2`); see [Closure Report](../../reviews/M34_CLOSURE_REPORT.md).  
**Execution Structure:** **3 Release Waves / 6 Batches (`M34-A0`..`M34-C2`) / 12 Atomic Checkpoints (`M34-A0.1` → `M34-C2.2`)** across Phases `63.0`–`63.2`, covering **9 canonical requirements (`C34-01`..`C34-09`)**.  
**Baseline:** Post-M33 (`Plugins/Terrain`, `Plugins/Spline`, `ProceduralGeometryServiceId = 7`, `PhysicsServiceId = 4` `HeightField`/`Mesh`, `NavigationServiceId = 5` `InvalidateWalkableBounds`, `EditorViewportToolServiceId = 8`, `WorldQueryServiceId = 9`, `PluginBusServiceId = 10`, `AssetIOServiceId = 11`), M32 (`EngineWind` `b12`), M22 (`SimulationScale`), M24 (`MemoryTelemetryRegistry`, `ViewportDebugDrawSettings`), and M21 (`KTDC`/`KTPK` v2).  
**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).  
**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`, use `-j 8` for builds & `-L cpu` tests, and keep `-L gpu` tests sequential (`-j 1`) per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary, Release Waves & Non-Goals

1. **Wave 0 (`M34-A0`–`A1`, Phase `63.0`) — Non-Destructive Terrain Edit Layers & Multi-Step Erosion:** Upgrade `KTDC` `TERR` to v2 (`LAYR` section) with an ordered non-destructive height/splat layer stack (`Base`, `Sculpt`, `Stamp`, `Erosion`, `SplineCarveLayer`), `Add`/`Max`/`Min`/`Alpha` blending, mute/solo/lock controls, and dirty-chunk live recomposition whenever carved splines are moved, edited, or deleted; implement asynchronous `enkiTS` **Hydraulic & Thermal Erosion** producing height-delta layers and normalized `R8_UNORM` flow/deposition maps feeding Auto-Splat.
2. **Wave 1 (`M34-B1`–`B2`, Phase `63.1`) — Multi-Spline Road Junctions & Spline Water/Rivers:** Implement `kite.spline/Junction` (T/X/Y multi-spline deck stitching, continuous crosswalk/lane UVs, smooth banking, `MeshShape`, M31 `NavAreaId::Road`, non-destructive junction carving) and `kite.spline/WaterRibbon` (flow-aligned river/canal meshes, Terrain-depth shoreline foam/absorption via `WorldQueryServiceId = 9`, M32 `EngineWind` `b12` ripples, `< 64`-DWORD `WaterRibbonSurface` shader across D3D12/Vulkan, Jolt sensor/buoyancy volume, `NavAreaId::Water`, and default-off `WaterFlow` M24 debug overlay).
3. **Wave 2 (`M34-C1`–`C2`, Phase `63.2`) — Open-World Chunk Streaming, Distant Terrain HLOD (`4km–16km+`) & Closure:** Implement asynchronous `enkiTS` `KTDC` `TERR` v2 chunk paging over `KTPK` v2 / `DerivedCacheStore` with hysteresis rings and strict RAM/VRAM telemetry budgets (`"WorldStreamingChunks"` in M24 `MemoryTelemetryRegistry`), pre-cooked **Distant Terrain HLOD** proxy meshes with seamless border skirts (`TerrainCooker` + `AssetLinter` `W001`–`W003`), coordinated mount/unmount of Jolt colliders, M22 Simulation Scale dormancy rings, M31 tiled NavMesh volumes, default-off `StreamingRings` M24 overlay, Strict VFS `KiteRuntime` validation, and `docs/reviews/M34_CLOSURE_REPORT.md`.

**Explicit Non-Goals:**
- GPU-instanced Foliage, Trees, Grass, Hierarchical Tree Wind, Persistent Grass Bending, Proximity Tree Collision & Octahedral Impostors live in dedicated [Milestone 35 (`Plugins/Foliage`)](../MILESTONE_35_FOLIAGE_AND_VEGETATION/PLAN.md).
- Arbitrary 3D voxel terrains, overhangs, and caves remain out of scope (Terrain uses 2.5D heightfields with quad hole masks).
- Real-time fluid CFD simulation for oceans/waves outside spline-driven `WaterRibbon` rivers/canals remains out of scope.
- Plugin DLLs (`Spline*`, `Terrain*`) remain permanently prohibited from linking Engine, EnTT, Jolt, RHI, Renderer, or ImGui headers directly ([`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json)).

---

## 2. Atomic Checkpoint Schedule

### Wave 0 — Non-Destructive Terrain Edit Layers & Multi-Step Erosion (`M34-A0.1`..`M34-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M34-A0.1** | `C34-01` | `Plugins/Terrain/Runtime/` (`TerrainContainer.*`, `TerrainLayerStack.*`, `TerrainPluginRuntime.cpp`) | Upgrade `KTDC` `TERR` to v2 (`LAYR` section) supporting ordered height/splat layers (`Base`, `Sculpt`, `Stamp`, `Erosion`, `SplineCarve`), `Add`/`Max`/`Min`/`Alpha` blend modes, mute/solo/lock, and `< 2 ms`/chunk dirty-tile recomposition. |
| **M34-A0.2** | `C34-02` | `Plugins/Terrain/Runtime/` (`TerrainSplineCarver.*`), `Plugins/Terrain/Editor/` (`TerrainLayerPanel.*`, `TerrainPluginEditor.cpp`) | Upgrade Spline-to-Terrain carving to write non-destructive `SplineCarveLayer` entries keyed by `LinkedSplineUUID` (triggered via `PluginBusServiceId = 10` `"world.spline.modified"`, restoring base terrain cleanly when splines move/delete across save/reload) and expose layer stack UI + layer-aware Undo via `EditorViewportToolServiceId = 8`. |
| **M34-A1.1** | `C34-03` | `Plugins/Terrain/Runtime/` (`TerrainErosion.*`), `Plugins/Terrain/Editor/` (`TerrainPluginEditor.cpp`) | Implement async `enkiTS` Hydraulic (droplet) & Thermal (talus) Erosion simulator outputting non-destructive `ErosionLayer` height deltas + normalized `R8_UNORM` flow/deposition maps feeding `TerrainAutoSplat`. |
| **M34-A1.2** | `C34-01`..`C34-03` | `Tests/` (`Test_TerrainLayersAndErosion.cpp`, `Tests/CMakeLists.txt`) | Add `KiteTerrainLayerAndErosionTests` verifying `KTDC` `TERR` v2 `LAYR` roundtrip, spline move/delete base restoration, deterministic async erosion, and flowmap Auto-Splat updates. |

### Wave 1 — Multi-Spline Road Junctions & Spline Water/Rivers (`M34-B1.1`..`M34-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M34-B1.1** | `C34-04` | `Plugins/Spline/Runtime/` (`SplineJunction.*`, `SplinePluginRuntime.cpp`), `Plugins/Terrain/Runtime/` (`TerrainSplineCarver.*`) | Implement `kite.spline/Junction` T/X/Y multi-spline intersection solver generating stitched deck geometry, continuous crosswalk/lane UVs, smooth banking, `MeshShape` collider, M31 `NavAreaId::Road`, and unified non-destructive `SplineCarveLayer` terrain flattening. |
| **M34-B1.2** | `C34-05` | `Engine/Asset/` (`BuiltinMaterialNodes.cpp`, `BuiltinMaterialLowerings.cpp`), `Engine/MaterialGraphCompiler/`, `Plugins/Spline/Runtime/` (`SplineWaterRibbon.*`) | Implement `kite.spline/WaterRibbon` river/canal mesh generator (flowmap UVs + Terrain depth via `WorldQueryServiceId = 9`) and `WaterRibbonSurface` `MaterialGraph` node/lowering consuming M32 `EngineWind` `b12` ripples (`< 64` DWORDs / `<= 7` sets, D3D12 & Vulkan parity). |
| **M34-B2.1** | `C34-05`, `C34-06` | `Plugins/Spline/Runtime/` (`SplineWaterRibbon.*`), `Plugins/Spline/Editor/` (`SplinePluginEditor.cpp`), `Engine/Renderer/` (`ViewportDebugDrawSettings.hpp`) | Attach Jolt sensor/buoyancy volumes (`SurfaceTagId = Water`, `NavAreaId::Water`) to `WaterRibbon`, add default-off `WaterFlow` channel to `ViewportDebugDrawSettings`, and add `SplineEditor` junction snap/edit and river width/flow tools. |
| **M34-B2.2** | `C34-04`..`C34-06` | `Tests/` (`Test_SplineNetworkAndWater.cpp`, `Tests/CMakeLists.txt`) | Add `KiteSplineNetworkAndWaterTests` verifying T/X/Y junction geometry/nav/carving, D3D12/Vulkan `WaterRibbonSurface` compilation, buoyancy trigger overlap, and `WaterFlow` overlay gating. |

### Wave 2 — Open-World Chunk Streaming, Distant Terrain HLOD & Closure (`M34-C1.1`..`M34-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M34-C1.1** | `C34-07` | `Plugins/Terrain/Runtime/` (`TerrainStreamPager.*`, `TerrainPluginRuntime.cpp`), `Engine/Core/` | Implement async `enkiTS` `KTDC` `TERR` v2 chunk streaming pager over store-only `KTPK` v2 / `DerivedCacheStore` via `SDK::AssetIOServiceId = 11` (`ReadVfsBinaryRange` + `DecompressLZ4`) with `StreamInRadius`/`StreamOutRadius` hysteresis and LRU eviction bounded via M24 `MemoryTelemetryRegistry` (`"WorldStreamingChunks"`). |
| **M34-C1.2** | `C34-08` | `Plugins/Terrain/Runtime/` (`TerrainHLOD.*`, `TerrainMeshBuilder.*`), `Engine/Cooker/` (`TerrainCooker.*`, `AssetLinter.cpp`) | Generate & cook coarse Distant Terrain HLOD proxy meshes (`4×4` superchunks) beyond `StreamInRadius` with skirted edges preventing horizon pop or cracks across streamed/unstreamed borders (`TERR` v2 HLOD in `KTPK` v2 + `AssetLinter` `W001`–`W003`). |
| **M34-C2.1** | `C34-09` | `Plugins/Terrain/Runtime/` (`TerrainPhysics.*`, `TerrainPluginRuntime.cpp`), `Engine/Renderer/` (`ViewportDebugDrawSettings.hpp`), `Engine/Scene/`, `Runtime/` | Synchronize streamed chunk mount/unmount with Jolt `HeightFieldShape`/`MeshShape` colliders, M22 Simulation Scale dormancy rings, and M31 tiled `NavigationWorld` updates; add default-off `StreamingRings` debug channel and validate Strict VFS `KiteRuntime` streaming load. |
| **M34-C2.2** | `C34-01`..`C34-09` | `Tests/` (`Test_WorldStreaming.cpp`), `docs/reviews/M34_CLOSURE_REPORT.md` | Add `KiteWorldStreamingTests` simulating a `4km×4km` camera flythrough, execute full Debug/Release regression (`KiteTerrainLayerAndErosionTests`, `KiteSplineNetworkAndWaterTests`, `KiteWorldStreamingTests`, `check_architecture.py`, `verify_runtime_export.py` across D3D12 & Vulkan), and archive `docs/reviews/M34_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C34-01`..`C34-09`)

| Req ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|
| `C34-01` | `KTDC` `TERR` v2 `LAYR` non-destructive layer stack + dirty-chunk live compositor | `M34-A0.1` | §1.1, §4.1 | `TerrainLayerAndErosionTests` | Verified |
| `C34-02` | Non-destructive `SplineCarveLayer` keyed by `LinkedSplineUUID` + layer stack UI & Undo | `M34-A0.2` | §1.1, §4.1 | `TerrainLayerAndErosionTests` | Verified |
| `C34-03` | Async `enkiTS` Hydraulic/Thermal Erosion + normalized flow/deposition mask for Auto-Splat | `M34-A1.1`, `M34-A1.2` | §1.1, §4.1 | `TerrainLayerAndErosionTests` | Verified |
| `C34-04` | `kite.spline/Junction` T/X/Y multi-spline deck stitcher, `MeshShape`, M31 `Road`, junction carving | `M34-B1.1`, `M34-B2.2` | §1.2, §4.2 | `SplineNetworkAndWaterTests` | Verified |
| `C34-05` | `kite.spline/WaterRibbon` river/canal mesh, Terrain depth, M32 `EngineWind` `b12` ripples, `< 64`-DWORD `WaterRibbonSurface` | `M34-B1.2`, `M34-B2.1` | §1.2, §4.2 | `SplineNetworkAndWaterTests` | Verified |
| `C34-06` | `WaterRibbon` Jolt sensor/buoyancy volume (`SurfaceTagId = Water` / `NavAreaId::Water`) + `WaterFlow` overlay | `M34-B2.1`, `M34-B2.2` | §1.2, §4.2 | `SplineNetworkAndWaterTests` | Verified |
| `C34-07` | Async `enkiTS` `KTDC` `TERR` chunk pager over `KTPK` v2/`DerivedCacheStore` + hysteresis + M24 `"WorldStreamingChunks"` budget | `M34-C1.1`, `M34-C2.2` | §1.3, §4.3 | `WorldStreamingTests` | Verified |
| `C34-08` | Pre-cooked Distant Terrain HLOD proxy meshes (`4×4` superchunks) with seamless border skirts + `AssetLinter` `W001`–`W003` | `M34-C1.2`, `M34-C2.2` | §1.3, §4.3 | `WorldStreamingTests`, `ArchitectureBoundaryChecks` | Verified |
| `C34-09` | Coordinated streaming mount/unmount of Jolt colliders, M22 dormancy rings, M31 NavMesh tiles + `StreamingRings` + Strict VFS Runtime | `M34-C2.1`, `M34-C2.2` | §1.3, §4.3 | `WorldStreamingTests` | Verified |

---

## 4. Watchdog Verification Commands (Debug & Release)

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug -j 8 --target KiteEditor KitePluginSDKPackage KiteTerrainLayerAndErosionTests KiteSplineNetworkAndWaterTests KiteWorldStreamingTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release -j 8 --target KiteEditor KitePluginSDKPackage KiteTerrainLayerAndErosionTests KiteSplineNetworkAndWaterTests KiteWorldStreamingTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug -L cpu -j 8 --output-on-failure -R "TerrainLayerAndErosionTests|SplineNetworkAndWaterTests|WorldStreamingTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug -L gpu -j 1 --output-on-failure -V -R "SplineNetworkAndWaterTests|WorldStreamingTests"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release -L cpu -j 8 --output-on-failure -R "TerrainLayerAndErosionTests|SplineNetworkAndWaterTests|WorldStreamingTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release -L gpu -j 1 --output-on-failure -V -R "SplineNetworkAndWaterTests|WorldStreamingTests"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m34-export-verify --configuration Release
```
