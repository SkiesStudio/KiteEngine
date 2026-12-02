# Milestone 30 — Navigation System & `Plugins/AI` Foundation Plan

**Status:** Proposed — scheduled **post-M28 and post-M26 Performance Rollout** alongside `Plugins/AI`; execution starts only when explicitly released.  
**Execution Structure:** **3 Release Waves / 6 Batches (`M30-A0`..`M30-C2`) / 12 Atomic Checkpoints (`M30-A0.1` → `M30-C2.2`)** across Phases `59.0`–`59.3`, covering **10 canonical requirements (`C30-01`..`C30-10`)** mapped from historical `M25-05`..`M25-08`.  
**Baseline:** Post-M21/M22/M25/M26/M27/M28 codebase (`KTDC` v3, `KTPK` v2, `DerivedCacheStore`, M22 `Dormancy`/`SceneScheduler`, M25 `Profiler`/`MemoryTelemetryRegistry`/`ViewportDebugDrawSettings`, M27 `SurfaceTagId`/`CharacterControllerComponent`, `Plugins/Terrain` DLL).  
**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).  
**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`WORKING_PROTOCOL.md`](../../agents/WORKING_PROTOCOL.md).

---

## 1. Executive Summary & Release Waves

1. **Wave 0 (`M30-A0`–`A1`, Phase `59.0`) — Level-1 `Engine/Navigation`, `recastnavigation` & Async Tiled Baker (`M25-05`, `M25-06`):** Vendor & pin `ThirdParty/recastnavigation` (`Recast`, `Detour`, `DetourTileCache`, `DetourCrowd`), create Level-1 `Kite::Navigation` (linking only `Kite::Core` + Recast/Detour) enforced in `scripts/architecture_rules.json`, implement `NavAgentProfile`, `NavAreaId`, `NavGeometryInput` + deterministic hash, `NavMeshTileCache` (LZ4 via `Core`), `NavigationWorld` queries, and deterministic parallel `NavMeshBaker` on `JobSystem` with `OperationOwner` cancel.
2. **Wave 1 (`M30-B1`–`B2`, Phase `59.1`) — Headless Geometry Extraction, `.kitenav` Cooking & `AssetLinter` (`M25-06`):** Build shared Level-0 `SceneDataDocument` walkable extractor + `SceneNavigationBridge` extractor, `KTDC` `NAVM` `.kitenav` (`AssetKind::NavMesh`), `NavigationCooker` (`DerivedCacheStore` + `KTPK` v2 strict VFS, zero `Cooker -> Scene/Terrain` violations), and `AssetLinter` rules `N001`–`N004`.
3. **Wave 2 (`M30-C1`–`C2`, Phases `59.2`–`59.3`) — ECS Nav, Closed-Loop `CharacterController` Steering, M22/Terrain SDK & Editor (`M25-07`, `M25-08`):** Implement all 5 ECS Nav components + codecs/prefabs/undo, `DetourTileCache` dynamic obstacles, `DetourCrowd` steering (`DesiredSpeedOverride`, `YieldToPawnInput`) + `SyncAgentsFromPhysics` closed-loop feedback, M22 `Dormancy`/`SceneScheduler` integration, `ScriptableEntity` helpers (`ABI v5`), `SDK::NavigationServiceId = 5` (including `RegisterWalkableGeometryProvider` for `Plugins/Terrain` DLL & `Plugins/AI`), `NavMeshBakerPanel` + M25 debug overlay integration, and full Debug/Release closure.

---

## 2. Atomic Checkpoint Schedule

### Wave 0 — Level-1 `Engine/Navigation` & Async Baker (`M30-A0.1`..`M30-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M30-A0.1** | `C30-01` | `ThirdParty/recastnavigation`, `Engine/Navigation`, `CMakeLists.txt`, `scripts/architecture_rules.json` | Vendor & pin `recastnavigation` (`UPSTREAM_PIN.txt`); add Level-1 `Kite::Navigation` linking only `Kite::Core` + Recast/Detour; enforce `architecture_rules.json` bans (`check_architecture.py` passes). |
| **M30-A0.2** | `C30-02` | `Engine/Navigation` (`NavTypes.hpp`, `NavMeshTileCache.*`, `NavigationWorld.*`) | Implement `NavAgentProfile`, `NavAreaId` (`0..63`), `NavQueryFilter`, `NavGeometryInput` + deterministic `ComputeNavGeometryHash`, `NavMeshTileCache` (LZ4 via `Core`), and `NavigationWorld` spatial/path queries + `ExtractDebugMesh`. |
| **M30-A1.1** | `C30-03` | `Engine/Navigation` (`NavMeshBaker.*`) | Implement deterministic parallel Recast/TileCache tile baker across `Kite::JobSystem` workers with `OperationOwner` cancellation and atomic tile progress counters. |
| **M30-A1.2** | `C30-01`..`C30-03` | `Tests/CMakeLists.txt`, `Tests/src/Test_NavigationCore.cpp` | Headless `KiteNavigationCoreTests` validating multi-agent baking, worker-count determinism, `OperationOwner` cancel safety, and `FindPath`/`RaycastNavMesh`. |

