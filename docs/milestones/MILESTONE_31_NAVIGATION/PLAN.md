# Milestone 31 — Navigation System & `Plugins/AI` Foundation Plan

**Status:** Proposed — scheduled alongside `Plugins/AI` with **zero hard technical dependencies on M26, M28, M29, or M30** (all technical prerequisites in `M21`/`M22`/`M24`/`M25`/`M27` are already landed; execution starts only when explicitly released).  
**Execution Structure:** **3 Release Waves / 6 Batches (`M31-A0`..`M31-C2`) / 13 Atomic Checkpoints (`M31-A0.1` → `M31-C2.2`)** across Phases `60.0`–`60.3`, covering **10 canonical requirements (`C31-01`..`C31-10`)** mapped from historical `M25-05`..`M25-08`.  
**Baseline:** Post-M21/M22/M24/M25/M27 codebase (`KTDC` v3, `KTPK` v2, `DerivedCacheStore`, delta-backed `PrefabInstanceComponent`, M22 `Dormancy`/`SceneScheduler`, M24 `Kite::Engine` + `Profiler`/`MemoryTelemetryRegistry`/`ViewportDebugDrawSettings`, M25 `PropertyReflection` + SoA Batch `PluginServices` C-ABI, M27 `SurfaceTagId`/`CharacterControllerComponent`/`SDK::PhysicsServiceId = 4`, and `Plugins/Terrain` DLL).  
**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).  
**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary, Release Waves & Non-Goals

1. **Wave 0 (`M31-A0`–`A1`, Phase `60.0`) — Core Exports, Level-1 `Engine/Navigation`, `recastnavigation` & Async Tiled Baker (`M25-05`, `M25-06`):** Add `KITE_API` to `SectionedBinaryWriter` and expose `Kite::Compression` (LZ4 wrapper) in `Engine/Core`; vendor & pin `ThirdParty/recastnavigation` (`Recast`, `Detour`, `DetourTileCache`, `DetourCrowd` with **`DT_POLYREF64`**); create Level-1 `Kite::Navigation` (`OBJECT` module bundled into `Kite::Engine`, linking only `Kite::Core` + Recast/Detour) enforced in [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json); implement `NavAgentProfile`, `NavAreaId`, `NavQueryFilter`, canonical Level-1 `NavGeometryBuilder` (tessellators, 1 mm quantization, canonical sort, split SHA-256 hashes), `NavMeshTileCache` (LZ4 via `Core`, budgeted obstacle rebuilds), `NavigationWorld` multi-volume queries, and deterministic parallel `NavMeshBaker` on `JobSystem` with `OperationOwner` cancellation.
2. **Wave 1 (`M31-B1`–`B2`, Phase `60.1`) — Dual Thin Extraction Adapters, `.kitenav` Cooking & `AssetLinter` (`M25-06`):** Implement the headless Cooker adapter (`SceneDataDocument` + delta-backed `AssetDSL` prefab composer + `AssetSerializer` + `BuiltinMesh`) and live `SceneNavigationBridge` ECS adapter feeding Level-1 `NavGeometryBuilder` with byte-identical `SceneGeometryHash` parity; add `AssetKind::NavMesh` (`KTDC` `NAVM` `.kitenav` with split hashes), `NavigationCooker` (`DerivedCacheStore` + `KTPK` v2, zero `Cooker -> Scene/Terrain/Spline`), strict VFS runtime loading, and split-hash `AssetLinter` rules `N001`–`N004`.
3. **Wave 2 (`M31-C1`–`C2`, Phases `60.2`–`60.3`) — ECS Nav, Closed-Loop `CharacterController` Steering, M22 Scale, Batch SDK & Editor (`M25-07`, `M25-08`):** Implement all 5 ECS Nav components using M25 `TypeDescriptor` + `ReflectedComponentCodec` (Tier-1 Pure for 4 components, Tier-2 `ReflectedCodecOverrides` for `NavMeshVolumeComponent`); implement `CharacterControllerComponent::{DesiredSpeedOverride, BypassLocomotionRamp}`, active-intent `PawnControlInput` arbitration, `RootMotion` support, budgeted `DetourTileCache` obstacles, `DetourCrowd` steering + `SyncAgentsFromPhysics`, synchronized M22 `Dormancy` across both Navigation and `CharacterController` + `SceneScheduler` throttling + `SceneEventBus`; expose `ScriptableEntity` helpers (`ABI v5`), `SDK::NavigationServiceId = 5` (including true Batch C-ABI crowd endpoints + `RegisterWalkableGeometryProvider` wired to `Plugins/Terrain` DLL), `NavMeshBakerPanel`, M24 `MemoryTelemetryRegistry`/`Profiler`/debug-draw integration, and full Debug/Release closure.

