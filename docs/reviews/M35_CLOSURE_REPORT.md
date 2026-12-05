# Milestone 35 Closure Report — Production Foliage & Vegetation Ecosystem (`Plugins/Foliage`)

**Branch:** `feat/m33-terrain-spline`  
**Phase:** `64.0`–`64.3` (`4` Release Waves / `8` Batches / `16` Atomic Checkpoints `M35-A0.1`..`M35-D2.2`)  
**Status:** **Completed & Verified** (`C35-01`..`C35-12`; interactive Editor GUI visual inspection explicitly marked `NOT RUN`)  
**Specification:** [`PLAN.md`](../milestones/MILESTONE_35_FOLIAGE_AND_VEGETATION/PLAN.md) · [`ARCHITECTURE.md`](../milestones/MILESTONE_35_FOLIAGE_AND_VEGETATION/ARCHITECTURE.md)

---

## 1. Checkpoint Commit Summary (16 Atomic Checkpoints)

| # | Checkpoint | Commit SHA | Summary |
|---:|---|---|---|
| 1 | `M35-A0.1` | `36cb17fb` | Added `ExtensionInstancedBatch` (`64B` `FoliageInstancePOD`), `PersistentGrassBendMap` (`RG16_FLOAT` rolling texture with spring-back decay), `space8` foliage stream in `GPUIndirectCuller`, and M24 `"FoliageInstances"` telemetry. |
| 2 | `M35-A0.2` | `e6b45358` | Extended `SDK::ProceduralGeometryServiceId = 7` (`StructSize`-tiered) with `UpsertInstancedBatch`, `UpdateInstancedMask`, `DestroyInstancedBatch`, `SetFoliageInteractionStamps`, and owner teardown barriers. |
| 3 | `M35-A1.1` | `d70d24b6` | Scaffolded SDK-native `Plugins/Foliage` (`FoliageRuntime` & `FoliageEditor` DLLs in `scripts/architecture_rules.json`), `.kitefoliage` `FoliageSpeciesAsset`, and `KTDC FOLI` `64m×64m` spatial cell container via `SDK::AssetIOServiceId = 11`. |
| 4 | `M35-A1.2` | `2fa5308d` | Added `KiteFoliageSDKTests` (CPU & GPU suites verifying `64B` `FoliageInstancePOD` lifecycle, `UpdateInstancedMask`, `GrassBendMap`, `GPUIndirectCuller` compute culling, and teardown barriers). |
| 5 | `M35-B1.1` | `349b1d40` | Implemented deterministic Poisson-disk spacing exclusion & parent-child ecological clustering (`FoliageScatterEngine`) querying Terrain/Spline via `PluginBusServiceId = 10`, flowmaps, and live modification subscriptions. |
| 6 | `M35-B1.2` | `a4cc00d8` | Added parallel `enkiTS` cell generation via `SubmitJob`, Terrain ground-albedo sampling (`GroundColorTintRGBA8`), and `FoliageCellManager` `VfsIndex` streaming residency hysteresis. |
| 7 | `M35-B2.1` | `a879d6de` | Implemented `FoliageEditor` `Paint`, `Erase`, `DensityScale`, `ReSeed`, `SpeciesFilter`, and `SinglePlace` brushes with `< 64 KB` cell-delta Undo/Redo and default-off `FoliageCells`, `FoliageCollisionPool`, and `GrassBendMap` debug channels. |
| 8 | `M35-B2.2` | `a3b826ad` | Added `KiteFoliageScatterTests` covering Poisson invariants, parent-child clustering, spline exclusion corridors, async streaming, and editor brush Undo/Redo. |
| 9 | `M35-C1.1` | `e8c9f58d` | Added `FoliageWindBend` `MaterialGraph` node & HLSL lowering (`< 64` DWORDs / `<= 7` sets) supporting 3-tier Hierarchical Tree Wind from M32 `EngineWind` `b12`, grass bending, ground-color root blend, and subsurface backlight. |
| 10 | `M35-C1.2` | `c8ecfba1` | Implemented screen-space Dithered LOD Cross-Fade, Distance Scale-to-Zero fade (`FoliageFadeMath.hpp` / `FoliageFadeCommon.hlsli`), and per-species `ShadowPolicy` (`Full` / `NearOnly` / `None`) in `GPUIndirectCuller`. |
| 11 | `M35-C2.1` | `f26bd0df` | Implemented pure-CPU headless `FoliageImpostorBaker` generating `8×8` octahedral BC7/BC5 `.kitetex` albedo, normal, and linear-depth atlases with Editor re-bake trigger (zero `RHIDevice::Init`). |
| 12 | `M35-C2.2` | `54f3260f` | Added `KiteFoliageRenderingTests` (CPU & GPU D3D12 DXIL + Vulkan 1.3 SPIR-V parity for wind lowering, LOD cross-fade, `ShadowPolicy`, and `.kitetex` octahedral impostors). |
| 13 | `M35-D1.1` | `435bb457` | Extended `SDK::PhysicsService` with `CreateStaticPrimitiveBody` and implemented `FoliagePhysicsPool` (`30–50m` bounded Jolt `Cylinder`/`Capsule` trunk colliders + optional M31 NavMesh cylinder obstacles). |
| 14 | `M35-D1.2` | `eca8d642` | Extended `SDK::WorldQueryService` and `ScriptableEntity` ABI v5 with `FellFoliageInstance` masking `VisibilityBitmask`/`UpdateInstancedMask`, releasing pool colliders, invalidating nav bounds, and reporting `DynamicPrefabPath` / `MissingPrefabWarning`. |
| 15 | `M35-D2.1` | `985659cf` | Implemented pure-CPU headless `FoliageCooker`, `CookGraphBuilder` & `ProjectCooker` `.kitefoliage`/`.kitefoliagecells` store-only `KTPK` v2 + `DerivedCacheStore` (`"FOLI"`) wiring, and `AssetLinter` `F001`–`F004`. |
| 16 | `M35-D2.2` | `7afd0a62` + Closure commit | Added `KiteFoliagePhysicsAndInteractionTests`, decoupled `.kitefoliagecells` derived cooking from `CookPhysicsShapes`, executed full Debug & Release §4 verification, and archived M35 closure docs. |

