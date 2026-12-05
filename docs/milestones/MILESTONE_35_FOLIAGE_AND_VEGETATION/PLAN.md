# Milestone 35 — Production Foliage & Vegetation Ecosystem Plan (`Plugins/Foliage`, Hierarchical Wind, Grass Interaction & Impostors)

**Status:** **Completed & Verified (`feat/m33-terrain-spline`)** — built atop [Milestone 33](../MILESTONE_33_TERRAIN_AND_SPLINE/PLAN.md) and [Milestone 34](../MILESTONE_34_ADVANCED_WORLD_AND_STREAMING/PLAN.md); see [Closure Report](../../reviews/M35_CLOSURE_REPORT.md) (interactive Editor GUI viewport visual inspection: `NOT RUN`).  
**Execution Structure:** **4 Release Waves / 8 Batches (`M35-A0`..`M35-D2`) / 16 Atomic Checkpoints (`M35-A0.1` → `M35-D2.2`)** across Phases `64.0`–`64.3`, covering **12 canonical requirements (`C35-01`..`C35-12`)**.  
**Baseline:** Post-M33 (`Plugins/Terrain`, `Plugins/Spline`, `ProceduralGeometryServiceId = 7`, `PhysicsServiceId = 4`, `NavigationServiceId = 5`, `EditorViewportToolServiceId = 8`, `WorldQueryServiceId = 9`, `PluginBusServiceId = 10`, `AssetIOServiceId = 11`, `ScriptableEntity` ABI v5), M32 (`EngineWind` `b12`), M23 (`GPUIndirectCuller`/`space8`), M24 (`MemoryTelemetryRegistry`, `ViewportDebugDrawSettings`), M21 (`KTDC`/`KTPK` v2), and M14/M16 `RenderMaterialData` `Subsurface`. Aligned on `VertexColor` and `InstanceRandom` schemas with [Milestone 36](../MILESTONE_36_MATERIAL_SYSTEM_2_0/PLAN.md) Wave 0, and optionally consumes [Milestone 37](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/PLAN.md) atmosphere/cloud shadows/DDGI when active.  
**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).  
**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`, use `-j 8` for builds & `-L cpu` tests, and keep `-L gpu` tests sequential (`-j 1`) per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary, Release Waves & Non-Goals

1. **Wave 0 (`M35-A0`–`A1`, Phase `64.0`) — GPU-Instanced Foliage Gateway, Persistent Grass Bend Map & `Plugins/Foliage` Scaffold:** Extend `SceneData::SceneExtension` and `SDK::ProceduralGeometryServiceId = 7` (`StructSize`-tiered) with `UpsertInstancedBatch`, `UpdateInstancedMask`, `DestroyInstancedBatch`, and `SetFoliageInteractionStamps` routed into [`GPUIndirectCuller`](../../../Engine/SceneRendering/include/Kite/GPUIndirectCuller.hpp) (`space8`) + a camera-centered `RG16_FLOAT` **Persistent Grass Bend Map** with spring-back recovery (tracked in M24 `"FoliageInstances"`); scaffold SDK-native `Plugins/Foliage` (`kite.foliage -> kite.terrain, kite.spline`; `FoliageRuntime` + `FoliageEditor` DLLs in `scripts/architecture_rules.json`), `.kitefoliage` `FoliageSpeciesAsset`, and `KTDC` `FOLI` `64m×64m` spatial cells.
2. **Wave 1 (`M35-B1`–`B2`, Phase `64.1`) — Ecological Scatter, Clustering, Ground-Color Sampling & Viewport Brushes:** Implement deterministic **Poisson-Disk / Minimum-Radius Spacing Exclusion** and **Parent-Child Ecological Clustering** (`FoliageScatterEngine`) driven by Terrain splats, height/slope bounds, optional M34 erosion flowmaps, `WorldQueryServiceId = 9` normal & ground-albedo sampling (`GroundColorTintRGBA8`), and Spline road/junction/river exclusion corridors; add `FoliageEditor` Paint/Erase/DensityScale/ReSeed/SinglePlace brushes with `< 64 KB`/stroke cell-delta Undo and default-off M24 overlays (`FoliageCells`, `FoliageCollisionPool`, `GrassBendMap`).
3. **Wave 2 (`M35-C1`–`C2`, Phase `64.2`) — Hierarchical Tree Wind, Subsurface Foliage Shading, Dithered LOD & Octahedral Impostor Baker:** Implement `FoliageWindBend` `MaterialGraph` node & HLSL lowering (`< 64` DWORDs / `<= 7` sets, D3D12/Vulkan parity) supporting **3-tier Hierarchical Tree Wind** (trunk/branch/leaf weights from M32 `EngineWind` `b12`), grass bending from `BendSpheres` + `GrassBendMap`, **Terrain Ground-Color Root Blending**, and **Two-Sided Foliage Subsurface Backlight**; add **Dithered LOD Cross-Fade / Distance Scale-to-Zero Fade** + **Per-Species Shadow Policy** in `GPUIndirectCuller`; and add an automated **Octahedral Impostor Baker** (`Engine/Cooker/FoliageImpostorBaker.*`) outputting `.kitetex` BC7/BC5 atlases.
4. **Wave 3 (`M35-D1`–`D2`, Phase `64.3`) — Proximity Tree Colliders, Destructible Tree Swap, Headless Cooking & Closure:** Implement **`FoliagePhysicsPool`** mounting bounded Jolt `Capsule`/`Cylinder` trunk colliders (`30–50m` radius around cameras/vehicles/actors) + optional M31 NavMesh trunk obstacles; implement **`FellFoliageInstance`** (`Instance-to-Entity Swap` via `ScriptableEntity` ABI v5 masking cell instances and spawning Dynamic Physics Prefabs); implement headless **`FoliageCooker`** (`KTDC` `FOLI` + impostor `.kitetex` in `KTPK` v2), `AssetLinter` `F001`–`F004`, Strict VFS `KiteRuntime` validation, and `docs/reviews/M35_CLOSURE_REPORT.md`.

**Explicit Non-Goals:**
- Runtime plant growth / multi-season biological simulation belongs to higher-level game scripts atop `UpdateInstancedMask` / `FoliageSpeciesAsset`.
- Plugin DLLs (`Foliage*`) remain permanently prohibited from linking Engine, EnTT, Jolt, RHI, Renderer, or ImGui headers directly ([`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json)).