**Explicit Non-Goals:**
- Production `Plugins/Terrain` (chunked LOD GPU rendering, multi-layer splatmap blending, Jolt `HeightFieldShape` colliders, viewport sculpting brushes) and `Plugins/Spline` (Catmull-Rom/Bézier road mesh extrusion, spline-to-terrain carving, viewport control-point gizmos) are intentionally excluded from M31 and deferred to a dedicated World Authoring milestone. M31 wires only `Plugins/Terrain`'s existing foundation DLL into `SDK::NavigationService::RegisterWalkableGeometryProvider` to validate end-to-end C-ABI extensibility without modifying `Engine/Navigation` when Terrain v2 and Spline v2 land later.

---

## 2. Atomic Checkpoint Schedule

### Wave 0 — Core Exports, Level-1 `Engine/Navigation` & Async Baker (`M31-A0.1`..`M31-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M31-A0.1** | `C31-01` | `Engine/Core` (`SectionedBinaryContainer.hpp`, `Compression.hpp/.cpp`), `ThirdParty/recastnavigation`, `Engine/Navigation`, `Engine/EngineBundle`, `scripts/architecture_rules.json` | Add `KITE_API` on `SectionedBinaryWriter` and expose `Kite::Compression` (LZ4 via `KiteLZ4`); vendor & pin `recastnavigation` (`UPSTREAM_PIN.txt`, `DT_POLYREF64`); add Level-1 `Kite::Navigation` (`OBJECT` bundled in `Kite::Engine`) linking only `Kite::Core` + Recast/Detour; enforce `scripts/architecture_rules.json` module & vendor-include bans (`check_architecture.py` passes). |
| **M31-A0.2** | `C31-02` | `Engine/Navigation` (`NavTypes.hpp`, `NavGeometryBuilder.*`, `NavMeshTileCache.*`, `NavigationWorld.*`) | Implement `NavAgentProfile`, `NavAreaId` (`0..63`), `NavQueryFilter`, `SurfaceAreaRule`, canonical Level-1 `NavGeometryBuilder` (primitive/`BuiltinMesh` tessellators, 1 mm quantization, canonical sort, split SHA-256 hashes), `NavMeshTileCache` (LZ4 via `Core`, `MaxLayersPerTile=8`, `MaxObstacles=256`, `MaxTileRebuildsPerTick=4`, Cylinder + OBB carving), and `NavigationWorld` (multi-volume priority layers, per-`AgentTypeId` `dtNavMesh`/`dtTileCache`/`dtCrowd`, thread-safe `dtNavMeshQuery` pool, `ExtractDebugLines`). |
| **M31-A1.1** | `C31-03` | `Engine/Navigation` (`NavMeshBaker.*`, `NavMeshSerializer.*`) | Implement deterministic parallel Recast/TileCache tile baker across `Kite::JobSystem` workers with `OperationOwner` cancellation, atomic tile progress counters, and `KTDC` `NAVM` (`NavMeshMetaV1` split-hash) serialization/deserialization. |
| **M31-A1.2** | `C31-01`..`C31-03` | `Tests/CMakeLists.txt`, `Tests/src/Test_NavigationCore.cpp` | Headless `KiteNavigationCoreTests` (linking solely `Kite::Engine`) validating multi-agent baking, 1-vs-N worker determinism, `OperationOwner` cancel safety, budgeted obstacle rebuilds, multi-volume priority queries, and `FindPath`/`RaycastNavMesh`. |

