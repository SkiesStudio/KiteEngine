# Milestone 34 — Advanced Open-World Ecosystem: Non-Destructive Terrain Layers, World Streaming, Road/River Networks & GPU Foliage Plan

**Status:** Proposed — scheduled directly atop [Milestone 33](../MILESTONE_33_TERRAIN_AND_SPLINE/PLAN.md) in Era 5; execution starts only when explicitly released.  
**Execution Structure:** **4 Release Waves / 8 Batches (`M34-A0`..`M34-D2`) / 16 Atomic Checkpoints (`M34-A0.1` → `M34-D2.2`)** across Phases `63.0`–`63.3`, covering **12 canonical requirements (`C34-01`..`C34-12`)**.  
**Baseline:** Post-M33 (`Plugins/Terrain`, `Plugins/Spline`, `ProceduralGeometryServiceId = 7`, `PhysicsServiceId = 4` `HeightField`/`Mesh`, `NavigationServiceId = 5` `InvalidateWalkableBounds`, `EditorViewportToolServiceId = 8`, `WorldQueryServiceId = 9`), M32 (`EngineWind` `b12`), M23 (`GPUIndirectCuller`/`space8`), M22 (`SimulationScale`), M24 (`MemoryTelemetryRegistry`, `ViewportDebugDrawSettings`), and M21 (`KTDC`/`KTPK` v2).  
**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).  
**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary, Release Waves & Non-Goals

1. **Wave 0 (`M34-A0`–`A1`, Phase `63.0`) — Non-Destructive Terrain Edit Layers & Multi-Step Erosion:** Upgrade `KTDC` `TERR` to v2 (`LAYR` section) with an ordered non-destructive height/splat layer stack (`Base`, `Sculpt`, `Stamp`, `Erosion`, `SplineCarveLayer`), `Add`/`Max`/`Min`/`Alpha` blending, mute/solo/lock controls, and dirty-chunk live recomposition whenever carved splines are moved, edited, or deleted; implement asynchronous `enkiTS` **Hydraulic & Thermal Erosion** producing height-delta layers and normalized flow/deposition maps feeding Auto-Splat.
2. **Wave 1 (`M34-B1`–`B2`, Phase `63.1`) — Multi-Spline Road Junctions & Spline Water/Rivers:** Implement `kite.spline/Junction` (T/X/Y multi-spline deck stitching, continuous crosswalk/lane UVs, smooth banking, `MeshShape`, M31 `NavAreaId::Road`, non-destructive junction carving) and `kite.spline/WaterRibbon` (flow-aligned river/canal meshes, Terrain-depth shoreline foam/absorption via `WorldQueryServiceId = 9`, M32 `EngineWind` `b12` ripples, `< 64`-DWORD `WaterRibbonSurface` shader across D3D12/Vulkan, Jolt sensor/buoyancy volume, `NavAreaId::Water`, and default-off `WaterFlow` M24 debug overlay).
3. **Wave 2 (`M34-C1`–`C2`, Phase `63.2`) — Open-World Chunk Streaming & Distant Terrain HLOD (`4km–16km+`):** Implement asynchronous `enkiTS` `KTDC` `TERR` chunk paging over `KTPK` v2 / `DerivedCacheStore` with hysteresis rings and strict RAM/VRAM telemetry budgets (`"WorldStreamingChunks"` in M24 `MemoryTelemetryRegistry`), pre-cooked **Distant Terrain HLOD** proxy meshes with seamless border skirts, coordinated mount/unmount of Jolt colliders, M22 Simulation Scale dormancy rings, M31 tiled NavMesh volumes, and default-off `StreamingRings` M24 overlay.
4. **Wave 3 (`M34-D1`–`D2`, Phase `63.3`) — GPU-Instanced Foliage (`Plugins/Foliage`), Wind/Interaction & Cooking:** Extend `SDK::ProceduralGeometryServiceId = 7` (`StructSize`-tiered) with `UpsertInstancedBatch` / `DestroyInstancedBatch` and `SetFoliageInteractionStamps` routed into [`GPUIndirectCuller`](../../../Engine/SceneRendering/include/Kite/GPUIndirectCuller.hpp) (`space8`); create SDK-native `Plugins/Foliage` (`FoliageRuntime` + `FoliageEditor` DLLs, `kite.foliage -> kite.terrain, kite.spline`) with rule-based procedural scatter (splats/slope/flowmaps/road-river exclusion), Paint/Erase/Re-seed brushes with cell-delta Undo, M32 `SceneWind` (`EngineWind` `b12`) + bend-sphere sway (`FoliageWindBend`), billboard/impostor LODs, default-off `FoliageCells` overlay, headless `FoliageCooker` (`KTDC` `FOLI` + `TERR` v2 HLODs in `KTPK` v2), `AssetLinter` `F001`–`F004`, Strict VFS `KiteRuntime` validation, and `docs/reviews/M34_CLOSURE_REPORT.md`.