---

## 2. Atomic Checkpoint Schedule

### Wave 0 — GPU-Instanced Foliage Gateway, Persistent Grass Bend Map & `Plugins/Foliage` Scaffold (`M35-A0.1`..`M35-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M35-A0.1** | `C35-01` | `Engine/SceneData/` (`SceneExtension.hpp`, `SceneData.*`), `Engine/SceneRendering/` (`SceneExtraction.cpp`, `GPUIndirectCuller.*`), `Engine/Renderer/` (`RenderWorld.hpp`) | Add `ExtensionInstancedBatch` (`64B` `FoliageInstancePOD`) & `ExtensionFoliageBendStamp`, route instanced batches into `GPUIndirectCuller` (`space8`), maintain camera-centered `RG16_FLOAT` **Persistent Grass Bend Map** with spring-back decay, and report `"FoliageInstances"` to M24 `MemoryTelemetryRegistry`. |
| **M35-A0.2** | `C35-01`, `C35-02` | `Engine/PluginSDK/` (`PluginSDK.hpp`, `RuntimeHost.cpp`), `Engine/PluginServices/` (`PluginServices.cpp`) | Extend `SDK::ProceduralGeometryServiceId = 7` (`StructSize`-tiered) with `UpsertInstancedBatch`, `UpdateInstancedMask`, `DestroyInstancedBatch`, and `SetFoliageInteractionStamps` + owner teardown barriers; rebuild `KitePluginSDKPackage`. |
| **M35-A1.1** | `C35-03` | `scripts/architecture_rules.json`, `Engine/Asset/` (`FoliageSpeciesAsset.*`), `Plugins/Foliage/` (`Foliage.kiteplugin`, `CMakeLists.txt`, `Runtime/`, `Editor/`) | Register `Plugins/Foliage` (`FoliageRuntime` + `FoliageEditor` DLLs; optional Terrain/Spline integration via `PluginBusServiceId = 10`) in `architecture_rules.json`, add `.kitefoliage` `FoliageSpeciesAsset`, and implement `KTDC` `FOLI` `64m×64m` spatial cell container via `SDK::AssetIOServiceId = 11`. |
| **M35-A1.2** | `C35-01`..`C35-03` | `Tests/` (`Test_FoliageSDK.cpp`, `Tests/CMakeLists.txt`) | Add `KiteFoliageSDKTests` verifying `64B` `FoliageInstancePOD` lifecycle, `UpdateInstancedMask`, `GrassBendMap` decay/stamping, `GPUIndirectCuller` batch extraction, teardown barriers, and `check_architecture.py`. |

