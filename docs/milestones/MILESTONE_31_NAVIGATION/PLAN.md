# Milestone 31 — Navigation System & `Plugins/AI` Foundation Plan

**Status:** Proposed — scheduled **post-M28 and post-M30 Performance Rollout** alongside `Plugins/AI`; execution starts only when explicitly released.  
**Execution Structure:** **3 Release Waves / 6 Batches (`M31-A0`..`M31-C2`) / 12 Atomic Checkpoints (`M31-A0.1` → `M31-C2.2`)** across Phases `60.0`–`60.3`, covering **10 canonical requirements (`C31-01`..`C31-10`)** mapped from historical `M25-05`..`M25-08`.  
**Baseline:** Post-M21/M22/M25/M26/M27/M28/M30 codebase (`KTDC` v3, `KTPK` v2, `DerivedCacheStore`, M22 `Dormancy`/`SceneScheduler`, M25 `Kite::Engine` + `Profiler`/`MemoryTelemetryRegistry`/`ViewportDebugDrawSettings`, M26 `PropertyReflection` + Batch `PluginServices` C-ABI, M27 `SurfaceTagId`/`CharacterControllerComponent`, `Plugins/Terrain` DLL).  
**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).  
**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`WORKING_PROTOCOL.md`](../../agents/WORKING_PROTOCOL.md).

---

## 1. Executive Summary & Release Waves

1. **Wave 0 (`M31-A0`–`A1`, Phase `60.0`) — Level-1 `Engine/Navigation`, `recastnavigation` & Async Tiled Baker (`M25-05`, `M25-06`):** Vendor & pin `ThirdParty/recastnavigation` (`Recast`, `Detour`, `DetourTileCache`, `DetourCrowd`), create Level-1 `Kite::Navigation` (`OBJECT` module bundled into `Kite::Engine`, linking only `Kite::Core` + Recast/Detour) enforced in `scripts/architecture_rules.json`, implement `NavAgentProfile`, `NavAreaId`, `NavGeometryInput` + deterministic hash, `NavMeshTileCache` (LZ4 via `Core`), `NavigationWorld` queries, and deterministic parallel `NavMeshBaker` on `JobSystem` with `OperationOwner` cancel.
2. **Wave 1 (`M31-B1`–`B2`, Phase `60.1`) — Headless Geometry Extraction, `.kitenav` Cooking & `AssetLinter` (`M25-06`):** Build shared Level-0 `SceneDataDocument` walkable extractor + `SceneNavigationBridge` extractor, `KTDC` `NAVM` `.kitenav` (`AssetKind::NavMesh`), `NavigationCooker` (`DerivedCacheStore` + `KTPK` v2 strict VFS, zero `Cooker -> Scene/Terrain` violations), and `AssetLinter` rules `N001`–`N004`.
3. **Wave 2 (`M31-C1`–`C2`, Phases `60.2`–`60.3`) — ECS Nav, Closed-Loop `CharacterController` Steering, M22/Terrain SDK & Editor (`M25-07`, `M25-08`):** Implement all 5 ECS Nav components using M26 `TypeDescriptor` + `ReflectedComponentCodec` (automatic YAML/PropertyTree/Prefabs/Undo/Inspector), `DetourTileCache` dynamic obstacles, `DetourCrowd` steering (`DesiredSpeedOverride`, `YieldToPawnInput`) + `SyncAgentsFromPhysics` closed-loop feedback, M22 `Dormancy`/`SceneScheduler` integration, `ScriptableEntity` helpers (`ABI v5`), `SDK::NavigationServiceId = 5` (including `RegisterWalkableGeometryProvider` for `Plugins/Terrain` DLL & M26 Batch C-ABI for `Plugins/AI`), `NavMeshBakerPanel` + M25 debug overlay integration, and full Debug/Release closure.

---

## 2. Atomic Checkpoint Schedule

