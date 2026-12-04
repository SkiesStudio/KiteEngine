# Milestone 33 — Production World Authoring: SDK-Native Terrain & Spline Ecosystem Plan

**Status:** Proposed — scheduled **post-M26, post-M30 Performance Rollout, and post-M31 Navigation** in Era 5; execution starts only when explicitly released.  
**Execution Structure:** **4 Release Waves / 8 Batches (`M33-A0`..`M33-D2`) / 16 Atomic Checkpoints (`M33-A0.1` → `M33-D2.2`)** across Phases `62.0`–`62.3`, covering **12 canonical requirements (`C33-01`..`C33-12`)**.  
**Baseline:** Post-M24/M25/M26/M27/M28/M30/M31 codebase (`Kite::Engine` dual-mode bundle, `MemoryTelemetryRegistry`, SoA Batch `PluginServices` + `StructSize`-tiered C-ABI, `SceneTransactionHistory`, M26 `MaterialGraph` bindless compute/WPO, M27 `PhysicsShapeCache`/`KTDC` `PHYS`/`SurfaceTagRegistry`/`SDK::PhysicsServiceId = 4`, M31 `SDK::NavigationServiceId = 5` `RegisterWalkableGeometryProvider`, and foundation `Plugins/Spline` & `Plugins/Terrain` DLLs).  
**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).  
**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary, Release Waves & Non-Goals

1. **Wave 0 (`M33-A0`–`A1`, Phase `62.0`) — World-Authoring SDK Gateways (`ProceduralGeometry`, `HeightField`/`Mesh` Physics & Viewport Tools):** Extend `SceneData::SceneExtension` (`ExtractProceduralMeshes`) + [`SceneExtraction.cpp`](../../../Engine/SceneRendering/src/SceneExtraction.cpp) to resolve plugin-owned procedural meshes/textures into `RenderWorld::Meshes` (registered with `MemoryTelemetryRegistry`), add `PhysicsShapeKind::HeightField = 8` (`JPH::HeightFieldShapeSettings` + holes + per-quad `SurfaceTagId`) + static mesh colliders onto `StructSize`-tiered `SDK::PhysicsServiceId = 4`, introduce `SDK::ProceduralGeometryServiceId = 7` and `SDK::EditorViewportToolServiceId = 8` (viewport raycasts, gizmos, brush reticle, `PushPluginUndoCommand` via `SceneTransactionHistory::PushCustomCommand`), and validate owner-scoped DLL teardown barriers.
2. **Wave 1 (`M33-B1`–`B2`, Phase `62.1`) — Production `Plugins/Spline` (`SplineRuntime` + `SplineEditor`):** Upgrade `NativeSpline` to `spline-native-v2` (with v1 backward compatibility) supporting `Linear`, `CatmullRom`, `CubicBezier`, and `Hermite` splines, open/closed loops, per-point width/roll/surface tags, parallel-transport frames, and narrow C-ABI curve exports (`kite_spline_sample_at_distance`, `kite_spline_closest_point`, `kite_spline_get_bounds`, `kite_spline_for_each_in_scene`); implement adaptive road/track mesh extrusion via `ProceduralGeometryServiceId = 7`, static `MeshShape` colliders via `PhysicsServiceId = 4`, viewport point/tangent gizmos + Undo/Redo via `EditorViewportToolServiceId = 8`, and M31 `RegisterWalkableGeometryProvider` (`NavAreaId::Road`).
3. **Wave 2 (`M33-C1`–`C2`, Phase `62.2`) — Production `Plugins/Terrain` (Chunked `KTDC` `TERR`, LOD, PBR Splatmap & `HeightField`):** Connect [`TerrainAsset`](../../../Engine/Asset/include/Kite/TerrainAsset.hpp) to binary chunked `KTDC` `TERR` (`META`/`CHKH`/`HOLE`/`SPLA`, LZ4 via `Core::Compression`) with lightweight `< 2 KB` `.kitescene` ECS payloads (auto-migrating `terrain-native-v1`); implement chunked LOD `0..3` mesh generation with crack-free boundary skirts, `TerrainSplatBlend` `MaterialGraph` node & HLSL lowering (`< 64` DWORDs / `<= 7` sets, D3D12/Vulkan parity), per-chunk Jolt `HeightFieldShape` colliders with hole masks & per-quad `SurfaceTagId`s, and chunk-culled M31 `WalkableGeometryProvider` updates.
4. **Wave 3 (`M33-D1`–`D2`, Phase `62.3`) — Viewport Sculpting Brushes, Spline-to-Terrain Carving, Cooking & Closure:** Implement `RaiseLower`, `Smooth`, `Flatten`, `Ramp`, `PaintLayer`, and `PaintHoles` brushes with falloff rings, per-frame dirty-chunk rebuild budgets (`< 2 ms`/dab), and `< 64 KB`/stroke chunk-delta Undo/Redo; implement atomic **Spline-to-Terrain Carving** across the native `kite.terrain -> kite.spline` DLL dependency (deforming height chunks, banking, painting Road splats, updating Jolt `SurfaceTagId` quads, invalidating M31 NavMesh tiles); implement headless `TerrainCooker`/`SplineCooker` (`KTDC` `TERR` + `PHYS` pre-cook into `DerivedCacheStore` & `KTPK` v2), `AssetLinter` `T001`–`T004`, Strict VFS `KiteRuntime` validation, and `docs/reviews/M33_CLOSURE_REPORT.md`.

