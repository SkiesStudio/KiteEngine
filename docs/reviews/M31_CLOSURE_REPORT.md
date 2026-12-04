# Milestone 31 Closure Report

**Milestone:** M31 — Navigation System & `Plugins/AI` Foundation (`Phase 60.0`–`60.3`)  
**Branch:** `feat/m31-navigation`  
**Status:** Verified & Complete across all automated CPU, reflection, plugin batch, architecture, and Release export gates (`C31-01`..`C31-10`); interactive Editor GUI visual inspection labeled `NOT RUN`.

---

## 1. Checkpoint Commit Log (16 Implementation Checkpoints + Planning)

| Checkpoint | Commit | Summary |
|---|---|---|
| **Planning** | `039b7eff`, `1cf4a1fd` | Aligned M31 architecture/plan with post-M21/M22/M24/M25/M27 codebase and finalized 16-commit breakdown. |
| **M31-A0.1a** | `27e2754c` | Vendored `recastnavigation` `v1.6.0` as static `KiteRecastNavigation` (`-DDT_POLYREF64=1`). |
| **M31-A0.1b** | `dcac4201` | Exported `KITE_API` on `SectionedBinaryWriter`, added `Kite::Compression` (LZ4), Level-1 `Kite::Navigation` (`Engine/Navigation`) + `scripts/architecture_rules.json` vendor bans. |
| **M31-A0.2** | `fd8e33d7` | Implemented `NavTypes`, canonical `NavGeometryBuilder` (1 mm quantization, split SHA-256 hashes), LZ4 `NavMeshTileCache`, `NavigationWorld`, and M24 `MemoryTelemetryRegistry` `NavigationTiles`. |
| **M31-A1.1** | `228ea063` | Implemented deterministic parallel `NavMeshBaker` on `Kite::JobSystem` with `OperationOwner` cancellation and `KTDC` `NAVM` `NavMeshSerializer`. |
| **M31-A1.2** | `45e27a3a` | Added headless `KiteNavigationCoreTests` (`NavigationCoreUnitTests`) verifying `DT_POLYREF64`, Core LZ4/`KTDC`, 1-vs-N determinism, cancel safety, obstacles, and crowd queries. |
| **M31-C1.1** | `dc8f11e4` | Added 5 ECS Nav components (`NavMeshVolumeComponent` Tier-2 `HookedReflected` + immutable `BakedNavBytes` Edit↔Play snapshot; 4 Tier-1 `PureReflected`) + `ReflectionAndSerializationTests`. |
| **M31-B1.1** | `b4fdecfb` | Added thin `NavigationGeometryAdapter` (`Engine/Cooker`) and live `SceneNavigationBridge` (`Engine/Scene`) with `TestDualWalkableAdaptersLiveVsCookerParity`. |
| **M31-B1.2** | `724dd1c3` | Added `AssetKind::NavMesh` (`.kitenav`), `CookTargetKind::NavMesh` in `CookGraph`, headless `NavigationCooker` (`DerivedCacheStore` + `KTPK` v2), and Strict VFS `Scene::OnRuntimeStart` loading. |
| **M31-B2.1** | `84ce95a5` | Added split-hash `AssetLinter` rules `N001`–`N004` + unit tests (`TestAssetLinterNavRulesN001ToN004`). |
| **M31-B2.2** | `08cddb18` | Verified `DerivedCacheStore` KTDC product-key parity, virtual path casing preservation, and end-to-end `KTPK` v2 Strict VFS cook+load (`TestWave1EndToEndCookAndStrictVfsRuntime`). |
| **M31-C1.2a** | `17073de0` | Added `CharacterControllerComponent::{DesiredSpeedOverride, BypassLocomotionRamp}`, active `PawnControlInput` arbitration (`YieldToPawnInput`), `RootMotion`, `SyncDynamicObstacles`, `UpdateCrowdAndAgents`, and `SyncAgentsFromPhysics`. |
| **M31-C1.2b** | `e86d5a18` | Synchronized M22 `Dormancy` across `SceneNavigationBridge` & `SceneCharacterBridge`, added `IntervalTicks` repath throttling, and emitted `SceneEventBus` navigation events (`Navigation.OffMeshLinkEntered`, `Navigation.PathComplete`, `Navigation.PathFailed`). |
| **M31-C2.1a** | `f332a230` | Added 6 non-virtual `KITE_API` `ScriptableEntity` Nav helpers (`KITE_SCRIPT_ABI_VERSION == 5`), updated `KITE_SCRIPTS_SDK_INCLUDE_DIRS`, added `SDK::NavigationServiceId = 5` (Batch C-ABI + `RegisterWalkableGeometryProvider`) and owner teardown barrier in `PluginServices`. |
| **M31-C2.1b** | `a6aa9197` | Wired `Plugins/Terrain` (`NativeTerrain::SurfaceTag`, per-scene tracker, FNV-1a tag ID) to `SDK::NavigationServiceId = 5`; added `Test_NavigationServiceBatchAndProviderTeardown` & `TestScriptableEntityNavHelpers`; verified 6 dynamic plugin DLLs compile against Release `KitePluginSDK.cmake`. |
| **M31-C2.2a** | `369f6d0a` | Added `ViewportDebugDrawSettings::ShowNavMesh` + 5 default-`false` channels, `SceneExtraction` `DebugLines`, `Engine/UI` `NavMeshBakerPanel`, Editor wiring, and `PlayModeController` bake cancellation barrier. |
| **M31-C2.2b** | Current commit | Executed all 6 `PLAN.md §4` Debug/Release/Architecture/CTest/Export gates cleanly, updated `PLAN.md`/`ARCHITECTURE.md`/`ROADMAP.md`, and archived this closure report. |

