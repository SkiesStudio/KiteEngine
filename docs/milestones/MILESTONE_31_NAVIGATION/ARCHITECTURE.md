# Milestone 31 — Navigation System & `Plugins/AI` Foundation Architecture

**Status:** Implemented & Verified (`Phase 60.0`–`60.3` — `3` Release Waves / `6` Batches `M31-A0`..`M31-C2` / `16` Atomic Checkpoints `M31-A0.1a`..`M31-C2.2b`, covering `10` Canonical Requirements `C31-01`..`C31-10`, mapped from historical `M25-05`..`M25-08`).  
**Baseline:** Post-M21/M22/M24/M25/M27 codebase (`KTDC` v3 [`SectionedBinaryContainer`](../../../Engine/Core/include/Kite/SectionedBinaryContainer.hpp), `DerivedCacheStore`, `KTPK` v2, M21 delta-backed `PrefabInstanceComponent`, M22 `SimulationScale`/`Dormancy`/`SceneScheduler`, M24 Dual-Mode `Kite::Engine` `OBJECT` bundle + `KITE_PROFILE_*` + [`MemoryTelemetryRegistry`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp) + [`ViewportDebugDrawSettings`](../../../Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp), M25 [`PropertyReflection`](../../../Engine/SceneData/include/Kite/PropertyReflection.hpp) + SoA Batch C-ABI `PluginServices`, M27 `PhysicsHandles` + `SurfaceTagId` + `CharacterControllerComponent` + `SDK::PhysicsServiceId = 4`, and dynamic SDK `Plugins/Terrain` / `Plugins/Spline` DLLs).  
**Scheduling & Handoffs:** Scheduled in Era 5 alongside `Plugins/AI`; has **zero hard technical dependencies** on M26 (Nanite), M28 (Scene Rendering), M29 (VSM), or M30 (Rollout), allowing clean parallel development on a dedicated worktree once explicitly released. Future production `Plugins/Terrain` & `Plugins/Spline` refactors are intentionally kept out of M31 scope and integrate cleanly via M31's C-ABI `WalkableGeometryProvider` without modifying `Engine/Navigation`.  
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Layering & Resolved Codebase Gaps

Aligning Navigation against [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) and the live post-M24/M25/M27 codebase resolves **5 architectural and implementation gaps**:

1. **Zero-Cycle `Engine/Navigation` at `Level 1` + Core Export Prerequisites (`C31-01`):**
   - `Engine/Navigation` (`Kite::Navigation`, `OBJECT` module bundled in `Kite::Engine`) sits at `Level1_Hardware_Services` in [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json), linking **ONLY `Kite::Core` (`PUBLIC`) + single static target `KiteRecastNavigation` (`PRIVATE`)** from `ThirdParty/recastnavigation` (pinned tag `v1.6.0`, `UPSTREAM_PIN.txt`, compiling `Recast`, `Detour`, `DetourTileCache`, `DetourCrowd` with **`-DDT_POLYREF64=1`**).
   - **Core Prerequisites Resolved in `M31-A0.1b`:**
     - [`Engine/Core/CMakeLists.txt`](../../../Engine/Core/CMakeLists.txt#L28-L34) links `KiteLZ4` as `PRIVATE` without exposing a public LZ4 header. M31 adds a thin `KITE_API` wrapper `Engine/Core/include/Kite/Compression.hpp` (`MaxCompressedSizeLZ4` / `CompressLZ4` / `DecompressLZ4`) so `Engine/Navigation` implements `dtTileCacheCompressor` via `Kite::Core` without duplicating LZ4 linkage.
     - [`SectionedBinaryContainer.hpp`](../../../Engine/Core/include/Kite/SectionedBinaryContainer.hpp#L56-L68) exports `KITE_API` on `SectionedBinaryReader`, whereas `SectionedBinaryWriter::Serialize` and `SectionedBinaryWriter::WriteToFile` currently omit `KITE_API`. M31 adds `KITE_API` to `SectionedBinaryWriter` so Level-5 `Engine/Cooker` and tests link cleanly under `KITE_BUILD_SHARED_ENGINE=ON`.
   - **Zero Vendor Leakage:** Public headers under `Engine/Navigation/include/` never expose `Recast.h` or `Detour*.h` (using pImpl and opaque IDs/handles). [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) registers `"ThirdParty/recastnavigation": "recastnavigation/"` in `vendor_include_roots` and bans `"Recast"`, `"Detour"`, and `"recastnavigation/"` in `forbidden_vendor_includes` across `Core`, `SceneData`, `Asset`, `Physics`, `Scene`, `UI`, `UI2D`, `Scripts`, `Runtime`, `PluginSDK`, `PluginServices`, `Editor`, `Cooker`, `KiteCooker`, `SceneRendering`, and `EngineBundle`.

2. **Module-Graph-Safe Walkable Extraction, Delta-Prefab Parity & Split Hashes (`C31-04`, `C31-05`):**
   - [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) strictly forbids `Asset -> SceneData`, `SceneData -> Asset`, `Navigation -> SceneData/Asset`, `Cooker -> Scene`, and `Scene -> Cooker`. Therefore, no single shared walker module can import both `SceneData` and `Asset` while being included by both `Engine/Cooker` and `Engine/Scene`.
   - *Resolution (Canonical Level-1 Builder + Dual Thin Adapters):*
     - Place the **single canonical `NavGeometryBuilder` & `NavGeometryInput` sink** inside **Level-1 `Engine/Navigation`**: includes canonical primitive tessellators (`Box`, `Sphere`, `Capsule`, `Cylinder`, `Cone`, `Plane`) and `BuiltinMeshId` generators (reusing [`BuiltinMesh.hpp`](../../../Engine/Core/include/Kite/BuiltinMesh.hpp)), fixed **1 mm spatial quantization** (`int64_t q = llround(double(v) * 1000.0)`), canonical triangle/modifier/link sorting, deterministic `SurfaceTagId -> NavAreaId` lookup (by normalized FNV-1a tag ID, zero `Physics` linkage), and **split SHA-256 hashing** (`SceneGeometryHash`, `ExternalProviderHash`, `ConfigAndLinksHash`).
     - **Offline Cooker/Linter Adapter (`Engine/Cooker`):** Parses `.kitescene` via [`SceneDataDocument`](../../../Engine/SceneData/src/SceneDataDocument.cpp) (Level 0) **AND** expands **delta-backed `PrefabInstanceComponent`** hierarchies via `AssetDSL` (reusing [`CookGraphBuilder.cpp`](../../../Engine/Cooker/src/CookGraphBuilder.cpp#L918-L1076)'s `ComposeAndInspectPrefab` pattern with accumulated `TransformComponent` world matrices, nested variant property/transform overrides, and `EntityStateComponent::EditorOnly` subtree pruning). Loads `.kitebin` meshes via `AssetSerializer`, `builtin://` primitives via `BuiltinMesh`, static `CollisionShape3D`/`CompoundCollider3D` + `PhysicsMaterial` `SurfaceTag`, `NavMeshVolumeComponent`, `NavModifierVolumeComponent`, and `NavLinkComponent` directly into Level-1 `NavGeometryBuilder` — zero `Cooker -> Scene` or `Cooker -> Terrain` linkage.
     - **Live Scene Adapter (`Engine/Scene`, `SceneNavigationBridge`):** Walks live `entt::registry` (already expanded by `PrefabComposer`, respecting `IsEntityActive` and `EditorOnly` pruning) plus live SDK external providers into the **exact same Level-1 `NavGeometryBuilder`**.
     - **Split Hash Stale Detection (Zero False `N002`):** `KTDC` `NAVM` `META` stores `SceneGeometryHash`, `ExternalProviderHash`, and `ConfigAndLinksHash` independently. Offline `AssetLinter` validates `SceneGeometryHash` and `ConfigAndLinksHash` (catching stale scene/prefab/modifier/link edits reliably) without producing false `N002` warnings on scenes containing plugin-backed terrain when `HasExternalProviders` is set, while emitting an explicit warning/error if a scene references `kite.terrain/Terrain` yet `HasExternalProviders == 0`.

3. **Extensible C-ABI Plugin Providers & Batch Crowd Service on `SDK::NavigationServiceId = 5` (`C31-04`, `C31-08`):**
   - Production [`Plugins/Terrain`](../../../Plugins/Terrain/CMakeLists.txt#L1-L12) and `Plugins/Spline` are dynamic SDK Plugin DLLs communicating strictly through `Kite::SDK`.
   - `SDK::NavigationService` (`NavigationServiceId = 5`, `SDK::Version == 1`, `StructSize`-tiered POD layout) provides:
     - Owner-scoped **`RegisterWalkableGeometryProvider` / `UnregisterWalkableGeometryProvider`** supplying world-space triangle chunks + per-triangle `SurfaceTagId` / optional `NavAreaId` override + optional `NavModifierVolumePOD` strips (future-proofing both `Plugins/Terrain` heightfields and `Plugins/Spline` road ribbons without modifying M31).
     - True **M25 Batch C-ABI** crowd endpoints (`BatchSetAgentDestinations`, `BatchStopAgents`, `BatchGetAgentStates`) alongside single-entity query helpers so `Plugins/AI` drives hundreds/thousands of crowd agents without per-entity C-ABI overhead.
   - **Bounded M31 `Plugins/Terrain` Update:** Add `SurfaceTag` (default `"Terrain"`) to [`NativeTerrain.hpp`](../../../Plugins/Terrain/Runtime/include/KiteTerrain/NativeTerrain.hpp) and lightweight per-scene `(EntityRef, NativeTerrain*)` tracking inside [`TerrainPluginRuntime.cpp`](../../../Plugins/Terrain/Runtime/src/TerrainPluginRuntime.cpp#L12-L26) (`Create`/`Destroy`) so the provider emits authoritative heightfield triangles per `sceneId`. Updating [`PluginSDK.hpp`](../../../Engine/PluginSDK/include/Kite/PluginSDK.hpp) updates `KITE_PLUGIN_SDK_HASH` ([`Engine/PluginSDK/CMakeLists.txt`](../../../Engine/PluginSDK/CMakeLists.txt#L11-L16)), requiring rebuild of `KitePluginSDKPackage` and all plugin DLLs.

4. **Closed-Loop `CharacterController`, Active `PawnControlInput`, `RootMotion` & M22 `Dormancy` Arbitration (`C31-06`, `C31-07`, `C31-09`):**
   - [`CharacterControllerComponent`](../../../Engine/Scene/include/Kite/AnimationComponents.hpp#L322-L402) currently computes velocity via `MoveDirection * (IsRunning ? RunSpeed : WalkSpeed)` and [`CharacterController::Update`](../../../Engine/Physics/src/CharacterController.cpp#L195-L234) always applies Jolt's `GroundAcceleration`/`GroundDeceleration` ramp unless `bypassAcceleration == true`. Meanwhile, [`SceneCharacterBridge::OnFixedUpdate`](../../../Engine/Scene/src/SceneCharacterBridge.cpp#L86-L103) unconditionally overwrites `MoveDirection` whenever `PawnControlInputComponent` is attached (even when idle) and does not check `scene.IsSimulationDormant(entityID)`, while [`Scene::ApplySimulationDecision`](../../../Engine/Scene/src/Scene.cpp#L388-L445) does not detach/suppress `CharacterControllerComponent` on dormancy.
   - *Resolution:*
     - Add transient (non-serialized) `float DesiredSpeedOverride = -1.0f;` and `bool BypassLocomotionRamp = false;` to `CharacterControllerComponent`. When `DesiredSpeedOverride >= 0.0f`, `CharacterControllerComponent::Update` uses it and passes `BypassLocomotionRamp` to `RuntimeController->Update(dt, bypass)` to prevent double-damping against `DetourCrowd`'s own acceleration/`AutoBrake`.
     - Update `SceneCharacterBridge::OnFixedUpdate` so `PawnControlInputComponent` claims steering (and resets `DesiredSpeedOverride = -1.0f`, `BypassLocomotionRamp = false`) only when input is **active** (`length(MoveAxis) > 1e-3f || JumpRequested`) or when no active `NavAgentComponent` with `YieldToPawnInput` is driving the entity.
     - Support `NavAgentDriveMode::{TransformOnly, CharacterControllerInput, RootMotion}`: under `RootMotion`, `AnimatorComponent` drives horizontal root displacement while `SyncAgentsFromPhysics` keeps `dtCrowdAgent` synchronized without fighting animation motion.
     - Synchronize M22 `Dormancy` across **both** `SceneNavigationBridge` (`dtCrowd` `O(1)` detach/reattach + repath on wake) and `SceneCharacterBridge` (clearing `MoveDirection`/`DesiredSpeedOverride`/`BypassLocomotionRamp`, skipping dormant updates, and toggling `RuntimeController->SetEnabledInSimulation(!dormant)` when `AllowPhysicsDetachment` is enabled).

5. **M25 Reflection Tiers & M24 Safe Debug-Draw Defaults (`C31-06`, `C31-10`):**
   - [`PropertyReflection.hpp`](../../../Engine/SceneData/include/Kite/PropertyReflection.hpp#L19-L41) does not encode dynamic struct arrays, so M31 explicitly separates M25 tiers: `NavModifierVolumeComponent`, `NavAgentComponent`, `NavObstacleComponent`, and `NavLinkComponent` use **Tier-1 `PureReflected`** (`TypeDescriptor` + `ReflectedComponentCodec<T>`), while `NavMeshVolumeComponent` (owning dynamic `std::vector<NavAgentProfile>` and `AreaCosts[64]`/`SurfaceAreaMappings`) uses **Tier-2 `HookedReflected`** with `ReflectedCodecOverrides` ([`ReflectedComponentCodec.hpp`](../../../Engine/SceneData/include/Kite/ReflectedComponentCodec.hpp#L14-L20)).
   - [`ViewportDebugDrawSettings::IsChannelEnabled`](../../../Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp#L43-L54) returns `true` for unregistered `CustomChannels` keys. M31 adds `bool ShowNavMesh = false;` and explicitly initializes all 5 NavMesh overlay channels (`NavMeshPolys`, `NavMeshTileBorders`, `NavMeshObstacles`, `NavOffMeshLinks`, `NavAgentPaths`) to `false` by default, rendering area-colored wireframes via `RenderWorld::DebugLines` ([`RenderWorld.hpp`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L370-L375)) in [`SceneExtraction.cpp`](../../../Engine/SceneRendering/src/SceneExtraction.cpp#L2047-L2067).

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

| Layer | Module(s) | Owns in M31 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` (`OBJECT`) | Adds `Compression.hpp` (LZ4 block helpers) and `KITE_API` on `SectionedBinaryWriter`; reuses `SectionedBinaryContainer` (`KTDC`), `OperationOwner`, `JobSystem`, `BuiltinMesh`, M24 `Profiler` & `MemoryTelemetryRegistry`, M25 `PropertyReflection`, and `SceneDataDocument`. | `Recast.h`, `Detour*.h`, `Asset`, `Scene`, `Editor` |
| **Level 1** | `Navigation` (`Engine/Navigation` `OBJECT`) | Pure-CPU `NavAgentProfile`, `NavAreaId`, `NavQueryFilter`, `NavGeometryInput` + canonical `NavGeometryBuilder` (tessellators, 1 mm quantization, canonical sort, split hashes), `NavMeshTileCache` (LZ4 via `Core`), `NavigationWorld` (`dtNavMesh`, `dtTileCache`, `dtNavMeshQuery` pool, `dtCrowd`), deterministic async `NavMeshBaker`, `KTDC` `NAVM` serialization, debug line extraction. | `SceneData`, `Asset`, `Scene`, `Physics`, `Renderer`, `RHI`, `Cooker`, `UI`, `Editor`, `Terrain`, `Spline` |
| **Level 2** | `Asset` (`OBJECT`) | `AssetKind::NavMesh` / `AssetType::NavMesh` (`.kitenav`), `NavMeshAsset` metadata & dependency enumeration. | `SceneData`, `Scene`, `<imgui.h>`, `Editor`, `Recast.h`, `Detour*.h` |
| **Level 3** | `Scene` (`OBJECT`) | `NavigationComponents.hpp` (`NavMeshVolume`, `NavModifierVolume`, `NavAgent`, `NavObstacle`, `NavLink`), `CharacterControllerComponent::{DesiredSpeedOverride, BypassLocomotionRamp}`, `SceneNavigationBridge` (live ECS adapter, `FixedControls` steering, `SyncAgentsFromPhysics`, M22 dormancy, `SceneEventBus`), `SceneCharacterBridge` dormancy & active-pawn hooks, M25 codecs, non-virtual `ScriptableEntity` Nav helpers (`ABI v5`). | Direct `Plugins/Terrain`/`Plugins/Spline` includes, `<imgui.h>`, `Editor`, `RHISceneRenderer.hpp`, `Cooker` |
| **Level 4** | `SceneRendering`, `EngineBundle` | `EngineBundle` links `Kite::Navigation` into `Kite::Engine` (DLL & static); `SceneExtraction.cpp` extracts NavMesh debug channels into `RenderWorld::DebugLines` respecting `ShowNavMesh`. | `Editor`, `UI`, `Cooker`, `Recast.h`, `Detour*.h` |
| **Level 5** | `PluginSDK`, `PluginServices`, `Plugins/Terrain`, `Cooker`, `KiteCooker`, `UI`, `Editor`, `Runtime`, `Scripts` | **`PluginSDK`:** POD `SDK::NavigationServiceId = 5` (`SDK::Version == 1`, Batch C-ABI + `RegisterWalkableGeometryProvider`). **`PluginServices` & `Plugins/Terrain`:** Owner/thread/scene-validated service + Terrain heightfield & `SurfaceTag` provider. **`Cooker` (`links Kite::Engine`):** Headless `.kitescene` + delta-prefab `AssetDSL` adapter -> `NavigationCooker` (`KTDC` `NAVM` `.kitenav`) + `AssetLinter` `N001`–`N004`. **`UI` & `Editor`:** `NavMeshBakerPanel` + `ViewportDebugDrawSettings` controls. **`Runtime`:** Strict VFS `.kitenav` loading with zero runtime Recast bake. | `Recast.h` / `Detour*.h` banned in `UI`, `Scripts`, `Runtime`, `PluginSDK`, `PluginServices`, `Editor`, `Cooker`, `KiteCooker`; `Cooker` excludes `Scene`, `Terrain`, `Spline` |

---

## 3. Architecture & Data-Flow Diagram

```mermaid
flowchart LR
    subgraph Sources ["Dual Thin Walkable Adapters -> Canonical Level-1 Builder"]
        CookAdapter["Cooker Adapter (SceneDataDocument + AssetDSL Delta Prefabs + AssetSerializer + BuiltinMesh)"] -->|"Triangles, Modifiers, Links"| NavBuilder["Kite::Navigation NavGeometryBuilder (1 mm Quantize, Sort, Split Hashes)"]
        SceneAdapter["SceneNavigationBridge (Live ECS Registry)"] -->|"Triangles, Modifiers, Links"| NavBuilder
        TerrainDLL["Plugins/Terrain & Future Plugins/Spline (DLLs)"] -->|"SDK::NavigationService RegisterWalkableGeometryProvider"| NavBuilder
        NavBuilder -->|"Deterministic Input + Split Hashes"| Baker["NavMeshBaker / NavMeshWorld (Recast, Detour64, TileCache LZ4, Crowd)"]
    end

    subgraph Pipeline ["Cooked VFS, Closed-Loop Physics, M22 Scale & Batch SDK"]
        Baker -->|"Async Bake / NavigationCooker"| KTDC["KTDC NAVM (.kitenav in DerivedCache / KTPK v2)"]
        KTDC -->|"Strict VFS Load (KiteRuntime)"| Baker
        Baker -->|"FixedControls: MoveDirection + DesiredSpeedOverride + BypassRamp"| CharCtrl["CharacterController (Jolt) <-> Active Pawn / RootMotion"]
        CharCtrl -->|"PostStepSync: SyncAgentsFromPhysics + SceneEventBus"| Baker
        M22Scale["M22 Dormancy / SceneScheduler"] -->|"Detach Crowd + Suppress CharacterController"| CharCtrl
        Baker -->|"SDK::NavigationServiceId = 5 (Batch C-ABI)"| AIPlugin["Plugins/AI & ScriptableEntity (ABI v5)"]
        Baker -->|"ShowNavMesh Channels (Default Off)"| DebugLines["RenderWorld::DebugLines"]
    end
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.4`)

### 4.1 `Engine/Navigation` Core (`Level 1`, `ThirdParty/recastnavigation`) (`C31-01`–`C31-03`)

- **ThirdParty Vendoring (`ThirdParty/recastnavigation`):** Pin upstream `recastnavigation` tag **`v1.6.0`** (Zlib) with `UPSTREAM_PIN.txt` into a single static CMake target **`KiteRecastNavigation`** compiling ONLY `Recast`, `Detour`, `DetourTileCache`, and `DetourCrowd` with **`-DDT_POLYREF64=1`** enabled (preventing 32-bit tile/poly exhaustion on large worlds), excluding `RecastDemo`, `Tests`, `DebugUtils`, and SDL.
- **Module Boundary (`Engine/Navigation`):** Links ONLY `Kite::Core` (`PUBLIC`) + `KiteRecastNavigation` (`PRIVATE`). Zero includes from `SceneData`, `Asset`, `Scene`, `Physics`, `Renderer`, `Cooker`, `UI`, or `Editor`. Public headers expose zero `Recast.h` / `Detour*.h` symbols.
- **Core Types (`Engine/Navigation/include/Kite/Navigation/`):**
  - `NavAgentProfile`: `AgentTypeId`, `Name`, `Radius`, `Height`, `MaxClimb`, `MaxSlopeDeg`, `CellSize`, `CellHeight`, `TileSizeVoxels`, `MaxTiles`, `MaxPolysPerTile`, `MaxAgents` (default `256`).
  - `NavAreaId` (`0=Null/Blocked`, `1=Walkable`, `2=Road`, `3=Grass`, `4=Mud`, `5=Water`, `6=Jump`, `7=Door`, `8..63=Custom`), `NavQueryFilter` (`AreaCosts[64]`, include/exclude flags), and `SurfaceAreaRule` (maps deterministic FNV-1a `SurfaceTagId` hashes to `NavAreaId` without linking `Engine/Physics`).
  - `NavGeometryInput`, `NavModifierInput`, `NavOffMeshLinkInput`, and **`NavGeometryBuilder`**: provides deterministic primitive tessellators (`Box`, `Sphere`, `Capsule`, `Cylinder`, `Cone`, `Plane`), `BuiltinMeshId` tessellation ([`BuiltinMesh.hpp`](../../../Engine/Core/include/Kite/BuiltinMesh.hpp)), world-space transform baking, fixed **1 mm vertex quantization**, canonical sorting (independent of EnTT iteration or job order), and **split SHA-256 hashes** (`SceneGeometryHash`, `ExternalProviderHash`, `ConfigAndLinksHash`).
  - `NavMeshTileCache`: wraps `dtNavMesh` + `dtTileCache` backed by `Kite::Compression` (LZ4 via `Core`), configured with explicit bounds (`MaxLayersPerTile = 8`, `MaxObstacles = 256`, `MaxTileRebuildsPerTick = 4`), supporting dynamic `Cylinder` and oriented `Box` (`dtTileCache::addBoxObstacle`) carving without raw mesh revoxelization.
  - `NavigationWorld`: manages active `NavMeshVolume` entries (overlapping volumes resolve queries by highest `Priority`, tie-broken by deterministic Volume Entity UUID), per-`AgentTypeId` `NavMeshLayer` (`dtNavMesh`, `dtTileCache`, thread-safe `dtNavMeshQuery` pool, `dtCrowd`), path/spatial queries (`FindPath`, `RaycastNavMesh`, `FindNearestPoint`, `FindRandomPoint`, `FindRandomPointAroundCircle`), and `ExtractDebugLines`. *Cross-profile note:* each `AgentTypeId` owns an independent `dtCrowd`, so agents of differing profiles resolve physical separation at the Jolt `CharacterController` layer rather than cross-crowd RVO.
  - `NavMeshBaker`: deterministic parallel `(tx, ty)` tile rasterization & compression across `Kite::JobSystem` workers using `OperationOwner` for safe cancellation and atomic `CompletedTiles / TotalTiles` progress.

### 4.2 `KTDC` `NAVM` Binary Asset, Dual Adapters, `NavigationCooker` & `AssetLinter` (`C31-04`, `C31-05`)

- **Container Format (`.kitenav`, `AssetKind::NavMesh` / `AssetType::NavMesh`):**
  - Uses [`SectionedBinaryContainer`](../../../Engine/Core/include/Kite/SectionedBinaryContainer.hpp) (`Magic = "KTDC"`, `DomainFourCC = "NAVM"`):
    - `META` (`KTDC_SECTION_MANDATORY`, schema v1):
      ```cpp
      struct NavMeshMetaV1 {
          uint32_t FormatVersion = 1;
          uint32_t PolyRefBits = 64;
          uint32_t AgentLayerCount = 0;
          uint32_t Flags = 0;              // Bit 0: HasDynamicTileCache, Bit 1: HasExternalProviders
          uint64_t SceneGeometryHash = 0;  // Hash of Scene + Prefabs + Builtins + Colliders
          uint64_t ExternalProviderHash = 0; // Hash of Plugin/Terrain/Spline providers
          uint64_t ConfigAndLinksHash = 0; // Hash of Profiles + SurfaceRules + Modifiers + Links
          float BoundsMin[3]{};
          float BoundsMax[3]{};
      };
      ```
      followed by the serialized `NavAgentProfile` table, default `AreaCosts[64]`, and `SurfaceAreaRule` table.
    - `TILE` / `TCAC` (`KTDC_SECTION_MANDATORY`, schema v1): serialized `dtTileCache` params + compressed tile layers (or static `dtMeshHeader` tiles when `EnableDynamicObstacles == false`).
- **Multi-`NavMeshVolumeComponent` Scene Policy:** A scene may author `0`, `1`, or `N` `NavMeshVolumeComponent` entities. Each volume owns its world AABB, `Priority`, `AgentProfiles`, and `BakedAssetPath` (`.kitenav`). `NavigationWorld` loads every active volume's `.kitenav` and routes spatial/agent queries by volume containment + `Priority`.
- **Dual Adapters, `CookGraph` Reachability, Headless Cooker & Single Runtime Load Path (`Engine/Cooker/include/Kite/NavigationCooker.hpp`):**
  - **CookGraph Reachability & Packaging ([`CookGraph.hpp`](../../../Engine/Cooker/include/Kite/CookGraph.hpp), [`CookGraphBuilder.cpp`](../../../Engine/Cooker/src/CookGraphBuilder.cpp), [`ProjectCooker.cpp`](../../../Engine/Cooker/src/ProjectCooker.cpp)):** Adds `CookTargetKind::NavMesh` and extracts `NavMeshVolumeComponent::BakedAssetPath` edges from `.kitescene` passive sections / prefabs so `ProjectCooker` tracks `.kitenav` reachability and packs cooked `.kitenav` binaries into `KTPK` v2.
  - **Cooker Adapter (`NavigationCooker`):** Reads `.kitescene` via Level-0 `SceneDataDocument`, expands delta-backed `PrefabInstanceComponent` trees via `AssetDSL` (nested variants + property/transform overrides + `EditorOnly` pruning), loads `.kitebin` meshes via `AssetSerializer` + `builtin://` via `BuiltinMesh`, feeds Level-1 `NavGeometryBuilder`, and stores deterministic `.kitenav` products in `DerivedCacheStore` keyed by SHA-256 `(SceneGeometryHash, ConfigAndLinksHash, AgentProfilesHash)` before packing into `KTPK` v2. For scenes with `HasExternalProviders` (e.g., `Plugins/Terrain`), `NavigationCooker` validates pre-baked `.kitenav` containers (`KTDC` `NAVM` schema/CRC + `SceneGeometryHash` + `ConfigAndLinksHash`) and packs them into `KTPK` v2 without linking `Scene`, `Terrain`, or `Spline`.
  - **Unified Runtime Load Path & Strict VFS:** `Scene::OnRuntimeStart` loads active `NavMeshVolumeComponent` `.kitenav` blobs via `FileSystem::ReadBinaryFile` (shared identically by Editor Play and Shipping `KiteRuntime` under `StrictPackageMode(true)`), strictly forbidding runtime Recast baking when `FileSystem::IsStrictPackageMode() == true`.
- **`AssetLinter` Rules (`N001`–`N004`):**
  - `N001` (Error): Scene contains `NavMeshVolumeComponent` or `NavAgentComponent` in Shipping profile but referenced `.kitenav` asset is missing/unbaked (or scene contains `kite.terrain/Terrain` while referenced `.kitenav` has `HasExternalProviders == 0`).
  - `N002` (Warning): Baked `.kitenav` `SceneGeometryHash` or `ConfigAndLinksHash` is stale relative to current scene/prefab/modifier/link geometry (split hashes prevent false positives when `Plugins/Terrain` is present).
  - `N003` (Warning): `NavLinkComponent` endpoint fails projection onto walkable NavMesh within `Radius` (checked against the cooked `.kitenav` when available).
  - `N004` (Warning): `NavAgentComponent::AgentTypeId` references an unconfigured `NavAgentProfile`.

### 4.3 ECS Components, Fixed-Tick Pipeline, Closed-Loop Steering, M22 Scale & SDK (`C31-06`–`C31-09`)

- **ECS Components (`Engine/Scene/include/Kite/NavigationComponents.hpp` — zero Recast/Detour headers):**
  - **Tier-1 `PureReflected`** (`TypeDescriptor` + `ReflectedComponentCodec<T>` for automatic YAML, PropertyTree, Prefab Variants, Undo/Redo, Reflected Inspector): `NavModifierVolumeComponent`, `NavAgentComponent` (including `NavAgentDriveMode DriveMode`, `bool YieldToPawnInput = true`, `float RepathDeviationThreshold = 0.75f`), `NavObstacleComponent`, `NavLinkComponent`.
  - **Tier-2 `HookedReflected`** (`ReflectedCodecOverrides`): `NavMeshVolumeComponent` (handling dynamic `std::vector<NavAgentProfile>`, `AreaCosts[64]`, `SurfaceAreaRules`, `Priority`, and transient immutable `std::shared_ptr<const std::vector<uint8_t>> BakedNavBytes`).
  - **Edit ↔ Play Snapshot Contract ([`PlayModeController.cpp`](../../../Editor/src/Services/PlayModeController.cpp)):** `NavMeshVolumeComponent` stores the latest baked `KTDC NAVM` blob in immutable `BakedNavBytes` (zero-copy `O(1)` shared pointer copy during `Scene::Copy`). `Scene::OnRuntimeStart` instantiates a fresh, isolated mutable `NavigationWorld` (`dtTileCache` + `dtCrowd`) for the Play scene from `BakedNavBytes` (or `FileSystem::ReadBinaryFile(BakedAssetPath)`), ensuring dynamic obstacles and crowd agents during Play never mutate the Edit scene's NavMesh on Stop. `PlayModeController::OnScenePlay` cancels any in-flight Editor async bake via `OperationOwner::Invalidate()` before cloning the scene.
  - Extend `CharacterControllerComponent` with transient fields `float DesiredSpeedOverride = -1.0f;` and `bool BypassLocomotionRamp = false;`.
- **Fixed-Tick Execution ([`Scene::ExecuteFixedControlsPhase`](../../../Engine/Scene/src/Scene.cpp#L723-L772) & [`Scene::ExecutePostStepSyncPhase`](../../../Engine/Scene/src/Scene.cpp#L785-L800)):**
  1. **Scripts & Pawn Input (`FixedControls`, pre-navigation):** `UpdatePlayerControllers()` and `SceneScriptBridge::OnFixedUpdate(...)` run first so gameplay scripts can issue `SetNavDestination` / `StopNavAgent` or update `PawnControlInputComponent` with zero 1-tick latency.
  2. **`SceneNavigationBridge::SyncDynamicObstacles`:** Updates moved `NavObstacleComponent`s in `dtTileCache` honoring `MaxTileRebuildsPerTick` (`4` tiles/tick; overflow queues deterministically by Entity UUID for subsequent ticks).
  3. **`SceneNavigationBridge::UpdateCrowdAndAgents`:** Ticks `dtCrowd`. If `DriveMode == TransformOnly`, applies displacement directly to `TransformComponent`. If `DriveMode == CharacterControllerInput` (and not yielding to active `PawnControlInputComponent` where `length(MoveAxis) > 1e-3f || JumpRequested`), writes normalized `MoveDirection`, sets `DesiredSpeedOverride`, and sets `BypassLocomotionRamp = true` on `CharacterControllerComponent` **before** `SceneCharacterBridge::OnFixedUpdate` and `PhysicsScene::Step`. If `DriveMode == RootMotion`, yields horizontal velocity to `AnimatorComponent` root motion. Publishes `"Navigation.PathComplete"`, `"Navigation.PathFailed"`, and `"Navigation.OffMeshLinkEntered"` on `SceneEventBus`.
  4. **`SceneCharacterBridge::OnFixedUpdate`:** Skips dormant entities; activates `PawnControlInputComponent` (resetting `DesiredSpeedOverride = -1.0f`, `BypassLocomotionRamp = false`) only when pawn input is active or no non-yielding `NavAgentComponent` is steering; steps Jolt `CharacterController` (`BypassLocomotionRamp` eliminates double-damping).
  5. **`SceneNavigationBridge::SyncAgentsFromPhysics` (`PostStepSync`, before `m_EventBus.Drain(4)`):** Feeds authoritative Jolt `CharacterController` position/velocity (or `RootMotion` world transform) back into `dtCrowdAgent`, resetting/repathing corridors if physical push/wall-slide deviation exceeds `RepathDeviationThreshold`.
- **M22 Simulation Scale Integration:** [`Scene::ApplySimulationDecision`](../../../Engine/Scene/src/Scene.cpp#L388-L445) notifies both `SceneNavigationBridge` and `SceneCharacterBridge` on dormancy transitions: entering `SimulationTier::Dormant` detaches the agent from `dtCrowd` (`O(1)` suspension), clears `CharacterControllerComponent` steering intent (`MoveDirection = {0}`, `DesiredSpeedOverride = -1`, `BypassLocomotionRamp = false`), and optionally disables `RuntimeController` physics simulation (`AllowPhysicsDetachment`); waking re-attaches and repaths to retained destination. `Near`/`Far` tiers throttle repath frequency via `SceneScheduler`.
- **ABI-Safe Scripting & `Plugins/AI` SDK Contracts:**
  - Non-virtual `ScriptableEntity` helpers (`FindNavPath`, `RaycastNavMesh`, `SampleNavMeshPoint`, `SetNavDestination`, `StopNavAgent`, `GetNavAgentState`) preserving `KITE_SCRIPT_ABI_VERSION == 5`.
  - Versioned **`SDK::NavigationServiceId = 5`** (`struct NavigationService`, `SDK::Version == 1`, `StructSize`-tiered POD layout):
    - **Queries & Single-Agent Ops:** `FindPath`, `Raycast`, `FindNearestPoint`, `FindRandomPoint`, `SetAgentDestination`, `StopAgent`, `GetAgentState`.
    - **M25 Batch C-ABI Crowd Ops:** `BatchSetAgentDestinations`, `BatchStopAgents`, `BatchGetAgentStates` (flat entity/request/state spans matching `BatchGetTransforms` semantics for high-count `Plugins/AI` crowds).
    - **Owner-Scoped Walkable Geometry Providers:** `RegisterWalkableGeometryProvider` / `UnregisterWalkableGeometryProvider` accepting world-space triangle chunks + per-triangle `SurfaceTagId` / optional `NavAreaId` override + optional `NavModifierVolumePOD` strips, cleanly wired to `Plugins/Terrain` DLL (and future `Plugins/Spline`).

### 4.4 Editor `NavMeshBakerPanel`, M24 Diagnostics & Viewport Overlays (`C31-10`)

- **NavMesh Baker UI (`NavMeshBakerPanel` / `EntityInspector`):** Select active `NavMeshVolumeComponent`, edit `NavAgentProfile` list, `SurfaceAreaRule`s, `AreaCosts`, and `GeometrySourceMask`; trigger async `Bake NavMesh` (live progress bar + Cancel via `OperationOwner`), `Rebuild Dirty Tiles`, `Clear`, inspect tile/poly/RAM readouts (registered with M24 `MemoryTelemetryRegistry::RegisterCustomDomain("NavigationTiles", MemoryDomainKind::PhysicalBacking)`), and view split-hash `Stale Bake` diagnostics.
- **Profiler & Viewport Overlay:** Instrument baking, obstacle updates, and crowd ticks with `KITE_PROFILE_SCOPE_CAT(..., "Navigation")`. Add `bool ShowNavMesh = false;` and initialize all 5 NavMesh channels (`NavMeshPolys`, `NavMeshTileBorders`, `NavMeshObstacles`, `NavOffMeshLinks`, `NavAgentPaths`) explicitly to `false` in [`ViewportDebugDrawSettings`](../../../Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp), emitting area-colored wireframes through `RenderWorld::DebugLines` in [`SceneExtraction.cpp`](../../../Engine/SceneRendering/src/SceneExtraction.cpp).

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| Cooked `.kitenav` missing or corrupt in Strict VFS Runtime | Log structured diagnostic, disable navigation queries cleanly (`PathStatus::Unavailable`), never invoke Recast baking at runtime. |
| User cancels mid-bake in Editor `NavMeshBakerPanel` | `OperationOwner::Invalidate()` aborts worker tasks cleanly before committing partial tiles; retains previous valid NavMesh or clean empty state. |
| Scene contains delta-backed Prefabs + `Plugins/Terrain` during offline `AssetLinter N002` | Cooker adapter expands delta-backed Prefabs via `AssetDSL` into Level-1 `NavGeometryBuilder` and checks `SceneGeometryHash` + `ConfigAndLinksHash` independently of `ExternalProviderHash` (no false-positive `N002`). |
| Dynamic obstacle surge exceeds `MaxTileRebuildsPerTick` (`4`) | Enqueue dirty tiles in deterministic UUID/tile order and process up to budget per fixed tick, preventing frame-time spikes. |
| `NavAgent` + `CharacterController` + `PawnControlInput` + `RootMotion` | Active pawn input (`MoveAxis`/`Jump`) arbitrates via `YieldToPawnInput`; `BypassLocomotionRamp` eliminates double-damping; `RootMotion` retains animation displacement; `SyncAgentsFromPhysics` prevents `dtCrowd` corridor drift. |
| `NavAgent` enters M22 `Dormant` tier | Detach from `dtCrowd` (`0` crowd CPU ticks), zero/suppress `CharacterControllerComponent` steering & physics (per `AllowPhysicsDetachment`), retain destination intent, and re-attach + repath on wake. |
| `Plugins/Terrain` DLL unloaded while registered as walkable provider | Owner-scoped cleanup unregisters provider automatically via `PluginServices` teardown barrier without dangling function pointers. |
