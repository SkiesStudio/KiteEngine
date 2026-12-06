# Terrain 2.0 Plugin (`kite.terrain`)

`kite.terrain` provides KiteEngine's SDK-native landscape, streaming open-world partition, non-destructive authoring, and Terrain-Spline integration ecosystem. `TerrainRuntime` and `TerrainEditor` load cleanly through `Engine/PluginSDK` (`SDK::ProceduralGeometryServiceId = 7`, `SDK::PhysicsServiceId = 4`, `SDK::NavigationServiceId = 5`, `SDK::EditorViewportToolServiceId = 8`, `SDK::WorldQueryServiceId = 9`, `SDK::PluginBusServiceId = 10`, `SDK::AssetIOServiceId = 11`, `SDK::EditorPanelServiceId = 12`) with **zero** hard compile/link dependencies on `kite.spline` or `kite.foliage`.

---

## Key Capabilities

### 1. Large World Coordinates (LWC) & Infinite Open-World Streaming
- **CPU LWC Integration:** Consumes double-precision `TransformComponent::TranslationD` and `WorldOriginFrame` synced with M29D `ToJoltRVec3` Physics, double-safe `SceneSpatialGrid`, and `SDK::WorldQueryServiceId = 9` (`GetWorldOriginD`, `SampleTerrainSurfaceD`) for accurate `±50 km` / `±100 km` queries.
- **Multi-Tile & Procedural `TerrainWorldGrid`:** Supports both multi-tile authored `.kiteterrain` coordinates `(TX, TZ)` and an optional deterministic procedural infinite biome/seed generator with sparse edit deltas.
- **Async `enkiTS` Streaming Pager:** `TerrainStreamPager` offloads disk I/O and LZ4 decompression onto `enkiTS` worker threads for zero main-thread blocking, coordinated with `WorldPartitionSystem` (`KTDC WPAR` `.kitecell` streaming over store-only `KTPK` v2).

### 2. Rendering, Query, Physics & Navigation Parity
- **Bounded LRU Chunk-Splat Pool (`<= 2048` slices):** Dynamically manages active streaming chunk splats inside hardware `Texture2DArray` limits via LRU eviction and uploads splats natively during streaming `UploadSingleChunkProxy`.
- **Seam-Free Geometry & Shaded HLODs:** Generates 1-vertex neighbor halo normals across chunk boundaries, independent per-layer texture array fallbacks, majority-rule LOD hole masks with deep cliff skirts, dynamic `[MinHeight, MaxHeight]` range updates, and non-Z-fighting per-child 16-bit masked HLOD superchunks with bound materials and central-difference slope normals.
- **Streaming Runtime Queries & Physics:** Provides resident-tile and procedural fallback in `TerrainQuery` (`SampleTerrainSurface`, `WorldQuery`, Snap-to-Terrain, Foliage, WaterRibbon); builds per-chunk Jolt `HeightFieldShape` (or exact `MeshShape` fallback for holes and non-square edge chunks) with per-quad `SurfaceTagId`; invalidates M31 `NavMeshVolumeComponent` tiles on sculpt/carve changes.

### 3. Non-Destructive Layer Stack, Brushes 2.0 & Terrain Studio UI
- **Batched `TerrainLayerStack` & `LayerId`-Scoped Undo:** `BeginEditBatch`/`EndEditBatch` coalesce recomposition across entire brush dabs or `Auto-Splat` passes; Undo deltas are strictly scoped by `LayerId` across layer switches and cover Layer stack ops and Erosion commits.
- **Terrain Brushes 2.0 & Edit-Mode Overlays:** Fixes `Elevation`/`Spacing` reactivity with live Physics/Nav rebuild and Undo, Ramp start-dab anchoring and end-height interpolation, Noise neighbor boundary reads, distance-interpolated strokes, terrain-filtered raycasts, Eyedropper (`Ctrl+Click`), Terrace/Erosion brushes, `[``]` radius hotkeys, and Edit-mode debug overlays (`TerrainLODColors`, `ChunkBounds`, `SlopeHeatmap`, `WorldPartitionCells`).
- **Modular Terrain Studio UI (`<= 1,000` lines/TU):** Ships Creation & World Partition Wizard (`257`–`4097` / Multi-Tile / Infinite), 8-Layer PBR Material Editor (swatch pickers, `TilingScale`, `RoughnessScale`, `MetallicScale`, Slope/Height rules, `SurfaceTag`), PNG16/RAW16 Heightmap and RGBA8 Splatmap I/O UI, Erosion settings, and Linked Spline/Junction manager.

### 4. `TerrainSplineCarver` 2.0 & Cross-Plugin Ecosystem
- Consumes `kite.spline` curve samplers (`"kite.spline.curve/v1"`, M42 cached LUT/BVH, continuous segment projection, chunk-culled fast carve, debounced drag + Transform sync) via `PluginBusServiceId = 10`.
- Supports `Both`, `RaiseOnly`, `LowerOnly`, `BridgeClearance` (with tunnel hole masks), and `RiverChannel` (bed & bank splat painting), plus sloped `Junction` arms and Roundabout inner-island preservation.
- Emits `FoliageExclusionCorridorV1` on `PluginBus` so `Plugins/Foliage` automatically clears vegetation along roads and rivers.

### 5. Cooking, Linting & Strict VFS Shipping Parity
- `TerrainCooker` packages `.kiteterrain` (`KTDC TERR`), per-quad `SurfaceTagId` `.kitephys`, central-difference shaded `.kitehlod`, and store-only `.kitecell` (`KTDC WPAR`) into `KTPK` v2 packages.
- `AssetLinter` enforces `W004` (`> 10 km` entity without `UseDoubleTranslation`), `W005` (`.kitecell` integrity / missing tile-foliage refs), and `W006` (streaming ring/budget & non-streaming `>= 2049` warnings).
- Strict VFS runtime restores pre-cooked `.kitephys`, `.kitehlod`, and `.kitecell` from `CookManifest` / `KTPK` v2, falling back to live synthesis during in-Editor authoring.
