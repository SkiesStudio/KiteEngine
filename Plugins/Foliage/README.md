# KiteEngine Foliage Plugin (`kite.foliage` — Foliage 2.0, `v2.0.0`)

Pure SDK-isolated plugin providing layered non-destructive foliage persistence, multi-surface authoring brushes, zero-disk camera-ring procedural grass streaming, LWC async cell streaming, `O(1)` spatial trunk physics, GPU indirect instancing with compute grass bend trails, and GPU octahedral impostors.

## Modules

### Runtime (`FoliageRuntime`)
- **Native Persistence & DSL (`FoliageContainer.cpp`, `FoliagePersistence.cpp`, `FoliageVolumeDsl.cpp`)**:
  - `foliage-native-v2` dynamic scene extension payload serializing full `SpeciesPalette` descriptors (LOD0..3 meshes & distances, 8 splat weights, noise clumping, canopy radius, shade tolerance, trunk collider, nav obstacle, felling prefab, shadow & fade/impostor settings) and sparse per-cell `Overrides`.
  - Backward-compatible `KTDC FOLI` v2 container (`META` + `CELL` mandatory + `SPEC` + `OVRD` optional `SectionFlags=0`), preserving M35 cooker validation and Strict VFS `INDX` range loading.
  - Non-destructive merge (`MergeProceduralCellWithOverrides`) retaining manual brushstrokes, erased procedural suppressions (`SuppressedKeys`), and felled flags across dirty terrain/spline rebuilds.
- **Procedural Scatter & Zero-Disk Grass (`FoliageScatterEngine.cpp`, `FoliageProceduralGrass.cpp`)**:
  - `TerrainWorldGridInterfaceV1` & `WorldQueryService` LWC `double` elevation/normal sampling (`±50 km` precision), 8-channel sparse splat unpacking, M42 3D bridge `VerticalClearanceMeters` pass-through, 2D FBM value noise clumping, and canopy shade/competition.
  - `FoliageProceduralGrassStreamer` streaming deterministic `IsProceduralOnly` tiles on `enkiTS` workers around active camera anchors (**0 bytes** written to `.kitefoliage`).
- **Async LWC Cell Streaming & `O(1)` Trunk Physics (`FoliageCellManager.cpp`, `FoliagePhysicsPool.cpp`, `FoliagePluginRuntime.cpp`)**:
  - Worker-thread VFS cell loads (`SubmitJob` + `ReadVfsBinaryRange` + `DecompressLZ4`), double-precision anchor hysteresis, and CPU RAM eviction (`shrink_to_fit`) on out-of-range VFS cells.
  - Dirty-gated `SyncVolumeBatchesToGPU` (`ContentRevision == LastSyncedContentRevision` => `0` idle GPU uploads) plus `"foliage.editor.rebake_impostor"` rebake hook.
  - `O(1)` spatial hash trunk collider pool with cell-AABB broadphase cull, oriented 3D trunk `RotationWxyz` capsules, automatic `DynamicFellingPrefabPath` spawn on felling, and auto foliage-bender entity collection.

### Editor (`FoliageEditor`)
- **Surface-Aware Brushes & Selection (`FoliageBrushes.cpp`, `FoliageSelection.cpp`)**:
  - 9 modes: `Paint`, `Erase`, `DensityScale` (target density thin/fill & scale multiplier), `ReSeed` (tilt-preserving), `SpeciesFilter`, `SinglePlace`, `Lasso`, `Select`, and `Reapply`.
  - `O(1)` spatial occupancy grid, terrain slope/height/8-splat/hole/spline filtering, static mesh placement (`kFoliageInstanceFlagMeshSurface`), ray picking + gizmo move across cells, and synchronized Undo/Redo deltas covering both `Cells` and `Overrides`.
- **Species Studio UI (`FoliagePluginEditor.cpp`, `FoliageSpeciesPalettePanel.cpp`)**:
  - Viewport mode (`kite.foliage/PaintMode`) + RightDock `kite.foliage/SpeciesStudio` utility panel + Inspector with full palette CRUD, `FoliageSpecies` `.kiteasset` loading, `.kitefoliage` binary export, scatter region trigger, and snapshot Undo/Redo.