---

## 2. Canonical Requirements Traceability (`C31-01`..`C31-10`)

| Req ID | Summary | Verification Evidence | Status |
|---|---|---|---|
| `C31-01` | Core LZ4/`SectionedBinaryWriter` exports, vendored `KiteRecastNavigation` (`v1.6.0`, `DT_POLYREF64`), Level-1 `Engine/Navigation`, vendor bans | `check_architecture.py` (`842 files`, `35 CMake files`, PASS), `NavigationCoreUnitTests` | Verified |
| `C31-02` | `NavAgentProfile`, `NavAreaId`, `NavQueryFilter`, `SurfaceAreaRule`, `NavGeometryBuilder` (1 mm quantize, split hashes), LZ4 `NavMeshTileCache`, `NavigationWorld`, `MemoryTelemetryRegistry` `NavigationTiles` | `NavigationCoreUnitTests` | Verified |
| `C31-03` | Deterministic multi-threaded Recast/TileCache async baker (`JobSystem` + `OperationOwner` cancel/progress) & `KTDC` `NAVM` | `NavigationCoreUnitTests` | Verified |
| `C31-04` | Dual thin walkable adapters (`NavigationGeometryAdapter` + `SceneNavigationBridge`) + `Plugins/Terrain` SDK provider feeding `NavGeometryBuilder` | `NavigationCoreUnitTests`, `PluginBatchPerformanceTests`, 6-DLL Release plugin build | Verified |
| `C31-05` | `AssetKind::NavMesh` (`.kitenav`), `CookGraph` reachability, `NavigationCooker` (`DerivedCacheStore` + `KTPK` v2), Strict VFS runtime load, `AssetLinter` `N001`–`N004` | `NavigationCoreUnitTests`, `verify_runtime_export.py` | Verified |
| `C31-06` | 5 ECS Nav components (`NavMeshVolume` Tier-2 + `BakedNavBytes`, 4 Tier-1 components) via M25 `TypeDescriptor` codecs | `NavigationCoreUnitTests`, `ReflectionAndSerializationTests` | Verified |
| `C31-07` | Budgeted `DetourTileCache` obstacles, `DetourCrowd` steering (`DesiredSpeedOverride`, `BypassLocomotionRamp`, `YieldToPawnInput`, `RootMotion`), `SyncAgentsFromPhysics`, `SceneEventBus` | `NavigationCoreUnitTests` | Verified |
| `C31-08` | Non-virtual `ScriptableEntity` Nav helpers (`KITE_SCRIPT_ABI_VERSION == 5`) & `SDK::NavigationServiceId = 5` (`BatchSetAgentDestinations`/`BatchStopAgents`/`BatchGetAgentStates`, `RegisterWalkableGeometryProvider` + owner teardown) | `NavigationCoreUnitTests`, `PluginBatchPerformanceTests` (`256` agents $\times$ `20` iterations = `0` heap allocs) | Verified |
| `C31-09` | M22 `Dormancy` sync across `SceneNavigationBridge` & `SceneCharacterBridge` + `IntervalTicks` repath throttling | `NavigationCoreUnitTests` | Verified |
| `C31-10` | Editor `NavMeshBakerPanel`, M24 `Profiler` `"Navigation"` scopes / `MemoryTelemetryRegistry` `NavigationTiles`, `ShowNavMesh` overlay (default off), Edit↔Play cancel barrier | `ArchitectureBoundaryChecks`, Debug & Release `KiteEditor` builds; interactive GUI rendering `NOT RUN` (headless CLI) | Verified (code/build) / GUI `NOT RUN` |