**Explicit Non-Goals:**
- Arbitrary 3D voxel terrains, overhangs, and caves remain out of scope (Terrain uses 2.5D heightfields with quad hole masks).
- Real-time fluid CFD simulation for oceans/waves outside spline-driven `WaterRibbon` rivers/canals remains out of scope.
- Plugin DLLs (`Spline*`, `Terrain*`, `Foliage*`) remain permanently prohibited from linking Engine, EnTT, Jolt, RHI, Renderer, or ImGui headers directly ([`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json)).

---

## 2. Atomic Checkpoint Schedule

### Wave 0 — Non-Destructive Terrain Edit Layers & Multi-Step Erosion (`M34-A0.1`..`M34-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M34-A0.1** | `C34-01` | `Plugins/Terrain/Runtime/` (`TerrainContainer.*`, `TerrainLayerStack.*`, `TerrainPluginRuntime.cpp`) | Upgrade `KTDC` `TERR` to v2 (`LAYR` section) supporting ordered height/splat layers (`Base`, `Sculpt`, `Stamp`, `Erosion`, `SplineCarve`), `Add`/`Max`/`Min`/`Alpha` blend modes, mute/solo/lock, and `< 2 ms`/chunk dirty-tile recomposition. |
| **M34-A0.2** | `C34-02` | `Plugins/Terrain/Runtime/` (`TerrainSplineCarver.*`), `Plugins/Terrain/Editor/` (`TerrainLayerPanel.*`, `TerrainPluginEditor.cpp`) | Upgrade Spline-to-Terrain carving to write non-destructive `SplineCarveLayer` entries keyed by `LinkedSplineUUID` (restoring base terrain cleanly when splines move/delete across save/reload) and expose layer stack UI + layer-aware Undo via `EditorViewportToolServiceId = 8`. |
| **M34-A1.1** | `C34-03` | `Plugins/Terrain/Runtime/` (`TerrainErosion.*`), `Plugins/Terrain/Editor/` (`TerrainPluginEditor.cpp`) | Implement async `enkiTS` Hydraulic (droplet) & Thermal (talus) Erosion simulator outputting non-destructive `ErosionLayer` height deltas + normalized `R8_UNORM` flow/deposition maps feeding `TerrainAutoSplat`. |
| **M34-A1.2** | `C34-01`..`C34-03` | `Tests/` (`Test_TerrainLayersAndErosion.cpp`, `Tests/CMakeLists.txt`) | Add `KiteTerrainLayerAndErosionTests` verifying `KTDC` `TERR` v2 `LAYR` roundtrip, spline move/delete base restoration, deterministic async erosion, and flowmap Auto-Splat updates. |

### Wave 1 — Multi-Spline Road Junctions & Spline Water/Rivers (`M34-B1.1`..`M34-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M34-B1.1** | `C34-04` | `Plugins/Spline/Runtime/` (`SplineJunction.*`, `SplinePluginRuntime.cpp`), `Plugins/Terrain/Runtime/` (`TerrainSplineCarver.*`) | Implement `kite.spline/Junction` T/X/Y multi-spline intersection solver generating stitched deck geometry, continuous crosswalk/lane UVs, smooth banking, `MeshShape` collider, M31 `NavAreaId::Road`, and unified non-destructive `SplineCarveLayer` terrain flattening. |
| **M34-B1.2** | `C34-05` | `Engine/Asset/` (`BuiltinMaterialNodes.cpp`, `BuiltinMaterialLowerings.cpp`), `Engine/MaterialGraphCompiler/`, `Plugins/Spline/Runtime/` (`SplineWaterRibbon.*`) | Implement `kite.spline/WaterRibbon` river/canal mesh generator (flowmap UVs + Terrain depth via `WorldQueryServiceId = 9`) and `WaterRibbonSurface` `MaterialGraph` node/lowering consuming M32 `EngineWind` `b12` ripples (`< 64` DWORDs / `<= 7` sets, D3D12 & Vulkan parity). |
| **M34-B2.1** | `C34-05`, `C34-06` | `Plugins/Spline/Runtime/` (`SplineWaterRibbon.*`), `Plugins/Spline/Editor/` (`SplinePluginEditor.cpp`), `Engine/Renderer/` (`ViewportDebugDrawSettings.hpp`) | Attach Jolt sensor/buoyancy volumes (`SurfaceTagId = Water`, `NavAreaId::Water`) to `WaterRibbon`, add default-off `WaterFlow` channel to `ViewportDebugDrawSettings`, and add `SplineEditor` junction snap/edit and river width/flow tools. |
| **M34-B2.2** | `C34-04`..`C34-06` | `Tests/` (`Test_SplineNetworkAndWater.cpp`, `Tests/CMakeLists.txt`) | Add `KiteSplineNetworkAndWaterTests` verifying T/X/Y junction geometry/nav/carving, D3D12/Vulkan `WaterRibbonSurface` compilation, buoyancy trigger overlap, and `WaterFlow` overlay gating. |

### Wave 2 — Open-World Chunk Streaming & Distant Terrain HLOD (`M34-C1.1`..`M34-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M34-C1.1** | `C34-07` | `Plugins/Terrain/Runtime/` (`TerrainStreamPager.*`, `TerrainPluginRuntime.cpp`), `Engine/Core/` | Implement async `enkiTS` `KTDC` `TERR` v2 chunk streaming pager over `KTPK` v2 / `DerivedCacheStore` with `StreamInRadius`/`StreamOutRadius` hysteresis and LRU eviction bounded via M24 `MemoryTelemetryRegistry` (`"WorldStreamingChunks"`). |
| **M34-C1.2** | `C34-08` | `Plugins/Terrain/Runtime/` (`TerrainHLOD.*`, `TerrainMeshBuilder.*`), `Engine/Cooker/` (`TerrainCooker.*`) | Generate & render pre-cooked coarse Distant Terrain HLOD proxy meshes (`4×4` superchunks) beyond `StreamInRadius` with skirted edges preventing horizon pop or cracks across streamed/unstreamed borders. |
| **M34-C2.1** | `C34-09` | `Plugins/Terrain/Runtime/` (`TerrainPhysics.*`, `TerrainPluginRuntime.cpp`), `Engine/Renderer/` (`ViewportDebugDrawSettings.hpp`), `Engine/Scene/` | Synchronize streamed chunk mount/unmount with Jolt `HeightFieldShape`/`MeshShape` colliders, M22 Simulation Scale dormancy rings, and M31 tiled `NavigationWorld` updates; add default-off `StreamingRings` debug channel. |
| **M34-C2.2** | `C34-07`..`C34-09` | `Tests/` (`Test_WorldStreaming.cpp`, `Tests/CMakeLists.txt`) | Add `KiteWorldStreamingTests` simulating a `4km×4km` camera flythrough verifying bounded RAM/VRAM residency, zero HLOD seam holes, Jolt/Nav mount parity, and hitch-free async paging. |

### Wave 3 — GPU-Instanced Foliage (`Plugins/Foliage`) & Headless Cooking (`M34-D1.1`..`M34-D2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M34-D1.1** | `C34-10` | `Engine/SceneData/`, `Engine/PluginSDK/`, `Engine/PluginServices/`, `Engine/SceneRendering/` (`SceneExtraction.cpp`, `GPUIndirectCuller.*`), `scripts/architecture_rules.json`, `Plugins/Foliage/` | Extend `SDK::ProceduralGeometryServiceId = 7` (`StructSize`-tiered) with `UpsertInstancedBatch` / `DestroyInstancedBatch` & `SetFoliageInteractionStamps` routed into `GPUIndirectCuller` (`space8`); register `Plugins/Foliage` (`FoliageRuntime` + `FoliageEditor` DLLs, `kite.foliage -> kite.terrain, kite.spline`) in `architecture_rules.json`. |
| **M34-D1.2** | `C34-10`, `C34-11` | `Plugins/Foliage/Runtime/`, `Plugins/Foliage/Editor/`, `Engine/Asset/` (`BuiltinMaterialNodes.cpp`, `BuiltinMaterialLowerings.cpp`), `Engine/Renderer/` (`ViewportDebugDrawSettings.hpp`) | Implement `FoliageRuntime` deterministic scatter cells (`64m×64m`) driven by Terrain splats/slope/flowmaps + Spline road/river exclusion, billboard/impostor LODs, `FoliageWindBend` (`EngineWind` `b12` + `BendSpheres`), `FoliageEditor` Paint/Erase/Re-seed brushes with cell-delta Undo, and default-off `FoliageCells` overlay. |
| **M34-D2.1** | `C34-12` | `Engine/Cooker/` (`FoliageCooker.*`, `TerrainCooker.*`, `ProjectCooker.cpp`, `AssetLinter.cpp`), `Runtime/` | Implement headless `FoliageCooker` (`KTDC` `FOLI` spatial cells) + `TerrainCooker` `TERR` v2 HLOD cooking into `DerivedCacheStore` & `KTPK` v2 (`0` `Cooker -> Scene/Plugins/*` imports), add `AssetLinter` `F001`–`F004`, and validate Strict VFS `KiteRuntime` streaming load. |
| **M34-D2.2** | `C34-01`..`C34-12` | `Tests/` (`Test_FoliagePlugin.cpp`), `docs/reviews/M34_CLOSURE_REPORT.md` | Execute full Debug/Release regression (`KiteTerrainLayerAndErosionTests`, `KiteSplineNetworkAndWaterTests`, `KiteWorldStreamingTests`, `KiteFoliagePluginTests`, `check_architecture.py`, `verify_runtime_export.py` across D3D12 & Vulkan) and archive `docs/reviews/M34_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C34-01`..`C34-12`)

| Req ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|
| `C34-01` | `KTDC` `TERR` v2 `LAYR` non-destructive layer stack + dirty-chunk live compositor | `M34-A0.1` | §1.1, §4.1 | `TerrainLayerAndErosionTests` | Pending |
| `C34-02` | Non-destructive `SplineCarveLayer` keyed by `LinkedSplineUUID` + layer stack UI & Undo | `M34-A0.2` | §1.1, §4.1 | `TerrainLayerAndErosionTests` | Pending |
| `C34-03` | Async `enkiTS` Hydraulic/Thermal Erosion + normalized flow/deposition mask for Auto-Splat | `M34-A1.1`, `M34-A1.2` | §1.1, §4.1 | `TerrainLayerAndErosionTests` | Pending |
| `C34-04` | `kite.spline/Junction` T/X/Y multi-spline deck stitcher, `MeshShape`, M31 `Road`, junction carving | `M34-B1.1`, `M34-B2.2` | §1.2, §4.2 | `SplineNetworkAndWaterTests` | Pending |
| `C34-05` | `kite.spline/WaterRibbon` river/canal mesh, Terrain depth, M32 `EngineWind` `b12` ripples, `< 64`-DWORD `WaterRibbonSurface` | `M34-B1.2`, `M34-B2.1` | §1.2, §4.2 | `SplineNetworkAndWaterTests` | Pending |
| `C34-06` | `WaterRibbon` Jolt sensor/buoyancy volume (`SurfaceTagId = Water` / `NavAreaId::Water`) + `WaterFlow` overlay | `M34-B2.1`, `M34-B2.2` | §1.2, §4.2 | `SplineNetworkAndWaterTests` | Pending |
| `C34-07` | Async `enkiTS` `KTDC` `TERR` chunk pager over `KTPK` v2/`DerivedCacheStore` + hysteresis + M24 `"WorldStreamingChunks"` budget | `M34-C1.1`, `M34-C2.2` | §1.3, §4.3 | `WorldStreamingTests` | Pending |
| `C34-08` | Pre-cooked Distant Terrain HLOD proxy meshes (`4×4` superchunks) with seamless border skirts | `M34-C1.2`, `M34-C2.2` | §1.3, §4.3 | `WorldStreamingTests` | Pending |
| `C34-09` | Coordinated streaming mount/unmount of Jolt colliders, M22 dormancy rings, M31 NavMesh tiles + `StreamingRings` overlay | `M34-C2.1`, `M34-C2.2` | §1.3, §4.3 | `WorldStreamingTests` | Pending |
| `C34-10` | `SDK::ProceduralGeometryServiceId = 7` `UpsertInstancedBatch` + `SetFoliageInteractionStamps` -> `GPUIndirectCuller` (`space8`) & `Plugins/Foliage` | `M34-D1.1`, `M34-D1.2` | §1.4, §1.5, §4.4 | `FoliagePluginTests`, `ArchitectureBoundaryChecks` | Pending |
| `C34-11` | `FoliageRuntime` scatter rules (splats/slope/flowmap/road-river exclusion), `FoliageWindBend` (`EngineWind` `b12`), billboard/impostor LODs, Paint/Erase brushes + `FoliageCells` | `M34-D1.2`, `M34-D2.2` | §1.5, §4.4 | `FoliagePluginTests` | Pending |
| `C34-12` | Headless `FoliageCooker` (`KTDC` `FOLI`) + `TERR` v2 HLODs in `KTPK` v2, `AssetLinter` `F001`–`F004`, Strict VFS Runtime | `M34-D2.1`, `M34-D2.2` | §1.5, §4.4 | `FoliagePluginTests`, `ArchitectureBoundaryChecks` | Pending |

---

## 4. Watchdog Verification Commands (Debug & Release)

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug --target KiteEditor KitePluginSDKPackage KiteTerrainLayerAndErosionTests KiteSplineNetworkAndWaterTests KiteWorldStreamingTests KiteFoliagePluginTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release --target KiteEditor KitePluginSDKPackage KiteTerrainLayerAndErosionTests KiteSplineNetworkAndWaterTests KiteWorldStreamingTests KiteFoliagePluginTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug --output-on-failure -R "TerrainLayerAndErosionTests|SplineNetworkAndWaterTests|WorldStreamingTests|FoliagePluginTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release --output-on-failure -R "TerrainLayerAndErosionTests|SplineNetworkAndWaterTests|WorldStreamingTests|FoliagePluginTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m34-export-verify --configuration Release
```