## Engine GPU Rendering & Cooking Pipeline (Stage 2)
- **Instancing & Decoupled Attributes (`Engine/SceneRendering`, `Engine/Renderer`)**:
  - `SceneExtraction_Resources` resolves `MeshPaths[0..3]`, `MaterialPath`, and octahedral impostor textures (`Impostor*Path`) for `world.InstancedBatches`.
  - Dirty-revision GPU sync (`BatchRevision`) avoids redundant per-frame uploads; dedicated `FoliageInstanceMeta` SSBO stores `ScaleToZeroStart`, `CullDistance`, `DitherWidth`, `GroundColorTint`, and `Seed` without colliding with Nanite `GPUInstanceData::ClusterAndReserved`.
- **Nanite 2.0 & VisBuffer Foliage Integration (`VisibilityBufferScenePass`, `BVHTraverseLevel.hlsl`, `VisMaterialGraphEvaluate.hlsl`)**:
  - `FoliageSpeciesAsset` exposes `EnableNanite`, `NanitePreserveArea`, and `NanitePreserveAreaScale` (C-ABI `kInstancedBatchFlagDisableNanite`), with automatic `PreserveArea` CDAG cooking in `ProjectCooker` and live `VPAG` streaming for `world.InstancedBatches`.
  - `VisibilityBufferScenePass` routes Nanite-enabled batches through Cluster-DAG selection and VisBuffer material evaluation (`t11, space8` `FoliageInstanceMeta` `GroundColorTint` & `PerInstanceRandom`, global `WindCB` `GrassBendMap` WPO via `SyncGrassBendBindlessTexture`, and `GPUFoliageInstanceMeta::NaniteMaxDistance` handoff into `FoliageImpostorPass` / full `CullDistance` discard), while `EnableNanite = false` batches fall back cleanly to `ForwardOpaquePass::CameraIndirectFoliageOnly` with zero VisBuffer ownership or double-draw.
- **Forward+, VSM Shadows & Shading (`ForwardOpaquePass_IndirectAndPrepass.cpp`, `VSMClusterCull.hlsl`, `FoliageFadeCommon.hlsli`)**:
  - Wires unhandled or non-Nanite `world.InstancedBatches` through `GPUFrustumLODCull` and Forward+ indirect opaque/cutout draws, and enforces M29 VSM shadow policies (`NearOnly` cascade skip `viewIdx >= 2u` and local-light `CullDistance` culling in `VSMClusterCull.hlsl`).
  - `FoliageFadeCommon.hlsli`, `VisMaterialEvaluate.hlsl`, `VisMaterialGraphEvaluate.hlsl`, and `MaterialGraphHLSL` drive Bayer dithered LOD cross-fade, Scale-to-Zero distance fade, `GroundColorTint`, and `PerInstanceRandom`.
- **GPU Compute Grass Bend Map (`PersistentGrassBendMap.cpp`, `GrassBendMapUpdateCS.hlsl`)**:
  - Scroll, decay, and stamp splatting execute in `GrassBendMapUpdateCS.hlsl` on the GPU, bound in the global frame descriptor set so `FoliageWindBend` samples deflection trails alongside M32 `EngineWind` `b12`.
- **GPU Octahedral Impostors (`FoliageImpostorBaker.cpp`, `FoliageImpostorPass.cpp`, `FoliageImpostorPass.hlsl`)**:
  - Offscreen RHI capture (`BakeToMemoryGPU`) bakes textured/alpha-cutout multi-view octahedral `.kitetex` atlases (albedo, normal, depth), integrated into `ProjectCooker` / `ShaderPrewarmer` Strict VFS builds and rendered in `FoliageImpostorPass`.

## Cooker Validation Rules (`Engine/Cooker/AssetLinter`)
- `F001`–`F004`: missing material/mesh refs, non-monotonic LOD distances, high-density shadow/collider warning, missing felling prefab / impostor warning.
- `F005` (Warning): `IsProceduralOnly` species exceeding `ProceduralRingRadius > 160 m` or `DensityPerSqM > 64 / sqm`.
- `F006` (Error): inverted scatter scale/slope/height bounds or all-zero 8-channel `SplatLayerWeights`.
- `F007` (Error): malformed or inconsistent impostor atlas settings (incomplete `ImpostorAlbedoPath`/`ImpostorNormalPath`/`ImpostorDepthPath` trio or invalid octahedral grid/LOD threshold).