### Wave 1 — Ecological Scatter, Clustering, Ground-Color Sampling & Viewport Brushes (`M35-B1.1`..`M35-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M35-B1.1** | `C35-04` | `Plugins/Foliage/Runtime/` (`FoliageScatterEngine.*`, `FoliagePluginRuntime.cpp`) | Implement deterministic **Poisson-Disk / Minimum-Radius Exclusion** and **Parent-Child Ecological Clustering** querying `"kite.terrain.surface/v1"` & `"kite.spline.curve/v1"` via `PluginBusServiceId = 10` (plus `"world.terrain.modified"`/`"world.spline.modified"` subscriptions & `WorldQueryServiceId = 9`) for splats, height/slope bounds, M34 flowmaps, and road/river exclusion corridors. |
| **M35-B1.2** | `C35-05` | `Plugins/Foliage/Runtime/` (`FoliageScatterEngine.*`, `FoliageCellManager.*`) | Sample Terrain ground albedo (`GroundColorTintRGBA8`), parallelize `64m×64m` `FOLI` cell generation on `enkiTS`, and coordinate optional M34 chunk streaming residency (with clean resident fallback on M33 terrains). |
| **M35-B2.1** | `C35-06` | `Plugins/Foliage/Editor/` (`FoliageBrushes.*`, `FoliagePluginEditor.cpp`), `Engine/Renderer/` (`ViewportDebugDrawSettings.hpp`) | Implement `Paint`, `Erase`, `DensityScale`, `ReSeed`, `SpeciesFilter`, and `SinglePlace` brushes via `EditorViewportToolServiceId = 8`, `< 64 KB`/stroke cell-delta Undo, and default-off M24 overlays (`FoliageCells`, `FoliageCollisionPool`, `GrassBendMap`). |
| **M35-B2.2** | `C35-04`..`C35-06` | `Tests/` (`Test_FoliageScatter.cpp`, `Tests/CMakeLists.txt`) | Add `KiteFoliageScatterTests` verifying Poisson spacing invariants, parent-child clustering, spline exclusion masks, ground-color tint sampling, and cell-delta Undo/Redo. |

### Wave 2 — Hierarchical Tree Wind, Subsurface Shading, Dithered LOD & Octahedral Impostors (`M35-C1.1`..`M35-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M35-C1.1** | `C35-07` | `Engine/Asset/` (`BuiltinMaterialNodes.cpp`, `BuiltinMaterialLowerings.cpp`), `Engine/MaterialGraphCompiler/` | Add `FoliageWindBend` `MaterialGraph` node & HLSL lowering (`< 64` DWORDs / `<= 7` sets, D3D12 & Vulkan parity; aligned with [M36](../MILESTONE_36_MATERIAL_SYSTEM_2_0/PLAN.md) `VertexColor`/`InstanceRandom` schemas — adding those two canonical nodes if M35 executes before M36): **3-tier Hierarchical Tree Wind** (`R` trunk / `G` branch / `B` leaf via M32 `EngineWind` `b12`), grass bending from `BendSpheres` + `GrassBendMap`, **Ground-Color Root Blending**, and **Two-Sided Foliage Subsurface Backlight**. |
| **M35-C1.2** | `C35-08` | `Engine/SceneRendering/` (`GPUIndirectCuller.*`, `SceneExtraction.cpp`, `VisibilityBufferPass.cpp`) | Add screen-space **Dithered LOD Cross-Fade & Distance Scale-to-Zero Fade** plus **Per-Species Shadow Policy** (`Full` / `NearOnly` / `None`) inside `GPUIndirectCuller` / `SceneRendering`. |
| **M35-C2.1** | `C35-09` | `Engine/Cooker/` (`FoliageImpostorBaker.*`), `Plugins/Foliage/Editor/` (`FoliagePluginEditor.cpp`) | Implement automated **Octahedral Impostor Baker** generating `.kitetex` BC7/BC5 multi-view albedo, normal, and depth atlases for far tree LODs (`ImpostorLOD`) with Editor re-bake trigger. |
| **M35-C2.2** | `C35-07`..`C35-09` | `Tests/` (`Test_FoliageRendering.cpp`, `Tests/CMakeLists.txt`) | Add `KiteFoliageRenderingTests` verifying D3D12/Vulkan `FoliageWindBend` compilation (`< 64` DWORDs), 3-tier tree vs grass bending parity, dithered LOD/shadow policy culling, and Octahedral Impostor `.kitetex` roundtrip. |