### Wave 1 — Dual Walkable Adapters, `.kitenav` Cooking & Linting (`M31-B1.1`..`M31-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M31-B1.1** | `C31-04` | `Engine/Cooker` (`NavigationGeometryAdapter.*`), `Engine/Scene` (`SceneNavigationBridge.*`) | Implement thin Cooker adapter (`SceneDataDocument` + delta-backed `AssetDSL` prefab expansion + `AssetSerializer` + `BuiltinMesh`, pruning `EditorOnly` subtrees) and live ECS adapter (`SceneNavigationBridge`), both feeding Level-1 `NavGeometryBuilder`; verify byte-identical `SceneGeometryHash` parity across nested Prefab variants, `builtin://` meshes, and static `CollisionShape3D`/`CompoundCollider3D` + `SurfaceTag`. |
| **M31-B1.2** | `C31-05` | `Engine/Asset` (`AssetDSL.hpp`, `AssetTypes.hpp`), `Engine/Cooker` (`NavigationCooker.*`), `Runtime/` | Add `AssetKind::NavMesh` / `AssetType::NavMesh` (`.kitenav`), `NavigationCooker` (`DerivedCacheStore` + `KTPK` v2, zero `Cooker -> Scene/Terrain/Spline`), and strict VFS `.kitenav` runtime loader with zero runtime Recast baking. |
| **M31-B2.1** | `C31-05` | `Engine/Cooker` (`AssetLinter.cpp`), `Tests/src/Test_NavigationCore.cpp` | Add `AssetLinter` rules `N001`–`N004` validating split `SceneGeometryHash`, `ConfigAndLinksHash`, and `HasExternalProviders` (catching missing/stale scene/prefab bakes and missing terrain bakes without false positives on plugin-terrain scenes). |
| **M31-B2.2** | `C31-04`, `C31-05` | `Tests/src/Test_NavigationCore.cpp` | Verify end-to-end `KTDC` `NAVM` cook + `DerivedCacheStore` hit + `KTPK` v2 strict VFS restore + Prefab variant parity + `verify_runtime_export.py` compatibility. |

### Wave 2 — ECS Crowd, Closed-Loop Physics, M22 Scale, Batch SDK, Editor & Closure (`M31-C1.1`..`M31-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M31-C1.1** | `C31-06` | `Engine/Scene` (`NavigationComponents.hpp`, `SceneComponentCodecs.cpp`) | Implement `NavMeshVolumeComponent` (Tier-2 `ReflectedCodecOverrides`), `NavModifierVolumeComponent`, `NavAgentComponent`, `NavObstacleComponent`, and `NavLinkComponent` (Tier-1 `PureReflected` via M25 `TypeDescriptor` + `ReflectedComponentCodec`), verified in `KiteReflectionAndSerializationTests`. |
| **M31-C1.2a** | `C31-07` | `Engine/Scene` (`AnimationComponents.hpp`, `SceneNavigationBridge.cpp`, `SceneCharacterBridge.cpp`, `Scene.cpp`) | Add `CharacterControllerComponent::{DesiredSpeedOverride, BypassLocomotionRamp}` + active-intent `PawnControlInput` arbitration (`YieldToPawnInput`) + `RootMotion` drive mode; execute budgeted `SyncDynamicObstacles` and `UpdateCrowdAndAgents` after scripts and before `SceneCharacterBridge::OnFixedUpdate` (`FixedControls`); run `SyncAgentsFromPhysics` in `PostStepSync`. |
| **M31-C1.2b** | `C31-07`, `C31-09` | `Engine/Scene` (`Scene.cpp`, `SceneNavigationBridge.cpp`, `SceneCharacterBridge.cpp`) | Hook `Scene::ApplySimulationDecision` to synchronize M22 `Dormant` transitions across both `SceneNavigationBridge` (`dtCrowd` `O(1)` detach/reattach + wake repath) and `SceneCharacterBridge` (zeroing steering + `AllowPhysicsDetachment`); throttle `Near`/`Far` repaths via `SceneScheduler`; emit `SceneEventBus` navigation events before `m_EventBus.Drain(4)`. |
| **M31-C2.1** | `C31-08` | `Engine/Scene/include/Kite/ScriptableEntity.hpp`, `Engine/PluginSDK/`, `Engine/PluginServices/`, `Plugins/Terrain/` | Add non-virtual `ScriptableEntity` Nav helpers (`ABI v5`); add `SDK::NavigationServiceId = 5` (`SDK::Version == 1`, `StructSize`-tiered with `BatchSetAgentDestinations`/`BatchStopAgents`/`BatchGetAgentStates` + owner-scoped `RegisterWalkableGeometryProvider`); wire `Plugins/Terrain` (`NativeTerrain::SurfaceTag` + per-scene tracker); rebuild `KitePluginSDKPackage` & plugin DLLs (`KitePluginBatchTests` passes). |
| **M31-C2.2** | `C31-10`, `C31-01`..`C31-10` | `Engine/Renderer` (`ViewportDebugDrawSettings.hpp`), `Engine/SceneRendering` (`SceneExtraction.cpp`), `Engine/UI` (`NavMeshBakerPanel.*`), `Editor/`, `Tests/`, `docs/reviews/` | Build `NavMeshBakerPanel` + `ShowNavMesh` & 5 default-`false` channels in M24 `ViewportDebugDrawSettings` (`RenderWorld::DebugLines`); instrument M24 `Profiler` (`"Navigation"`) & `MemoryTelemetryRegistry` (`NavigationTiles`); run full Debug/Release CTest + `check_architecture.py` + `verify_runtime_export.py`, and archive `docs/reviews/M31_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C31-01`..`C31-10`)

