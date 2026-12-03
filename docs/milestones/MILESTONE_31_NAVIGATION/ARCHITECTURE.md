# Milestone 31 — Navigation System & `Plugins/AI` Foundation Architecture

**Status:** Proposed (`Phase 60.0`–`60.3` — `3` Release Waves / `6` Batches `M31-A0`..`M31-C2` / `12` Atomic Checkpoints `M31-A0.1`..`M31-C2.2`, covering `10` Canonical Requirements `C31-01`..`C31-10`, mapped from historical `M25-05`..`M25-08`).  
**Baseline:** Post-M21/M22/M24/M25/M27/M26/M30 codebase — M21 `SectionedBinaryContainer` (`KTDC` v3) + `DerivedCacheStore` + `KTPK` v2 + `Engine/Cooker`, M22 `SimulationScale`/`Dormancy`/`SceneScheduler`/`SDK::SimulationScaleServiceId = 3`, M24 `Kite::Engine` (`OBJECT` bundle) + `KITE_PROFILE_*` + `MemoryTelemetryRegistry` + `ViewportDebugDrawSettings`, M25 `PropertyReflection` (`ReflectedComponentCodec`) + dense Batch C-ABI `PluginServices`, M27 `PhysicsHandles` + `SurfaceTagId` + `CharacterControllerComponent` + `SDK::PhysicsServiceId = 4`, and `Plugins/Terrain` (`TerrainRuntime` dynamic SDK plugin DLL via `SDK::RuntimeServices`).  
**Scheduling & Handoffs:** Scheduled **post-M26 and post-M30 Performance Rollout** in Era 5 alongside the plugin ecosystem, providing `Engine/Navigation` (`Level 1` `OBJECT` module bundled in `Kite::Engine`) and `SDK::NavigationServiceId = 5` directly for **`Plugins/AI`** while consuming M24's profiler/debug-draw, M25's property reflection/Batch C-ABI, and M27's physics/surface contracts.  
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Layering & Resolved Baseline Gaps

Moving Navigation into its own post-rollout milestone alongside `Plugins/AI` resolves **4 architectural gaps** identified against [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) and the live codebase:

1. **Zero-Cycle `Engine/Navigation` at `Level 1` (`C31-01`):**
   - `Engine/Navigation` (`Kite::Navigation`, `OBJECT` module bundled in `Kite::Engine`) sits at `Level1_Hardware_Services` in [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json), linking **ONLY `Kite::Core` + `ThirdParty/recastnavigation`** (`Recast`, `Detour`, `DetourTileCache`, `DetourCrowd`, reusing `KiteLZ4` via `Kite::Core` for `dtTileCacheCompressor`).
   - `Engine/Scene` (`Level 3`) links `Kite::Navigation` for ECS components, `SceneNavigationBridge`, and `ScriptableEntity` helpers (`ABI v5`); `Engine/Cooker` (`Level 5`) links `Kite::Engine` for headless `.kitenav` (`KTDC` `NAVM`) baking and validation; `UI`, `Scripts`, `Runtime`, and `PluginSDK` strictly ban `Recast.h` / `Detour*.h` includes.

2. **Cooker Architecture Compatibility (`C31-04`, `C31-05`):**
   - [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) strictly forbids `Cooker` from importing **`Scene`** or **`Terrain`**. Placing `CollectWalkableGeometry` solely in `Engine/Scene` (`SceneNavigationBridge`) would break offline `KiteCooker` baking and `AssetLinter` `N002` hash checks.
   - *Resolution:*
     - Place canonical `NavGeometryInput` + deterministic sorting/quantization + SHA-256 `ComputeNavGeometryHash(...)` in **Level-1 `Engine/Navigation`**.
     - Standard scene geometry (`MeshInstance3D`, static `CollisionShape3D`/`CompoundCollider3D` + `PhysicsMaterial` `SurfaceTagId`, `NavMeshVolumeComponent`, `NavModifierVolumeComponent`, `NavLinkComponent`, `EntityStateComponent` `EditorOnly` pruning) is extracted via a **shared headless `SceneDataDocument` (`Level 0`) + `AssetSerializer` walker** usable identically by both `Engine/Cooker` (`NavigationCooker`) and `Engine/Scene` (`SceneNavigationBridge`), guaranteeing byte-identical `InputGeometryHash` values without `Cooker -> Scene`.
     - For optional SDK plugins (e.g., `Plugins/Terrain` `kite.terrain/Terrain`), `NavigationCooker` never links `Plugins/Terrain`: plugin-backed terrain either exports portable heightfield/walkable-source data via a generic schema OR is baked in Editor (`NavMeshBakerPanel` querying live SDK providers) into `.kitenav`, which `NavigationCooker` validates (`KTDC` `NAVM` schema/CRC + `AssetLinter` `N001`–`N004`) and packs into `KTPK` v2. `KiteRuntime` loads `.kitenav` strictly from VFS with zero runtime Recast baking.