### Wave 3 — Proximity Tree Colliders, Destructible Tree Swap, Headless Cooking & Closure (`M35-D1.1`..`M35-D2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M35-D1.1** | `C35-10` | `Plugins/Foliage/Runtime/` (`FoliagePhysicsPool.*`, `FoliagePluginRuntime.cpp`) | Implement **Proximity Physics Collider Pool** dynamically mounting/unmounting bounded Jolt `Capsule`/`Cylinder` trunk bodies (`SDK::PhysicsServiceId = 4`, `30–50m` radius around cameras/vehicles/actors) + optional M31 NavMesh trunk obstacles. |
| **M35-D1.2** | `C35-11` | `Engine/PluginSDK/`, `Engine/PluginServices/`, `Engine/Scene/` (`ScriptableEntity.*`), `Plugins/Foliage/Runtime/` | Implement **`FellFoliageInstance` (`Instance-to-Entity Swap`)** via `WorldQueryServiceId = 9` + `ScriptableEntity` ABI v5 masking the foliage cell instance (`UpdateInstancedMask`), freeing its pool collider, and spawning the species' Dynamic Physics Prefab Entity. |
| **M35-D2.1** | `C35-12` | `Engine/Cooker/` (`FoliageCooker.*`, `ProjectCooker.cpp`, `AssetLinter.cpp`), `Runtime/` | Implement headless **`FoliageCooker`** (`KTDC` `FOLI` spatial cells + `.kitetex` octahedral impostors into `DerivedCacheStore` & `KTPK` v2, zero `Cooker -> Scene/Plugins/*`), add `AssetLinter` `F001`–`F004`, and validate Strict VFS `KiteRuntime` loading. |
| **M35-D2.2** | `C35-01`..`C35-12` | `Tests/` (`Test_FoliagePhysicsAndInteraction.cpp`), `docs/reviews/M35_CLOSURE_REPORT.md` | Add `KiteFoliagePhysicsAndInteractionTests`, execute full Debug/Release regression (`KiteFoliageSDKTests`, `KiteFoliageScatterTests`, `KiteFoliageRenderingTests`, `KiteFoliagePhysicsAndInteractionTests`, `check_architecture.py`, `verify_runtime_export.py` across D3D12 & Vulkan), and archive `docs/reviews/M35_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C35-01`..`C35-12`)