---

## 2. Canonical Requirement Traceability (`C35-01`..`C35-12`)

| Req ID | Verification Evidence | Result |
|---|---|---|
| `C35-01` | `FoliageSDKTests` + `FoliageSDKTests_GPU` (`64B` `FoliageInstancePOD`, `GPUIndirectCuller` `space8`, `RG16_FLOAT` `GrassBendMap`, `"FoliageInstances"` gauge) | **PASS** |
| `C35-02` | `FoliageSDKTests` + `ArchitectureBoundaryChecks` (`SDK::ProceduralGeometryServiceId = 7` `StructSize`-tiered instancing & stamp APIs + teardown barriers) | **PASS** |
| `C35-03` | `FoliageSDKTests` + `ArchitectureBoundaryChecks` (`Plugins/Foliage` SDK isolation, `.kitefoliage` `FoliageSpeciesAsset`, `KTDC FOLI` `64m×64m` cells via `AssetIOServiceId = 11`) | **PASS** |
| `C35-04` | `FoliageScatterTests` (Deterministic Poisson-disk exclusion, parent-child clustering, Terrain/Spline `PluginBus` queries & exclusion corridors) | **PASS** |
| `C35-05` | `FoliageScatterTests` (`GroundColorTintRGBA8` sampling, parallel `enkiTS` `SubmitJob` cell generation, hysteresis `VfsIndex` streaming residency) | **PASS** |
| `C35-06` | `FoliageScatterTests` (`FoliageEditor` brushes, `< 64 KB` cell-delta `SceneTransactionHistory` Undo/Redo, default-off M24 foliage debug channels) | **PASS** (Interactive Editor GUI visual inspection: `NOT RUN`) |
| `C35-07` | `FoliageRenderingTests` + `FoliageRenderingTests_GPU` (`FoliageWindBend` `< 64` DWORDs / `<= 7` sets, 3-tier tree wind, grass bend, root blend, subsurface, DXIL & SPIR-V) | **PASS** |
| `C35-08` | `FoliageRenderingTests` + `FoliageRenderingTests_GPU` (Dithered LOD cross-fade, scale-to-zero culling, `ShadowPolicy` `Full`/`NearOnly`/`None` filtering) | **PASS** |
| `C35-09` | `FoliageRenderingTests` (`8×8` octahedral BC7/BC5 `.kitetex` albedo/normal/depth atlases compiled headless without `RHIDevice::Init`) | **PASS** |
| `C35-10` | `FoliagePhysicsAndInteractionTests` (Bounded `FoliagePhysicsPool` Jolt raycast verification, observer movement recycling, saturation reporting, M31 NavMesh trunk obstacles) | **PASS** |
| `C35-11` | `FoliagePhysicsAndInteractionTests` (`ScriptableEntity::FellFoliageInstance` masking `VisibilityBitmask`, instant Jolt collider release, `DynamicPrefabPath` & `MissingPrefabWarning`) | **PASS** |
| `C35-12` | `FoliagePhysicsAndInteractionTests` + `ArchitectureBoundaryChecks` + `verify_runtime_export.py` (Headless `FoliageCooker`, `AssetLinter` `F001`–`F004`, store-only `.kitefoliagecells` `KTPK` v2 & `DerivedCache` `"FOLI"`) | **PASS** |