### Wave 0 — Level-1 `Engine/Navigation` & Async Baker (`M31-A0.1`..`M31-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M31-A0.1** | `C31-01` | `ThirdParty/recastnavigation`, `Engine/Navigation`, `Engine/EngineBundle`, `scripts/architecture_rules.json` | Vendor & pin `recastnavigation` (`UPSTREAM_PIN.txt`); add Level-1 `Kite::Navigation` (`OBJECT` bundled in `Kite::Engine`) linking only `Kite::Core` + Recast/Detour; enforce `architecture_rules.json` bans (`check_architecture.py` passes). |
| **M31-A0.2** | `C31-02` | `Engine/Navigation` (`NavTypes.hpp`, `NavMeshTileCache.*`, `NavigationWorld.*`) | Implement `NavAgentProfile`, `NavAreaId` (`0..63`), `NavQueryFilter`, `NavGeometryInput` + deterministic `ComputeNavGeometryHash`, `NavMeshTileCache` (LZ4 via `Core`), and `NavigationWorld` spatial/path queries + `ExtractDebugMesh`. |
| **M31-A1.1** | `C31-03` | `Engine/Navigation` (`NavMeshBaker.*`) | Implement deterministic parallel Recast/TileCache tile baker across `Kite::JobSystem` workers with `OperationOwner` cancellation and atomic tile progress counters. |
| **M31-A1.2** | `C31-01`..`C31-03` | `Tests/CMakeLists.txt`, `Tests/src/Test_NavigationCore.cpp` | Headless `KiteNavigationCoreTests` (linking solely `Kite::Engine`) validating multi-agent baking, worker-count determinism, `OperationOwner` cancel safety, and `FindPath`/`RaycastNavMesh`. |

### Wave 1 — Walkable Extraction, `.kitenav` Cooking & Linting (`M31-B1.1`..`M31-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M31-B1.1** | `C31-04` | `Engine/Navigation`, `Engine/Cooker`, `Engine/Scene` (`SceneNavigationBridge.*`) | Implement shared `SceneDataDocument` walkable extractor (`MeshInstance3D` pruning `EditorOnly`, static Physics `SurfaceTagId -> NavAreaId`, `NavModifierVolume`, `NavLink`) + `SceneNavigationBridge` matching `InputGeometryHash` byte-for-byte. |
| **M31-B1.2** | `C31-05` | `Engine/Asset` (`AssetDSL.hpp`, `AssetTypes.hpp`), `Engine/Cooker` (`NavigationCooker.*`), `Runtime/` | Add `AssetKind::NavMesh` (`KTDC` `NAVM` `.kitenav`), `NavigationCooker` (`DerivedCacheStore` + `KTPK` v2, zero `Cooker -> Scene/Terrain`), and strict VFS `.kitenav` runtime loader with zero runtime Recast baking. |
| **M31-B2.1** | `C31-05` | `Engine/Cooker` (`AssetLinter.cpp`), `Tests/` | Add `AssetLinter` rules `N001`–`N004` (missing Shipping `.kitenav`, stale geometry hash, unprojected `NavLink`, invalid `AgentTypeId`) verified in `KiteNavigationCoreTests`. |
| **M31-B2.2** | `C31-04`, `C31-05` | `Tests/src/Test_NavigationCore.cpp` | Verify `KTDC` `NAVM` cook + `DerivedCacheStore` + `KTPK` v2 strict VFS restore + `verify_runtime_export.py` compatibility. |

### Wave 2 — ECS Crowd, Closed-Loop Physics, SDK, Editor & Closure (`M31-C1.1`..`M31-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M31-C1.1** | `C31-06` | `Engine/Scene` (`NavigationComponents.hpp`, `SceneComponentCodecs.cpp`) | Implement `NavMeshVolumeComponent`, `NavModifierVolumeComponent`, `NavAgentComponent`, `NavObstacleComponent`, `NavLinkComponent` via M26 `TypeDescriptor` + `ReflectedComponentCodec` (YAML, Prefab Variants, Undo/Redo, Reflected Inspector). |
| **M31-C1.2** | `C31-07`, `C31-09` | `Engine/Scene` (`AnimationComponents.hpp`, `SceneNavigationBridge.cpp`, `SceneCharacterBridge.cpp`, `Scene.cpp`) | Add `CharacterControllerComponent::DesiredSpeedOverride` + `YieldToPawnInput`; run `SyncDynamicObstacles` (`DetourTileCache`) and `UpdateCrowdAndAgents` before `CharacterController` (`FixedControls`); run `SyncAgentsFromPhysics` after `PostStepSync`; integrate M22 `Dormancy` / `SceneScheduler` + `SceneEventBus`. |
| **M31-C2.1** | `C31-08` | `ScriptableEntity.*`, `PluginSDK.hpp`, `PluginServices.cpp`, `Plugins/Terrain` | Add non-virtual `ScriptableEntity` Nav helpers (`ABI v5`), `SDK::NavigationServiceId = 5` (`SDK::Version == 1`) with `RegisterWalkableGeometryProvider` (leveraging M26 Batch C-ABI for `Plugins/AI`), and wire `Plugins/Terrain` DLL heightfield + `SurfaceTagId` provider. |
| **M31-C2.2** | `C31-10`, `C31-01`..`C31-10` | `Engine/UI` (`NavMeshBakerPanel.*`), `Editor/`, `Tests/`, `docs/reviews/` | Build `NavMeshBakerPanel` + M25 `ViewportDebugDrawSettings` NavMesh overlay channels (`RenderWorld::DebugLines`), integrate M25 `Profiler`/`MemoryTelemetryRegistry` (`NavigationTiles`), run full Debug/Release regression + `check_architecture.py` + `verify_runtime_export.py`, and archive `docs/reviews/M31_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C31-01`..`C31-10`)