| Req ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|
| `C35-01` | `ExtensionInstancedBatch` (`64B` `FoliageInstancePOD`) + `GPUIndirectCuller` (`space8`) + `RG16_FLOAT` Persistent Grass Bend Map + M24 `"FoliageInstances"` | `M35-A0.1`, `M35-A0.2` | §1.1, §4.1 | `FoliageSDKTests` | Verified |
| `C35-02` | `StructSize`-tiered `SDK::ProceduralGeometryServiceId = 7` (`UpsertInstancedBatch`, `UpdateInstancedMask`, `DestroyInstancedBatch`, `SetFoliageInteractionStamps`) | `M35-A0.2` | §1.1, §4.1 | `FoliageSDKTests`, `ArchitectureBoundaryChecks` | Verified |
| `C35-03` | SDK-native `Plugins/Foliage` (`kite.foliage -> kite.terrain, kite.spline`), `FoliageSpeciesAsset`, `KTDC` `FOLI` `64m×64m` spatial cells | `M35-A1.1`, `M35-A1.2` | §1.2, §4.1 | `FoliageSDKTests`, `ArchitectureBoundaryChecks` | Verified |
| `C35-04` | Deterministic Poisson-disk spacing exclusion & parent-child ecological clustering + Spline road/river exclusion corridors | `M35-B1.1`, `M35-B2.2` | §1.2, §4.2 | `FoliageScatterTests` | Verified |
| `C35-05` | Terrain ground-albedo sampling (`GroundColorTintRGBA8`), parallel `enkiTS` cell generation & optional M34 streaming coordination | `M35-B1.2`, `M35-B2.2` | §1.2, §4.2 | `FoliageScatterTests` | Verified |
| `C35-06` | `FoliageEditor` Paint/Erase/DensityScale/ReSeed/SinglePlace brushes, `< 64 KB` cell-delta Undo & M24 `FoliageCells`/`FoliageCollisionPool`/`GrassBendMap` | `M35-B2.1`, `M35-B2.2` | §1.2, §1.6, §4.2 | `FoliageScatterTests` | Verified |
| `C35-07` | `FoliageWindBend` (`3-tier Hierarchical Tree Wind`, `GrassBendMap` + `BendSpheres`, Ground-Color Root Blend, Two-Sided Subsurface, `< 64` DWORDs) | `M35-C1.1`, `M35-C2.2` | §1.3, §4.3 | `FoliageRenderingTests` | Verified |
| `C35-08` | Screen-space Dithered LOD Cross-Fade, Distance Scale-to-Zero Fade & Per-Species Shadow Policy (`Full` / `NearOnly` / `None`) | `M35-C1.2`, `M35-C2.2` | §1.4, §4.3 | `FoliageRenderingTests` | Verified |
| `C35-09` | Automated Octahedral Impostor Baker generating `.kitetex` BC7/BC5 albedo/normal/depth atlases for far tree LODs | `M35-C2.1`, `M35-C2.2` | §1.4, §4.3 | `FoliageRenderingTests` | Verified |
| `C35-10` | `FoliagePhysicsPool` dynamic proximity Jolt `Capsule`/`Cylinder` trunk colliders (`30–50m` pool) + optional M31 NavMesh obstacles | `M35-D1.1`, `M35-D2.2` | §1.5, §4.4 | `FoliagePhysicsAndInteractionTests` | Verified |
| `C35-11` | `FellFoliageInstance` (`Instance-to-Entity Swap` via `ScriptableEntity` ABI v5 masking instance & spawning Dynamic Prefab) | `M35-D1.2`, `M35-D2.2` | §1.5, §4.4 | `FoliagePhysicsAndInteractionTests` | Verified |
| `C35-12` | Headless `FoliageCooker` (`KTDC` `FOLI` + `.kitetex` impostors in `KTPK` v2), `AssetLinter` `F001`–`F004`, Strict VFS Runtime | `M35-D2.1`, `M35-D2.2` | §1.6, §4.4 | `FoliagePhysicsAndInteractionTests`, `ArchitectureBoundaryChecks` | Verified |

---

## 4. Watchdog Verification Commands (Debug & Release)

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug -j 8 --target KiteEditor KitePluginSDKPackage KiteFoliageSDKTests KiteFoliageScatterTests KiteFoliageRenderingTests KiteFoliagePhysicsAndInteractionTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release -j 8 --target KiteEditor KitePluginSDKPackage KiteFoliageSDKTests KiteFoliageScatterTests KiteFoliageRenderingTests KiteFoliagePhysicsAndInteractionTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug -L cpu -j 8 --output-on-failure -R "FoliageSDKTests|FoliageScatterTests|FoliageRenderingTests|FoliagePhysicsAndInteractionTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug -L gpu -j 1 --output-on-failure -V -R "FoliageSDKTests|FoliageRenderingTests"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release -L cpu -j 8 --output-on-failure -R "FoliageSDKTests|FoliageScatterTests|FoliageRenderingTests|FoliagePhysicsAndInteractionTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release -L gpu -j 1 --output-on-failure -V -R "FoliageSDKTests|FoliageRenderingTests"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m35-export-verify --configuration Release
```