### Wave 1 — Walkable Extraction, `.kitenav` Cooking & Linting (`M30-B1.1`..`M30-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M30-B1.1** | `C30-04` | `Engine/Navigation`, `Engine/Cooker`, `Engine/Scene` (`SceneNavigationBridge.*`) | Implement shared `SceneDataDocument` walkable extractor (`MeshInstance3D` pruning `EditorOnly`, static Physics `SurfaceTagId -> NavAreaId`, `NavModifierVolume`, `NavLink`) + `SceneNavigationBridge` matching `InputGeometryHash` byte-for-byte. |
| **M30-B1.2** | `C30-05` | `Engine/Asset` (`AssetDSL.hpp`, `AssetTypes.hpp`), `Engine/Cooker` (`NavigationCooker.*`), `Runtime/` | Add `AssetKind::NavMesh` (`KTDC` `NAVM` `.kitenav`), `NavigationCooker` (`DerivedCacheStore` + `KTPK` v2, zero `Cooker -> Scene/Terrain`), and strict VFS `.kitenav` runtime loader with zero runtime Recast baking. |
| **M30-B2.1** | `C30-05` | `Engine/Cooker` (`AssetLinter.cpp`), `Tests/` | Add `AssetLinter` rules `N001`–`N004` (missing Shipping `.kitenav`, stale geometry hash, unprojected `NavLink`, invalid `AgentTypeId`) verified in `KiteCookerLintTests`. |
| **M30-B2.2** | `C30-04`, `C30-05` | `Tests/src/Test_NavigationCore.cpp` | Verify `KTDC` `NAVM` cook + `DerivedCacheStore` + `KTPK` v2 strict VFS restore + `verify_runtime_export.py` compatibility. |

### Wave 2 — ECS Crowd, Closed-Loop Physics, SDK, Editor & Closure (`M30-C1.1`..`M30-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M30-C1.1** | `C30-06` | `Engine/Scene` (`NavigationComponents.hpp`, `SceneComponentCodecs.cpp`, `PrefabComposer.cpp`, `SceneTransactionHistory.cpp`) | Implement `NavMeshVolumeComponent`, `NavModifierVolumeComponent`, `NavAgentComponent`, `NavObstacleComponent`, `NavLinkComponent` with Level-0/3 codecs, Prefab Variants, and Undo/Redo (`SceneCodecUnitTests`, `PrefabVariantUnitTests`, `SceneUndoUnitTests`). |
| **M30-C1.2** | `C30-07`, `C30-09` | `Engine/Scene` (`AnimationComponents.hpp`, `SceneNavigationBridge.cpp`, `SceneCharacterBridge.cpp`, `Scene.cpp`) | Add `CharacterControllerComponent::DesiredSpeedOverride` + `YieldToPawnInput`; run `SyncDynamicObstacles` (`DetourTileCache`) and `UpdateCrowdAndAgents` before `CharacterController` (`FixedControls`); run `SyncAgentsFromPhysics` after `PostStepSync`; integrate M22 `Dormancy` / `SceneScheduler` + `SceneEventBus`. |
| **M30-C2.1** | `C30-08` | `ScriptableEntity.*`, `PluginSDK.hpp`, `PluginServices.cpp`, `Plugins/Terrain` | Add non-virtual `ScriptableEntity` Nav helpers (`ABI v5`), `SDK::NavigationServiceId = 5` (`SDK::Version == 1`) with `RegisterWalkableGeometryProvider`, and wire `Plugins/Terrain` DLL heightfield + `SurfaceTagId` provider (`PluginServicesTests`, `TerrainPluginTests`). |
| **M30-C2.2** | `C30-10`, `C30-01`..`C30-10` | `Engine/UI` (`NavMeshBakerPanel.*`, `EntityInspector.cpp`), `Editor/`, `Tests/`, `docs/reviews/` | Build `NavMeshBakerPanel` + M25 `ViewportDebugDrawSettings` NavMesh overlay channels (`RenderWorld::DebugLines`), integrate M25 `Profiler`/`MemoryTelemetryRegistry` (`NavigationTiles`), run full Debug/Release regression + `check_architecture.py` + `verify_runtime_export.py`, and archive `docs/reviews/M30_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C30-01`..`C30-10`)