**Explicit Non-Goals:**
- Arbitrary 3D voxel terrains, overhangs, and caves remain out of scope (Terrain uses 2.5D heightfields with quad hole masks).
- Runtime hardware tessellation / GPU displacement clipmaps outside chunked LOD meshes remain out of scope.
- Procedural foliage / instanced grass scatter systems belong to a future Foliage plugin built atop Terrain & Spline SDK surfaces.
- Plugin DLLs (`Spline*`, `Terrain*`) remain permanently prohibited from linking Engine, EnTT, Jolt, RHI, Renderer, or ImGui headers directly ([`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json)).

---

## 2. Atomic Checkpoint Schedule

### Wave 0 — World-Authoring SDK Gateways (`M33-A0.1`..`M33-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M33-A0.1** | `C33-01` | `Engine/SceneData/` (`SceneExtension.hpp`, `SceneData.*`), `Engine/Renderer/` (`RenderWorld.hpp`), `Engine/SceneRendering/` (`SceneExtraction.cpp`) | Add POD `ExtensionProceduralMesh` / `ExtensionProceduralTexture` descriptors + `SceneExtension::ExtractProceduralMeshes` and revision-cached `RHIMesh` / `RHITexture` resolution inside `SceneExtraction.cpp` feeding `RenderWorld::Meshes` + M24 `MemoryTelemetryRegistry` (`"ProceduralPluginGeometry"`). |
| **M33-A0.2** | `C33-01`, `C33-02` | `Engine/PluginSDK/` (`PluginSDK.hpp`, `RuntimeHost.cpp`), `Engine/PluginServices/` (`PluginServices.cpp`) | Define `SDK::ProceduralGeometryServiceId = 7` (`SDK::Version == 1`, `ProceduralVertexPOD`), implement owner/thread/scene-validated proxy & texture CRUD + teardown barriers in `PluginServices`, and rebuild `KitePluginSDKPackage`. |
| **M33-A1.1** | `C33-03` | `Engine/Physics/` (`PhysicsShapeCache.*`, `PhysicsScene.*`), `Engine/PluginSDK/`, `Engine/PluginServices/` | Add `PhysicsShapeKind::HeightField = 8` (`JPH::HeightFieldShapeSettings` + `cNoCollisionValue` holes + per-quad `SurfaceTagId`) + plugin-owned static `HeightField`/`Mesh` body helpers, and expose them via `StructSize`-tiered `SDK::PhysicsServiceId = 4` extensions. |
| **M33-A1.2** | `C33-01`..`C33-03` | `Engine/Scene/` (`SceneTransactionHistory.*`), `Engine/PluginSDK/`, `Engine/PluginServices/`, `Editor/src/Services/`, `Tests/` | Add `SceneTransactionHistory::PushCustomCommand` and `SDK::EditorViewportToolServiceId = 8` (raycast, gizmos, brush ring, rich Inspector widgets, `PushPluginUndoCommand`); add `KiteWorldAuthoringSDKTests` verifying GPU proxy lifecycle, Jolt `HeightField` raycast/surface tags, teardown barriers, and `check_architecture.py`. |

### Wave 1 — Production `Plugins/Spline` (`M33-B1.1`..`M33-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M33-B1.1** | `C33-04` | `Plugins/Spline/Runtime/` (`NativeSpline.hpp`, `SplineCurve.*`, `SplinePluginRuntime.cpp`) | Upgrade `NativeSpline` to `spline-native-v2` (retaining `"spline-native-v1"` reader) with `Linear`/`CatmullRom`/`CubicBezier`/`Hermite`, closed loops, per-point width/roll/`SurfaceTag`, arc-length LUT, parallel-transport frames, and narrow C-ABI exports (`kite_spline_sample_at_distance`, `kite_spline_closest_point`, `kite_spline_get_bounds`, `kite_spline_for_each_in_scene`). |
| **M33-B1.2** | `C33-05` | `Plugins/Spline/Runtime/` (`SplineExtruder.*`, `SplinePluginRuntime.cpp`) | Implement adaptive curvature road/track/curb mesh extruder submitting LOD strips & material slots through `SDK::ProceduralGeometryServiceId = 7` and static `MeshShape` colliders through `SDK::PhysicsServiceId = 4`. |
| **M33-B2.1** | `C33-06` | `Plugins/Spline/Runtime/` (`SplinePluginRuntime.cpp`), `Plugins/Spline/Editor/` (`SplinePluginEditor.cpp`) | Wire `SplineRuntime` to M31 `SDK::NavigationServiceId = 5` (`RegisterWalkableGeometryProvider` emitting `NavAreaId::Road`) and implement `SplineEditor` viewport point/tangent/roll gizmos, Shift-click append/split, and Undo/Redo via `SDK::EditorViewportToolServiceId = 8`. |
| **M33-B2.2** | `C33-04`..`C33-06` | `Tests/` (`Test_SplinePlugin.cpp`), `Tests/CMakeLists.txt` | Add `KiteSplinePluginTests` verifying v1->v2 migration, arc-length/banking math, extruded mesh & `MeshShape` collision parity, C-ABI curve exports, M31 `Road` nav export, and clean DLL unload. |

### Wave 2 — Production `Plugins/Terrain` (`M33-C1.1`..`M33-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M33-C1.1** | `C33-07` | `Engine/Asset/` (`TerrainAsset.*`), `Plugins/Terrain/Runtime/` (`NativeTerrain.hpp`, `TerrainContainer.*`, `TerrainPluginRuntime.cpp`) | Extend `TerrainAsset` and implement binary chunked `KTDC` `TERR` (`META`/`CHKH`/`HOLE`/`SPLA`, LZ4 via `Core::Compression`) + lightweight `< 2 KB` `terrain-native-v2` ECS payload (auto-migrating `"terrain-native-v1"`). |
| **M33-C1.2** | `C33-08` | `Engine/Asset/` (`BuiltinMaterialNodes.cpp`, `BuiltinMaterialLowerings.cpp`), `Engine/MaterialGraphCompiler/`, `Plugins/Terrain/Runtime/` (`TerrainMeshBuilder.*`) | Implement chunked LOD `0..3` heightfield meshing with crack-free boundary skirts & hole omission via `SDK::ProceduralGeometryServiceId = 7` + procedural splatmap textures; add `TerrainSplatBlend` `MaterialGraph` node/lowering (`< 64` DWORDs / `<= 7` sets, D3D12 & Vulkan parity). |
| **M33-C2.1** | `C33-09` | `Plugins/Terrain/Runtime/` (`TerrainPhysics.*`, `TerrainPluginRuntime.cpp`) | Create/update per-chunk Jolt `HeightFieldShape` colliders via `SDK::PhysicsServiceId = 4` (holes via `cNoCollisionValue` + per-quad dominant-layer `SurfaceTagId`) and upgrade M31 `RegisterWalkableGeometryProvider` to chunked culling & dirty-bounds invalidation. |
| **M33-C2.2** | `C33-07`..`C33-09` | `Tests/` (`Test_TerrainPlugin.cpp`), `Tests/CMakeLists.txt` | Add `KiteTerrainPluginTests` verifying `KTDC` `TERR` roundtrip, v1->v2 migration, skirt/LOD continuity, D3D12/Vulkan splat material compilation, per-quad `HeightField` `SurfaceTagId` raycasts, and M31 chunked nav extraction. |

### Wave 3 — Sculpting Brushes, Spline Carving, Cooking & Closure (`M33-D1.1`..`M33-D2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M33-D1.1** | `C33-10` | `Plugins/Terrain/Editor/` (`TerrainBrushes.*`, `TerrainPluginEditor.cpp`) | Implement `RaiseLower`, `Smooth`, `Flatten`, `Ramp`, `PaintLayer` (sum-to-1 normalization), and `PaintHoles` brushes with viewport reticle (`DrawBrushDecalRing`), budgeted dirty-chunk updates (`< 2 ms`/dab), and `< 64 KB`/stroke chunk-delta Undo/Redo via `PushPluginUndoCommand`. |
| **M33-D1.2** | `C33-11` | `Plugins/Terrain/Runtime/` (`TerrainSplineCarver.*`), `Plugins/Terrain/Editor/` | Implement Spline-to-Terrain carving across `kite.terrain -> kite.spline` C-ABI curve exports (height + `RollDeg` banking + embankment falloff + Road splat paint + `HeightField` `SurfaceTagId` update + M31 NavMesh dirty-bounds invalidation) in a single atomic Undo/Redo transaction. |
| **M33-D2.1** | `C33-12` | `Engine/Cooker/` (`TerrainCooker.*`, `SplineCooker.*`, `ProjectCooker.cpp`, `AssetLinter.cpp`), `Runtime/` | Implement headless `TerrainCooker` / `SplineCooker` (`KTDC` `TERR` + pre-cooked `KTDC` `PHYS` shapes into `DerivedCacheStore` & `KTPK` v2, zero `Cooker -> Scene/Terrain/Spline`), add `AssetLinter` `T001`–`T004`, and validate Strict VFS `KiteRuntime` loading. |
| **M33-D2.2** | `C33-01`..`C33-12` | `Tests/`, `docs/reviews/M33_CLOSURE_REPORT.md` | Execute full Debug/Release regression (`KiteWorldAuthoringSDKTests`, `KiteSplinePluginTests`, `KiteTerrainPluginTests`, `KitePluginBatchTests`, `check_architecture.py`, `verify_runtime_export.py` across D3D12 & Vulkan) and archive `docs/reviews/M33_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C33-01`..`C33-12`)

| Req ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|
| `C33-01` | `SceneExtension::ExtractProceduralMeshes` + `SceneExtraction` proxy resolution + M24 `"ProceduralPluginGeometry"` telemetry | `M33-A0.1`, `M33-A0.2` | §1.1, §4.1 | `WorldAuthoringSDKTests` | Pending |
| `C33-02` | `SDK::ProceduralGeometryServiceId = 7` (mesh/texture CRUD, material overrides, owner teardown barriers) | `M33-A0.2` | §1.1, §4.1 | `WorldAuthoringSDKTests`, `ArchitectureBoundaryChecks` | Pending |
| `C33-03` | `PhysicsShapeKind::HeightField = 8` + `StructSize`-tiered static collider `PhysicsService` + `SDK::EditorViewportToolServiceId = 8` + `PushCustomCommand` | `M33-A1.1`, `M33-A1.2` | §1.2, §1.3, §4.1 | `WorldAuthoringSDKTests`, `PluginBatchPerformanceTests` | Pending |
| `C33-04` | `NativeSpline` `spline-native-v2` (Catmull-Rom/Bézier/Hermite, banking, arc-length LUT) + C-ABI curve exports | `M33-B1.1` | §4.2 | `SplinePluginTests` | Pending |
| `C33-05` | Adaptive spline road/track extrusion (`ProceduralGeometryServiceId = 7`) + static `MeshShape` colliders (`PhysicsServiceId = 4`) | `M33-B1.2` | §4.2 | `SplinePluginTests` | Pending |
| `C33-06` | `SplineEditor` viewport gizmos + Undo/Redo + M31 `RegisterWalkableGeometryProvider` (`NavAreaId::Road`) | `M33-B2.1`, `M33-B2.2` | §1.5, §4.2 | `SplinePluginTests` | Pending |
| `C33-07` | `TerrainAsset` + binary chunked `KTDC` `TERR` (`META`/`CHKH`/`HOLE`/`SPLA`) + `< 2 KB` scene component + v1 migration | `M33-C1.1` | §1.4, §4.3 | `TerrainPluginTests` | Pending |
| `C33-08` | Chunked LOD `0..3` meshing with skirts/holes + `TerrainSplatBlend` `MaterialGraph` node (`< 64` DWORDs, D3D12/Vulkan parity) | `M33-C1.2` | §4.3 | `TerrainPluginTests` | Pending |
| `C33-09` | Per-chunk Jolt `HeightFieldShape` (holes + per-quad `SurfaceTagId`) + chunked M31 `WalkableGeometryProvider` | `M33-C2.1`, `M33-C2.2` | §1.2, §4.3 | `TerrainPluginTests` | Pending |
| `C33-10` | Viewport sculpting brushes (`RaiseLower`/`Smooth`/`Flatten`/`Ramp`/`PaintLayer`/`PaintHoles`), reticle, `< 64 KB` chunk-delta Undo | `M33-D1.1` | §1.3, §4.4 | `TerrainPluginTests` | Pending |
| `C33-11` | Atomic Spline-to-Terrain carving (`kite.terrain -> kite.spline` C-ABI, Road splat paint, Jolt & M31 dirty-tile sync) | `M33-D1.2` | §1.5, §4.4 | `TerrainPluginTests`, `SplinePluginTests` | Pending |
| `C33-12` | Headless `TerrainCooker`/`SplineCooker` (`KTDC` `TERR` + `PHYS` in `KTPK` v2), `AssetLinter` `T001`–`T004`, Strict VFS Runtime | `M33-D2.1`, `M33-D2.2` | §1.4, §4.4 | `TerrainPluginTests`, `ArchitectureBoundaryChecks` | Pending |

---

## 4. Watchdog Verification Commands (Debug & Release)

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug --target KiteEditor KitePluginSDKPackage KiteWorldAuthoringSDKTests KiteSplinePluginTests KiteTerrainPluginTests KitePluginBatchTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release --target KiteEditor KitePluginSDKPackage KiteWorldAuthoringSDKTests KiteSplinePluginTests KiteTerrainPluginTests KitePluginBatchTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug --output-on-failure -R "WorldAuthoringSDKTests|SplinePluginTests|TerrainPluginTests|PluginBatchPerformanceTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release --output-on-failure -R "WorldAuthoringSDKTests|SplinePluginTests|TerrainPluginTests|PluginBatchPerformanceTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m33-export-verify --configuration Release
```