| Req ID | Legacy ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|---|
| `C31-01` | `M25-05` | Vendored `recastnavigation` + Level-1 `Engine/Navigation` + `architecture_rules.json` bans | `M31-A0.1` | §1.1, §2, §4.1 | `ArchitectureBoundaryChecks` | Pending |
| `C31-02` | `M25-05` | Multi-agent `NavAgentProfile`, `NavAreaId` (`0..63`), `NavQueryFilter`, `NavMeshTileCache` (LZ4), `NavigationWorld` queries | `M31-A0.2` | §4.1 | `NavigationCoreUnitTests` | Pending |
| `C31-03` | `M25-06` | Deterministic multi-threaded Recast/TileCache async baker (`JobSystem` + `OperationOwner` cancel/progress) | `M31-A1.1`, `M31-A1.2` | §4.1 | `NavigationCoreUnitTests` | Pending |
| `C31-04` | `M25-06` | Shared `SceneDataDocument` walkable extractor + `SceneNavigationBridge` (`Mesh`, Physics `SurfaceTagId`, `NavModifier`, `Terrain` SDK provider) | `M31-B1.1`, `M31-C2.1` | §1.2, §4.2 | `NavigationCoreUnitTests` | Pending |
| `C31-05` | `M25-06` | `KTDC` `NAVM` `.kitenav`, `NavigationCooker` (`DerivedCacheStore` + `KTPK` v2, zero `Cooker -> Scene/Terrain`), `AssetLinter` `N001`–`N004` | `M31-B1.2`, `M31-B2.1`, `M31-B2.2` | §4.2 | `NavigationCoreUnitTests` | Pending |
| `C31-06` | `M25-07` | ECS Nav components (`NavMeshVolume`, `NavModifierVolume`, `NavAgent`, `NavObstacle`, `NavLink`) + M26 `TypeDescriptor` codecs/Prefabs/Undo | `M31-C1.1` | §4.3 | `NavigationCoreUnitTests`, `ReflectionAndSerializationTests` | Pending |
| `C31-07` | `M25-07` | `DetourTileCache` dynamic obstacle carving, `DetourCrowd` steering (`DesiredSpeedOverride`), `SyncAgentsFromPhysics` closed-loop, `SceneEventBus` | `M31-C1.2` | §1.4, §4.3 | `NavigationCoreUnitTests` | Pending |
| `C31-08` | `M25-07` | Non-virtual `ScriptableEntity` Nav helpers (`ABI v5`) & `SDK::NavigationServiceId = 5` (`SDK::Version == 1`) + `RegisterWalkableGeometryProvider` | `M31-C2.1` | §1.3, §4.3 | `NavigationCoreUnitTests`, `PluginBatchPerformanceTests` | Pending |
| `C31-09` | `M25-07` | M22 `Dormancy` crowd detach/reattach & `SceneScheduler` replan throttling | `M31-C1.2` | §4.3 | `NavigationCoreUnitTests` | Pending |
| `C31-10` | `M25-08` | Editor `NavMeshBakerPanel` (async bake/cancel/stale alert) + M25 `ViewportDebugDrawSettings` NavMesh overlay | `M31-C2.2` | §4.4 | `ArchitectureBoundaryChecks`, `KiteEditor` build | Pending |

---

## 4. Watchdog Verification Commands (Debug & Release)

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug --target KiteEditor KiteNavigationCoreTests KiteReflectionAndSerializationTests KitePluginBatchTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release --target KiteEditor KiteNavigationCoreTests KiteReflectionAndSerializationTests KitePluginBatchTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug --output-on-failure -R "NavigationCoreUnitTests|ReflectionAndSerializationTests|PluginBatchPerformanceTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release --output-on-failure -R "NavigationCoreUnitTests|ReflectionAndSerializationTests|PluginBatchPerformanceTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m31-export-verify --configuration Release
```