| Req ID | Legacy ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|---|
| `C30-01` | `M25-05` | Vendored `recastnavigation` + Level-1 `Engine/Navigation` + `architecture_rules.json` bans | `M30-A0.1` | §1.1, §2, §4.1 | `ArchitectureBoundaryChecks` | Pending |
| `C30-02` | `M25-05` | Multi-agent `NavAgentProfile`, `NavAreaId` (`0..63`), `NavQueryFilter`, `NavMeshTileCache` (LZ4), `NavigationWorld` queries | `M30-A0.2` | §4.1 | `NavigationCoreUnitTests` | Pending |
| `C30-03` | `M25-06` | Deterministic multi-threaded Recast/TileCache async baker (`JobSystem` + `OperationOwner` cancel/progress) | `M30-A1.1`, `M30-A1.2` | §4.1 | `NavigationCoreUnitTests` | Pending |
| `C30-04` | `M25-06` | Shared `SceneDataDocument` walkable extractor + `SceneNavigationBridge` (`Mesh`, Physics `SurfaceTagId`, `NavModifier`, `Terrain` SDK provider) | `M30-B1.1`, `M30-C2.1` | §1.2, §4.2 | `NavigationCoreUnitTests`, `TerrainPluginTests` | Pending |
| `C30-05` | `M25-06` | `KTDC` `NAVM` `.kitenav`, `NavigationCooker` (`DerivedCacheStore` + `KTPK` v2 strict VFS, zero `Cooker -> Scene/Terrain`), `AssetLinter` `N001`–`N004` | `M30-B1.2`, `M30-B2.1`, `M30-B2.2` | §4.2 | `NavigationCoreUnitTests`, `KiteCookerLintTests` | Pending |
| `C30-06` | `M25-07` | ECS Nav components (`NavMeshVolume`, `NavModifierVolume`, `NavAgent`, `NavObstacle`, `NavLink`) + Level-0/3 codecs/Prefabs/Undo | `M30-C1.1` | §4.3 | `SceneCodecUnitTests`, `PrefabVariantUnitTests`, `SceneUndoUnitTests` | Pending |
| `C30-07` | `M25-07` | `DetourTileCache` dynamic obstacle carving, `DetourCrowd` steering (`DesiredSpeedOverride`), `SyncAgentsFromPhysics` closed-loop, `SceneEventBus` | `M30-C1.2` | §1.4, §4.3 | `NavigationCoreUnitTests`, `SharedRuntimePhasesUnitTests` | Pending |
| `C30-08` | `M25-07` | Non-virtual `ScriptableEntity` Nav helpers (`ABI v5`) & `SDK::NavigationServiceId = 5` (`SDK::Version == 1`) + `RegisterWalkableGeometryProvider` | `M30-C2.1` | §1.3, §4.3 | `NavigationCoreUnitTests`, `PluginServicesTests` | Pending |
| `C30-09` | `M25-07` | M22 `Dormancy` crowd detach/reattach & `SceneScheduler` replan throttling | `M30-C1.2` | §4.3 | `NavigationCoreUnitTests`, `M22ScaleScorecardTests` | Pending |
| `C30-10` | `M25-08` | Editor `NavMeshBakerPanel` (async bake/cancel/stale alert) + M25 `ViewportDebugDrawSettings` NavMesh overlay | `M30-C2.2` | §4.4 | `ArchitectureBoundaryChecks` | Pending |

---

## 4. Watchdog Verification Commands (Debug & Release)

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug --target KiteNavigationCoreTests KiteSceneCodecUnitTests KitePrefabVariantUnitTests KiteSceneUndoUnitTests KiteSharedRuntimePhasesUnitTests KiteM22ScaleScorecardTests KitePluginServicesTests KiteCookerLintTests KiteTerrainPluginTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release --target KiteNavigationCoreTests KiteSceneCodecUnitTests KitePrefabVariantUnitTests KiteSceneUndoUnitTests KiteSharedRuntimePhasesUnitTests KiteM22ScaleScorecardTests KitePluginServicesTests KiteCookerLintTests KiteTerrainPluginTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug --output-on-failure -R "NavigationCoreUnitTests|ArchitectureBoundaryChecks|SceneCodecUnitTests|PrefabVariantUnitTests|SceneUndoUnitTests|SharedRuntimePhasesUnitTests|M22ScaleScorecardTests|PluginServicesTests|KiteCookerLintTests|TerrainPluginTests"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release --output-on-failure -R "NavigationCoreUnitTests|ArchitectureBoundaryChecks|SceneCodecUnitTests|PrefabVariantUnitTests|SceneUndoUnitTests|SharedRuntimePhasesUnitTests|M22ScaleScorecardTests|PluginServicesTests|KiteCookerLintTests|TerrainPluginTests"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py
```
