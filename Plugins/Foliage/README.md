# KiteEngine Foliage Plugin (`kite.foliage` — M45 Foliage 2.0 Stage 1)

Pure SDK-isolated plugin providing procedural biome scattering, zero-disk camera-ring grass streaming, non-destructive multi-surface foliage painting, and spatial trunk collision/navigation integration.

## Modules

### Runtime (`FoliageRuntime`)
- **Native Persistence & DSL (`FoliageContainer.cpp`, `FoliagePersistence.cpp`, `FoliageVolumeDsl.cpp`)**:
  - `foliage-native-v2` dynamic scene extension payload serializing full `SpeciesPalette` descriptors (LOD0..3 meshes & distances, 8 splat weights, noise clumping, canopy radius, shade tolerance, trunk collider, nav obstacle, felling prefab) and sparse per-cell `Overrides`.
  - Backward-compatible `KTDC FOLI` v2 container (`META` + `CELL` mandatory + `SPEC` + `OVRD` optional `SectionFlags=0`), preserving M35 cooker validation.
  - Non-destructive merge (`MergeProceduralCellWithOverrides`) retaining manual brushstrokes, erased procedural suppressions (`SuppressedKeys`), and felled flags across dirty terrain/spline rebuilds.
- **Procedural Scatter & Zero-Disk Grass (`FoliageScatterEngine.cpp`, `FoliageProceduralGrass.cpp`)**:
  - `TerrainWorldGridInterfaceV1` & `WorldQueryService` LWC `double` elevation/normal sampling (`±50 km` precision), 8-channel sparse splat unpacking, M42 3D bridge `VerticalClearanceMeters` pass-through, 2D FBM value noise clumping, and canopy shade/competition.
  - `FoliageProceduralGrassStreamer` streaming deterministic `IsProceduralOnly` tiles (`16 m`) on `enkiTS` workers around active camera anchors (**0 bytes** written to `.kitefoliage`).
- **Async LWC Cell Streaming & O(1) Trunk Physics (`FoliageCellManager.cpp`, `FoliagePhysicsPool.cpp`, `FoliagePluginRuntime.cpp`)**:
  - Worker-thread VFS cell loads (`SubmitJob` + `ReadVfsBinaryRange` + `DecompressLZ4`), double-precision anchor hysteresis, and CPU RAM eviction (`shrink_to_fit`) on out-of-range VFS cells.
  - Dirty-gated `SyncVolumeBatchesToGPU` (`ContentRevision == LastSyncedContentRevision` => `0` idle GPU uploads).
  - `O(1)` spatial hash trunk collider pool with cell-AABB broadphase cull and oriented 3D trunk `RotationWxyz` capsules.

### Editor (`FoliageEditor`)
- **Surface-Aware Brushes & Selection (`FoliageBrushes.cpp`, `FoliageSelection.cpp`)**:
  - 9 modes: `Paint`, `Erase`, `DensityScale` (target density thin/fill & scale multiplier), `ReSeed` (tilt-preserving), `SpeciesFilter`, `SinglePlace`, `Lasso`, `Select`, and `Reapply`.
  - `O(1)` spatial occupancy grid, terrain slope/height/8-splat/hole/spline filtering, static mesh placement (`kFoliageInstanceFlagMeshSurface`), ray picking + gizmo move across cells, and synchronized Undo/Redo deltas covering both `Cells` and `Overrides`.
- **Species Studio UI (`FoliagePluginEditor.cpp`, `FoliageSpeciesPalettePanel.cpp`)**:
  - Viewport mode (`kite.foliage/PaintMode`) + RightDock `kite.foliage/SpeciesStudio` utility panel + Inspector with full palette CRUD, `.kitefoliagespecies` asset loading, `.kitefoliage` binary export, scatter region trigger, and snapshot Undo/Redo.

## Cooker Validation Rules (`Engine/Cooker/AssetLinter`)
- `F001`–`F004`: missing material/mesh refs, non-monotonic LOD distances, high-density shadow/collider warning, missing felling prefab / impostor warning.
- `F005` (Warning): `IsProceduralOnly` species exceeding `ProceduralRingRadius > 160 m` or `DensityPerSqM > 64 / sqm`.
- `F006` (Error): inverted scatter scale/slope/height bounds or all-zero 8-channel `SplatLayerWeights`.