---

## 3. Observed Verification Runs (After Final Code & Test Edits)

Every multi-second build, CTest, architecture audit, and export verification command was wrapped with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`.

1. **Architecture Boundary Audit:**
   - Command: `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .`
   - Result: **`KITE_ARCH_CHECK PASS`** (`Files scanned: 942; CMake files: 36` in `4.09s`).
2. **Debug Build Sweep (`-j 8`):**
   - Command: `cmake --build build --config Debug -j 8 --target KiteEditor KiteRuntime KitePluginSDKPackage KiteFoliageSDKTests KiteFoliageScatterTests KiteFoliageRenderingTests KiteFoliagePhysicsAndInteractionTests`
   - Result: **PASS** (`0` errors, `389/389` build steps in `20.38s`).
3. **Debug CPU CTest (`-L cpu -j 8`):**
   - Command: `ctest --test-dir build -C Debug -L cpu -j 8 --output-on-failure -R "FoliageSDKTests|FoliageScatterTests|FoliageRenderingTests|FoliagePhysicsAndInteractionTests|ArchitectureBoundaryChecks"`
   - Result: **`5/5` PASSED (`100%`)** in `67.46s` real:
     - `FoliageSDKTests`: Passed (`0.14s`)
     - `FoliageScatterTests`: Passed (`0.30s`)
     - `FoliagePhysicsAndInteractionTests`: Passed (`0.41s`)
     - `ArchitectureBoundaryChecks`: Passed (`4.21s`)
     - `FoliageRenderingTests`: Passed (`67.45s`)
4. **Debug GPU CTest (`-L gpu -j 1 -V`):**
   - Command: `ctest --test-dir build -C Debug -L gpu -j 1 --output-on-failure -V -R "FoliageSDKTests|FoliageRenderingTests"`
   - Result: **`2/2` PASSED (`100%`)** in `40.31s` real on NVIDIA GeForce RTX 3070 (`FoliageSDKTests_GPU` `3.89s`, `FoliageRenderingTests_GPU` `36.41s` — Direct3D 12 DXIL & Vulkan 1.3 SPIR-V).
5. **Release Build Sweep (`-j 8`):**
   - Command: `cmake --build build --config Release -j 8 --target KiteEditor KiteRuntime KitePluginSDKPackage KiteFoliageSDKTests KiteFoliageScatterTests KiteFoliageRenderingTests KiteFoliagePhysicsAndInteractionTests`
   - Result: **PASS** (`0` errors, `715/715` build steps in `477.84s`).
6. **Release CPU CTest (`-L cpu -j 8`):**
   - Command: `ctest --test-dir build -C Release -L cpu -j 8 --output-on-failure -R "FoliageSDKTests|FoliageScatterTests|FoliageRenderingTests|FoliagePhysicsAndInteractionTests|ArchitectureBoundaryChecks"`
   - Result: **`5/5` PASSED (`100%`)** in `82.73s` real:
     - `FoliageSDKTests`: Passed (`0.16s`)
     - `FoliageScatterTests`: Passed (`0.24s`)
     - `FoliagePhysicsAndInteractionTests`: Passed (`0.33s`)
     - `ArchitectureBoundaryChecks`: Passed (`7.77s`)
     - `FoliageRenderingTests`: Passed (`82.70s`)
7. **Release GPU CTest (`-L gpu -j 1 -V`):**
   - Command: `ctest --test-dir build -C Release -L gpu -j 1 --output-on-failure -V -R "FoliageSDKTests|FoliageRenderingTests"`
   - Result: **`2/2` PASSED (`100%`)** in `41.06s` real on NVIDIA GeForce RTX 3070 (`FoliageSDKTests_GPU` `3.61s`, `FoliageRenderingTests_GPU` `37.43s` — Direct3D 12 DXIL & Vulkan 1.3 SPIR-V).
8. **Release Runtime Export & Packaged Pre-Flight (`verify_runtime_export.py`):**
   - Command: `python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m35-export-verify --configuration Release`
   - Result: **PASS** (`1604.61s` — `empty-export`, `vehicle-export`, `spline-export`, `terrain-export`, `project-export`, DX12 & Vulkan packaged pre-flight, imports check, and `missing-package` negative checks all passed).
9. **Interactive Editor GUI Visual Verification:** **`NOT RUN`** (headless automated test and export verification environment).
