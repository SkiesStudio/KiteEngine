# M52 Material & Scene Compatibility Matrix (`R22`)

**Status:** Verified via `M52LegacyCompatibilityTests` (`Debug` and `Release`) · No live project or `Samples/Sandbox` files are rewritten in place.

## 1. Asset & Schema Compatibility Matrix

| Asset / Format | Legacy Baseline Tested | M52 Behavior | UUID / Override Guarantee | Evidence |
|---|---|---|---|---|
| **Pre-M51 Flat `Material` (`.kiteasset`)** | `textureMode: "PackedORM"`, no `heightMap` / `reliefMode` / `specular` / `flipNormalY` / `packORMHeightInAlpha` | Loads cleanly with `UseHeightMap = false`, `ReliefMode = None`, `PackORMHeightInAlpha = false`, `Specular = 0.5`, `FlipNormalY = false`, `ShadingModel = DefaultLit` | Preserves `# KiteFileIdentity` UUID; never infers relief from legacy RGB ORM | `M52LegacyCompatibilityTests` (`TestLegacyPreM51MaterialAndScene`) |
| **M51 Flat `Material` (`Grass_Patchy.kiteasset`)** | Disposable copy of `Samples/Sandbox/Content/materials/Grass_Patchy.kiteasset` | Loads, saves, and reloads preserving `UseHeightMap = true`, `ReliefMode = Auto`, and authored scalar parameters | Exact `# KiteFileIdentity` UUID preserved; source `Samples/Sandbox` SHA-256 unchanged | `M52LegacyCompatibilityTests` (`TestDisposableSandboxSnapshot`) |
| **Pre-R17 `MaterialInstance` (no `layerStack`)** | M36/M51 `MaterialInstance` referencing `MaterialGraph` without `layerStack` block | Parses cleanly with empty `LayerStack` and `EffectiveLayerStack`; resolves parent overrides | Preserves `Identity`, `parentMaterialUUID`, and all scalar/texture overrides | `M52LegacyCompatibilityTests` (`TestLegacyMaterialInstanceWithoutLayerStack`) |
| **M52 `MaterialInstance` + `LayerStack`** | Ordered `MaterialLayer` + `MaterialLayerBlend` stack with `LayerID` + `ParameterID` scoped overrides | Lowers cleanly to `MaterialAttributes` bus; independent duplicate-layer overrides | Stable `LayerID` identity survives reorder/duplication/save/reload | `M52MaterialLayersTests`, `M52InstanceLayerStackTests` |
| **`MaterialParameterCollection` (`.kiteasset`)** | Shared scalar/vector runtime parameter table (`space3` / `space9` bindings) | Loaded and driven at runtime with zero DXC shader recompilations | Deterministic slot/parameter indices; baseline restored on Stop | `M52AuthoringRuntimeTests_GPU` |
| **Legacy & Sandbox `.kitescene`** | Entity `MaterialComponent` + `MeshInstance3D` serialized scenes | Round-trips through `SceneSerializer` without dropping entity IDs or material bindings | Sorted entity UUID set identical before/after save & reload | `M52LegacyCompatibilityTests` (`TestDisposableSandboxSnapshot`) |

## 2. Reversible Reimport & Rollback Procedure (`R08` / `R22`)

1. **Before touching any live project**, isolate onto a disposable directory or retain exact pre-import SHA-256 digests (`material.bin` / source bytes).
2. **Dry-run first** (`KiteCooker import-material ... --dry-run` or `MaterialImporter::Import` with `DryRun = true`): verifies source pack channel mapping, dimensions, and units with zero disk mutations.
3. **Deterministic import & lint**: repeated `import-material` runs with identical flags produce identical output hashes and pass `AssetLinter::LintProject` (`0` errors).
4. **Rollback / Recovery**: restoring the backed-up `.kiteasset` bytes recovers the exact original SHA-256, comments, custom overrides (`uvTiling`, `displacementMagnitude`), and UUID while remaining lint-clean.