3. **C-ABI Plugin Walkable Geometry Provider on `SDK::NavigationServiceId = 5` (`C31-04`, `C31-08`):**
   - Production `TerrainRuntime` ([`Plugins/Terrain/CMakeLists.txt`](../../../Plugins/Terrain/CMakeLists.txt#L1-L12), [`TerrainPluginRuntime.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainPluginRuntime.cpp#L54-L65)) is a **dynamic SDK Plugin DLL** that only communicates through `Kite::SDK`.
   - `SDK::NavigationService` (`NavigationServiceId = 5`, `SDK::Version == 1`) exposes owner-scoped C-ABI POD registration **`RegisterWalkableGeometryProvider` / `UnregisterWalkableGeometryProvider`** so `TerrainRuntime` (and future procedural/spline plugins) supply heightfield triangles and `SurfaceTagId`s across the DLL boundary without reverse links, while `Plugins/AI` leverages M25's Batch C-ABI for high-count crowd agents.

4. **Closed-Loop `CharacterController` Steering & `PawnControlInput` Arbitration (`C31-06`, `C31-07`):**
   - [`CharacterControllerComponent`](../../../Engine/Scene/include/Kite/AnimationComponents.hpp) derives velocity as `MoveDirection * (IsRunning ? RunSpeed : WalkSpeed)` and [`SceneCharacterBridge::OnFixedUpdate`](../../../Engine/Scene/src/SceneCharacterBridge.cpp) overwrites `MoveDirection` when `PawnControlInputComponent` is present.
   - M31 adds `float DesiredSpeedOverride = -1.0f;` to `CharacterControllerComponent` (preserving `DetourCrowd` smooth acceleration & `AutoBrake`), adds explicit `NavAgentComponent::YieldToPawnInput` arbitration, and adds post-step **closed-loop feedback (`SyncAgentsFromPhysics`)** syncing authoritative Jolt `CharacterController` position/velocity back into `dtCrowdAgent` (triggering corridor reset/repath when physical push/slide exceeds `RepathDeviationThreshold`).

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

| Layer | Module(s) | Owns in M31 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` (`OBJECT`) | Reuses `SectionedBinaryContainer` (`KTDC`), `KiteLZ4`, `OperationOwner`, `JobSystem`, M24 `Profiler` & `MemoryTelemetryRegistry`, M25 `PropertyReflection`, and `SceneDataDocument`. | `Recast.h`, `Detour*.h`, `Scene`, `Editor` |
| **Level 1** | `Navigation` (`Engine/Navigation` `OBJECT`) | Pure-CPU `NavAgentProfile`, `NavAreaId`, `NavQueryFilter`, `NavGeometryInput` + `ComputeNavGeometryHash`, deterministic async `Recast`/`DetourTileCache` tile baker (`NavMeshBaker`), `NavMeshTileCache` (LZ4 via `Core`), `NavigationWorld` (`dtNavMesh`, `dtTileCache`, `dtNavMeshQuery` pool, `dtCrowd`), debug poly extraction. | `Scene`, `Physics`, `Renderer`, `RHI`, `Cooker`, `UI`, `Editor`, `Terrain` |
| **Level 2** | `Asset` (`OBJECT`) | `AssetKind::NavMesh` / `AssetType::NavMesh` (`.kitenav`), `NavMeshAsset` metadata & dependency enumeration. | `Scene`, `<imgui.h>`, `Editor` |
| **Level 3** | `Scene` (`OBJECT`) | `NavigationComponents.hpp` (`NavMeshVolume`, `NavModifierVolume`, `NavAgent`, `NavObstacle`, `NavLink`), `CharacterControllerComponent::DesiredSpeedOverride`, `SceneNavigationBridge` (`FixedControls` steering + `SyncAgentsFromPhysics` + M22 dormancy + `SceneEventBus`), M25 `TypeDescriptor` + `ReflectedComponentCodec`, non-virtual `ScriptableEntity` Nav helpers (`ABI v5`). | Direct `Plugins/Terrain` includes, `<imgui.h>`, `Editor`, `RHISceneRenderer.hpp` |
| **Level 5** | `PluginSDK`, `PluginServices`, `Plugins/Terrain`, `Cooker`, `KiteCooker`, `UI`, `Editor`, `Runtime`, `Scripts` | **`PluginSDK`:** POD `SDK::NavigationServiceId = 5` (`SDK::Version == 1`) + `RegisterWalkableGeometryProvider`. **`PluginServices` & `Plugins/Terrain`:** Owner/thread/scene-validated service + Terrain heightfield provider. **`Cooker` (`links Kite::Engine`):** `NavigationCooker` (`KTDC` `NAVM` `.kitenav`) + `AssetLinter` `N001`–`N004`. **`UI` & `Editor`:** `NavMeshBakerPanel` + NavMesh channels in M24's `ViewportDebugDrawSettings` (`RenderWorld::DebugLines`). **`Runtime`:** Strict VFS `.kitenav` loading with zero runtime Recast bake. | `Recast.h` / `Detour*.h` banned in `UI`, `Scripts`, `Runtime`, `PluginSDK`; `Cooker` excludes `Scene` and `Terrain` |

---

## 3. Architecture & Data-Flow Diagram

```mermaid
flowchart LR
    subgraph Sources ["Walkable Sources (Scene + SDK Plugins)"]
        MeshPhys["Static Meshes + Physics (SurfaceTagId) + NavModifierVolume + NavLink"] --> DocWalker["Shared SceneDataDocument / Bridge Extractor"]
        TerrainDLL["Plugins/Terrain (Dynamic DLL)"] -->|"SDK::NavigationService RegisterWalkableGeometryProvider"| Bridge["SceneNavigationBridge (Level 3)"]
        DocWalker -->|"NavGeometryInput + Deterministic Hash"| NavMod["Kite::Navigation (Level 1: Recast, Detour, TileCache, Crowd)"]
        Bridge -->|"NavGeometryInput"| NavMod
    end

    subgraph Pipeline ["Offline Cook, Runtime Crowd & Closed-Loop Physics"]
        NavMod -->|"Async Bake / Cooker"| KTDC["KTDC NAVM (.kitenav in DerivedCache / KTPK v2)"]
        KTDC -->|"Strict VFS Load (KiteRuntime)"| NavMod
        NavMod -->|"FixedControls: DesiredVelocity -> DesiredSpeedOverride"| CharCtrl["CharacterController (Jolt)"]
        CharCtrl -->|"PostStepSync: SyncAgentsFromPhysics"| NavMod
        M22Scale["M22 Dormancy / SceneScheduler"] -->|"Suspend / Throttle Agents"| Bridge
        NavMod -->|"SDK::NavigationServiceId = 5 (M25 Batch C-ABI)"| AIPlugin["Plugins/AI & ScriptableEntity (ABI v5)"]
        NavMod -->|"M24 Overlay Channel"| DebugLines["RenderWorld::DebugLines"]
    end
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.4`)

### 4.1 `Engine/Navigation` Core (`Level 1`, `ThirdParty/recastnavigation`) (`C31-01`–`C31-03`)

- **ThirdParty Vendoring (`ThirdParty/recastnavigation`):** Pin upstream `recastnavigation` (Zlib) with `UPSTREAM_PIN.txt` compiling ONLY static `Recast`, `Detour`, `DetourTileCache`, and `DetourCrowd` (no `RecastDemo`, `Tests`, or SDL).
- **Module Boundary (`Engine/Navigation`):** Links ONLY `Kite::Core` + Recast/Detour static targets. Zero includes from `Scene`, `Physics`, `Renderer`, `Asset`, `UI`, or `Editor`.
- **Core Types (`Engine/Navigation/include/Kite/Navigation/`):**
  - `NavAgentProfile`: `AgentTypeId`, `Name`, `Radius`, `Height`, `MaxClimb`, `MaxSlopeDeg`, `CellSize`, `CellHeight`, `TileSizeVoxels`, `MaxTiles`, `MaxPolysPerTile`.
  - `NavAreaId` (`0=Null/Blocked`, `1=Walkable`, `2=Road`, `3=Grass`, `4=Mud`, `5=Water`, `6=Jump`, `7=Door`, `8..63=Custom`) & `NavQueryFilter` (`AreaCosts[64]`, capability flags).
  - `NavGeometryInput` & `NavOffMeshLinkInput` + deterministic sorting/quantization & `ComputeNavGeometryHash(...)`.
  - `NavMeshTileCache`: wraps `dtNavMesh` + `dtTileCache` using LZ4 via `Kite::Core`, supporting dynamic `Cylinder` and oriented `Box` obstacle carving without raw mesh revoxelization.
  - `NavigationWorld`: manages per-`AgentTypeId` `NavMeshLayer` (`dtNavMesh`, `dtTileCache`, thread-safe `dtNavMeshQuery` pool, `dtCrowd`), path/spatial queries (`FindPath`, `RaycastNavMesh`, `FindNearestPoint`, `FindRandomPoint`, `FindRandomPointAroundCircle`), and `ExtractDebugMesh`.
  - `NavMeshBaker`: deterministic parallel `(tx, ty)` tile rasterization & compression across `Kite::JobSystem` workers using `OperationOwner` for safe cancellation and atomic `CompletedTiles / TotalTiles` progress.

### 4.2 `KTDC` `NAVM` Binary Asset, `NavigationCooker` & `AssetLinter` (`C31-04`, `C31-05`)

- **Container Format (`.kitenav`, `AssetKind::NavMesh` / `AssetType::NavMesh`):**
  - Uses [`SectionedBinaryContainer`](../../../Engine/Core/include/Kite/SectionedBinaryContainer.hpp) (`Magic = "KTDC"`, `DomainFourCC = "NAVM"`):
    - `META` (`KTDC_SECTION_MANDATORY`, schema v1): `{ uint32_t FormatVersion; uint32_t AgentLayerCount; uint64_t InputGeometryHash; float BoundsMin[3]; float BoundsMax[3]; }` + `NavAgentProfile` table + default `AreaCosts`.
    - `TILE` / `TCAC` (`KTDC_SECTION_MANDATORY`, schema v1): serialized `dtTileCache` params + compressed tile layers (or static `dtMeshHeader` tiles when `EnableDynamicObstacles == false`).
- **Headless Cooker & Strict VFS (`Engine/Cooker/include/Kite/NavigationCooker.hpp`):**
  - Reads `.kitescene` via Level-0 `SceneDataDocument` + `AssetSerializer` (zero `Engine/Scene` or `Plugins/Terrain` linkage), cooks deterministic static-mesh/physics/modifier/link navmeshes into `DerivedCacheStore` keyed by SHA-256 `(GeometrySoupHash, ModifiersHash, OffMeshLinksHash, AgentProfilesHash)`, validates pre-baked plugin-terrain `.kitenav` files, and packs `.kitenav` into `KTPK` v2.
  - `KiteRuntime` loads `.kitenav` strictly via `FileSystem::ReadBinaryFile` under `StrictPackageMode(true)` with **zero runtime Recast baking**.
- **`AssetLinter` Rules (`N001`–`N004`):**
  - `N001` (Error): Scene contains `NavMeshVolumeComponent` or `NavAgentComponent` in Shipping profile but referenced `.kitenav` asset is missing/unbaked.
  - `N002` (Warning): Baked `.kitenav` `InputGeometryHash` is stale relative to scene geometry.
  - `N003` (Warning): `NavLinkComponent` endpoint fails projection onto walkable NavMesh within `Radius`.
  - `N004` (Warning): `NavAgentComponent::AgentTypeId` references an unconfigured `NavAgentProfile`.

### 4.3 ECS Components, `SceneNavigationBridge`, Closed-Loop Steering & SDK (`C31-06`–`C31-09`)

- **ECS Components (`Engine/Scene/include/Kite/NavigationComponents.hpp` — zero Recast/Detour headers; M25 `TypeDescriptor` + `ReflectedComponentCodec` + Prefabs + Undo/Redo + Reflected Inspector):**
  - `NavMeshVolumeComponent`, `NavModifierVolumeComponent`, `NavAgentComponent` (adding `bool YieldToPawnInput = true;`, `float RepathDeviationThreshold = 0.75f;`), `NavObstacleComponent`, `NavLinkComponent`.
  - Extend `CharacterControllerComponent` with `float DesiredSpeedOverride = -1.0f;` (`< 0` uses `IsRunning ? RunSpeed : WalkSpeed`).
- **Fixed-Tick Execution (`Scene::ExecuteFixedControlsPhase` & `ExecutePostStepSyncPhase`):**
  1. `SyncDynamicObstacles`: updates moved `NavObstacleComponent`s (`dtTileCache`) with bounded per-tick rebuild budget.
  2. `UpdateCrowdAndAgents`: ticks `dtCrowd`, reads `DesiredVelocity`, and when `DriveMode == CharacterControllerInput` (and not yielding to active `PawnControlInputComponent`) writes normalized `MoveDirection` + `DesiredSpeedOverride` onto `CharacterControllerComponent` **before** `SceneCharacterBridge::OnFixedUpdate` and `PhysicsScene::Step`. Publishes `"Navigation.PathComplete"`, `"Navigation.PathFailed"`, and `"Navigation.OffMeshLinkEntered"` on `SceneEventBus`.
  3. `SyncAgentsFromPhysics` (after `PostStepSync`): feeds authoritative Jolt `CharacterController` world position/velocity back into `dtCrowdAgent`, resetting/repathing corridors if physical push/slope deviation exceeds `RepathDeviationThreshold`.
- **M22 Simulation Scale Integration:** Entities entering `SimulationTier::Dormant` detach from `dtCrowd` (`O(1)` suspension) and re-attach + repath on wake; `Near`/`Far` tiers throttle repath frequency via `SceneScheduler`.
- **ABI-Safe Scripting & `Plugins/AI` SDK Contracts:**
  - Non-virtual `ScriptableEntity` helpers (`FindNavPath`, `RaycastNavMesh`, `SampleNavMeshPoint`, `SetNavDestination`, `StopNavAgent`, `GetNavAgentState`) preserving `KITE_SCRIPT_ABI_VERSION == 5`.
  - Versioned **`SDK::NavigationServiceId = 5`** (`struct NavigationService`, `SDK::Version == 1` preserved): `FindPath`, `Raycast`, `FindNearestPoint`, `FindRandomPoint`, `SetAgentDestination`, `StopAgent`, `GetAgentState`, plus owner-scoped **`RegisterWalkableGeometryProvider` / `UnregisterWalkableGeometryProvider`** for `Plugins/Terrain` and other domain plugins (integrated with M25 Batch C-ABI).

### 4.4 Editor `NavMeshBakerPanel` & M24 Overlay Integration (`C31-10`)

- **NavMesh Baker UI (`NavMeshBakerPanel` / `EntityInspector`):** Edit `NavAgentProfile` list, `GeometrySourceMask`, area cost presets; trigger async `Bake NavMesh` (live progress bar + Cancel via `OperationOwner`), `Rebuild Dirty Tiles`, `Clear`, tile/poly/TileCache RAM readouts (feeding M24 `MemoryTelemetryRegistry` `NavigationTiles`), and `Stale Bake` alert.
- **Viewport Overlay:** Registers NavMesh channels (`NavMeshPolys`, `NavMeshTileBorders`, `NavMeshObstacles`, `NavOffMeshLinks`, `NavAgentPaths`) with M24's `ViewportDebugDrawSettings` rendering uniformly via `RenderWorld::DebugLines`.

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| Cooked `.kitenav` missing or corrupt in Strict VFS Runtime | Log structured diagnostic, disable navigation queries cleanly (`PathStatus::Unavailable`), never invoke Recast baking at runtime. |
| User cancels mid-bake in Editor `NavMeshBakerPanel` | `OperationOwner::Invalidate()` aborts worker tasks cleanly before committing partial tiles; retains previous valid NavMesh or clean empty state. |
| `NavAgentComponent` + `CharacterControllerComponent` + `PawnControlInputComponent` | `YieldToPawnInput` arbitrates cleanly; `CharacterController` retains authoritative Jolt collision/gravity; `SyncAgentsFromPhysics` prevents `dtCrowd` drift after wall slides/pushes. |
| `NavAgent` enters M22 `Dormant` tier | Detach from `dtCrowd` cleanly (`0` crowd CPU ticks); retain destination intent and re-attach + repath on wake. |
| `Plugins/Terrain` DLL unloaded while registered as walkable provider | Owner-scoped cleanup unregisters provider automatically via `PluginServices` teardown barrier. |