| Req ID | Legacy ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|---|
| `C31-01` | `M25-05` | Core LZ4/`SectionedBinaryWriter` exports, vendored `recastnavigation` (`DT_POLYREF64`), Level-1 `Engine/Navigation` + `architecture_rules.json` bans | `M31-A0.1` | §1.1, §2, §4.1 | `ArchitectureBoundaryChecks` | Pending |
| `C31-02` | `M25-05` | `NavAgentProfile`, `NavAreaId` (`0..63`), `NavQueryFilter`, `SurfaceAreaRule`, `NavGeometryBuilder`, `NavMeshTileCache` (LZ4), `NavigationWorld` queries | `M31-A0.2` | §4.1 | `NavigationCoreUnitTests` | Pending |
| `C31-03` | `M25-06` | Deterministic multi-threaded Recast/TileCache async baker (`JobSystem` + `OperationOwner` cancel/progress) & `KTDC` `NAVM` serialization | `M31-A1.1`, `M31-A1.2` | §4.1 | `NavigationCoreUnitTests` | Pending |
| `C31-04` | `M25-06` | Dual thin walkable adapters (Cooker `.kitescene`/delta-Prefab/`AssetSerializer` + live `SceneNavigationBridge`) + `Terrain` SDK provider feeding `NavGeometryBuilder` | `M31-B1.1`, `M31-C2.1` | §1.2, §4.2 | `NavigationCoreUnitTests` | Pending |
| `C31-05` | `M25-06` | `KTDC` `NAVM` `.kitenav` split hashes, `NavigationCooker` (`DerivedCacheStore` + `KTPK` v2, zero `Cooker -> Scene/Terrain`), `AssetLinter` `N001`–`N004` | `M31-B1.2`, `M31-B2.1`, `M31-B2.2` | §1.2, §4.2 | `NavigationCoreUnitTests` | Pending |
| `C31-06` | `M25-07` | ECS Nav components (`NavMeshVolume` Tier-2, `NavModifierVolume`/`NavAgent`/`NavObstacle`/`NavLink` Tier-1) via M25 `TypeDescriptor` codecs/Prefabs/Undo | `M31-C1.1` | §1.5, §4.3 | `NavigationCoreUnitTests`, `ReflectionAndSerializationTests` | Pending |
| `C31-07` | `M25-07` | Budgeted `DetourTileCache` obstacles, `DetourCrowd` steering (`DesiredSpeedOverride`, `BypassLocomotionRamp`, active-pawn/`RootMotion` arbitration), `SyncAgentsFromPhysics`, `SceneEventBus` | `M31-C1.2a`, `M31-C1.2b` | §1.4, §4.3 | `NavigationCoreUnitTests` | Pending |
| `C31-08` | `M25-07` | Non-virtual `ScriptableEntity` Nav helpers (`ABI v5`) & `SDK::NavigationServiceId = 5` (`SDK::Version == 1`, Batch C-ABI + `RegisterWalkableGeometryProvider`) | `M31-C2.1` | §1.3, §4.3 | `NavigationCoreUnitTests`, `PluginBatchPerformanceTests` | Pending |
| `C31-09` | `M25-07` | M22 `Dormancy` sync across Navigation + `CharacterController` & `SceneScheduler` repath throttling | `M31-C1.2b` | §1.4, §4.3 | `NavigationCoreUnitTests` | Pending |
| `C31-10` | `M25-08` | Editor `NavMeshBakerPanel` (async bake/cancel/split-hash stale alert), M24 `Profiler`/`MemoryTelemetryRegistry`, `ShowNavMesh` overlay (default off) | `M31-C2.2` | §1.5, §4.4 | `ArchitectureBoundaryChecks`, `KiteEditor` build | Pending |

---

## 4. Watchdog Verification Commands (Debug & Release)

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug --target KiteEditor KitePluginSDKPackage KiteNavigationCoreTests KiteReflectionAndSerializationTests KitePluginBatchTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release --target KiteEditor KitePluginSDKPackage KiteNavigationCoreTests KiteReflectionAndSerializationTests KitePluginBatchTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug --output-on-failure -R "NavigationCoreUnitTests|ReflectionAndSerializationTests|PluginBatchPerformanceTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release --output-on-failure -R "NavigationCoreUnitTests|ReflectionAndSerializationTests|PluginBatchPerformanceTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m31-export-verify --configuration Release
```