---

## 3. Observed Verification Results (`PLAN.md §4`)

All commands below were executed on `2026-12-04` wrapped with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`:

1. **Architecture Check (`check_architecture.py --root .`):**
   - Result: `Files scanned: 842; CMake files: 35` -> **`KITE_ARCH_CHECK PASS`** (`3.75s`).
2. **Debug & Release Builds (`KiteEditor KitePluginSDKPackage KiteNavigationCoreTests KiteReflectionAndSerializationTests KitePluginBatchTests`):**
   - Both Debug and Release builds succeeded with `exit=0`.
3. **Debug CTest Suite (`ctest --test-dir build -C Debug --output-on-failure -R "NavigationCoreUnitTests|ReflectionAndSerializationTests|PluginBatchPerformanceTests|ArchitectureBoundaryChecks"`):**
   - `ArchitectureBoundaryChecks`: Passed (`3.73 sec`)
   - `ReflectionAndSerializationTests`: Passed (`2.05 sec`)
   - `PluginBatchPerformanceTests`: Passed (`11.67 sec`, including `[ZERO_ALLOC] NavigationService Batch (N=256 x 20): set=5120, get=5120, stop=5120, allocs=0` and provider unload teardown verification)
   - `NavigationCoreUnitTests`: Passed (`0.77 sec`)
   - Summary: **100% tests passed, 0 tests failed out of 4 (`18.23 sec`)**.
4. **Release CTest Suite (`ctest --test-dir build -C Release --output-on-failure -R "NavigationCoreUnitTests|ReflectionAndSerializationTests|PluginBatchPerformanceTests|ArchitectureBoundaryChecks"`):**
   - `ArchitectureBoundaryChecks`: Passed (`3.53 sec`)
   - `ReflectionAndSerializationTests`: Passed (`0.18 sec`)
   - `PluginBatchPerformanceTests`: Passed (`0.37 sec`)
   - `NavigationCoreUnitTests`: Passed (`0.26 sec`)
   - Summary: **100% tests passed, 0 tests failed out of 4 (`4.35 sec`)**.
5. **Release Plugin DLL Compile Verification (`build/m31-plugin-dll-verify`, `KitePluginSDK.cmake`):**
   - Compiled and linked `SplineRuntime.dll`, `SplineEditor.dll`, `TerrainRuntime.dll`, `TerrainEditor.dll`, `VehicleRuntime.dll`, `VehicleEditor.dll` cleanly in `5.34s` with `exit=0`.
6. **Release Runtime Export Verification (`python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m31-export-verify --configuration Release`):**
   - Verified all 5 export profiles (`empty`, `vehicle`, `spline`, `terrain`, `project`), including preflight, static-runtime DLL import audit, detached DX12 & Vulkan startup, and missing-package rejection: **`Selected static Runtime exports and detached native startup: PASS`** (`1484.06s`, `exit=0`).

---

## 4. Explicitly `NOT RUN` Items

- **Interactive Editor GUI Visual Verification:** Manual/interactive GUI session clicking `NavMeshBakerPanel` controls (`Bake NavMesh`, progress bar, stale diagnostics) and visual viewport frame inspection of `ShowNavMesh` wireframe overlays (`NavMeshPolys`, `NavMeshTileBorders`, `NavMeshObstacles`, `NavOffMeshLinks`, `NavAgentPaths`) in `KiteEditor.exe` — **`NOT RUN`** in this headless CLI environment.
