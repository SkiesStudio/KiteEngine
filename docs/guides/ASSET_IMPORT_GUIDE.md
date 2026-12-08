# KiteEngine External Asset Import Guide

> **Authoritative CLI & AI Workflow Reference** for importing external 3D models (`.fbx`, `.glb`, `.gltf`, `.obj`), multi-submesh assemblies, and PBR texture sets into a KiteEngine project (`*.kiteproj`).

---

## 1. Extension Standard

KiteEngine uses unified `.kiteasset` files for authored engine assets (differentiated internally by header/block type such as `Mesh`, `AssetType: ModelPackage`, `Material`, `Prefab`, `PhysicsMaterial`, `FoliageSpecies`, `VFX`):

- **Project root**: `*.kiteproj`
- **Scenes**: `*.kitescene`
- **All authored assets**: `*.kiteasset` (`models/*.kiteasset`, `materials/*.kiteasset`, `prefabs/*.kiteasset`, `foliage/*.kiteasset`, etc.)
- **Generated/cached binary payloads** (never hand-edited): `.cache/*.kitebin`, `Intermediate/`, `.kitetex`, `.kitephys`, `.kitehlod`, `.kitenav`, `.kitepak`

---

## 2. Recommended Way: `KiteCooker import` (Headless CLI)

Instead of importing manually through clicks or writing ad-hoc conversion scripts, use `KiteCooker import`. It wraps Engine's exact serializers (`AssetSerializer`, `PrefabSerializer`, `SceneSerializer`, and `AssetLinter`) so meshes, `.cache/*.kitebin`, Prefabs, scenes, and VFS-relative texture paths are always valid on the first try.

### Quick Examples

#### Preview what will be imported (`--dry-run --format json`)
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import `
  --project Samples\Sandbox\Sandbox.kiteproj `
  --source "D:\WorkSpace\SkiesStudio\Granite_Rock-e8411af2" `
  --prefab --scene scenes\Test.kitescene `
  --dry-run --format json
```

#### Import external asset pack -> `.kiteasset` mesh + PBR textures + reusable Prefab
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import `
  --project Samples\Sandbox\Sandbox.kiteproj `
  --source "D:\WorkSpace\SkiesStudio\Granite_Rock-e8411af2" `
  --name Granite_Rock `
  --prefab
```
Outputs inside `<AssetDirectory>` (e.g. `Samples/Sandbox/Content/`):
- `models/Granite_Rock.kiteasset` (and `.cache/Granite_Rock.kitebin`)
- `textures/Granite_Rock/*` (discovered PBR maps)
- `prefabs/Granite_Rock.kiteasset` (ready-to-drop Prefab binding `MeshInstance3D` + wired `MaterialComponent`)

#### Import & place directly into a `.kitescene`
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import `
  --project Samples\Sandbox\Sandbox.kiteproj `
  --source "D:\WorkSpace\SkiesStudio\Granite_Rock-e8411af2" `
  --name Granite_Rock `
  --prefab --scene scenes\Test.kitescene `
  --pos 2.5,0.74,0 --rot 0,0,0 --scale 2 --replace
```

#### Single file model with explicit PBR textures
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import `
  --project MyGame\MyGame.kiteproj `
  --source "D:\Downloads\Crate.glb" `
  --albedo "D:\Downloads\Crate_BaseColor.png" `
  --normal "D:\Downloads\Crate_Normal.png" `
  --orm "D:\Downloads\Crate_ORM.png" `
  --prefab
```

---

## 3. CLI Options Reference (`KiteCooker import`)

| Flag | Description | Default |
| :--- | :--- | :--- |
| `--project <path.kiteproj>` | Target KiteEngine project file (**required**). | — |
| `--source <file_or_dir>` | Source `.fbx`/`.glb`/`.gltf`/`.obj`/`.kiteasset` file or pack folder (**required**). | — |
| `--model <filter>` | Filename or subpath substring selector when `--source` folder has multiple models. | Auto (`lod0`/`high` prioritized, collision meshes deprioritized) |
| `--name <identifier>` | Clean base name used for `models/<Name>.kiteasset`, `textures/<Name>/`, `prefabs/<Name>.kiteasset`, and default entity tag. | Sanitized model filename stem |
| `--prefer-res <token>` | Preferred resolution token (`1k`, `2k`, `4k`, `8k`) when multiple texture sizes exist. | `2k` |
| `--mesh <relPath>` | Custom mesh path relative to `AssetDirectory` (`.kiteasset`). | `models/<Name>.kiteasset` |
| `--texture-dir <relDir>` | Custom copied texture directory relative to `AssetDirectory`. | `textures/<Name>` |
| `--albedo`, `--normal`, `--roughness`, `--metallic`, `--ao`, `--emissive`, `--orm` | Explicit texture overrides (accepts paths outside or inside `AssetDirectory`). | Auto-detected from pack |
| `--no-textures` | Skip texture discovery/copy (geometry/prefab only). | Enabled |
| `--copy-all-textures` | Also copy non-standard auxiliary maps (`_Bump`, `_Displacement`, `_Cavity`, etc.; thumbnails always excluded). | Disabled |
| `--no-split-submeshes` | Collapse multi-submesh imports into one combined Mesh `.kiteasset`. | Split submeshes enabled (`ModelPackage`) |
| `--skip-existing` | Reuse already converted mesh / copied textures on disk if present. | Overwrite cleanly |
| `--prefab [relPath]` / `--create-prefab` | Author reusable Prefab `.kiteasset` wrapping `MeshInstance3D` + `MaterialComponent` at identity local transform. | `prefabs/<Name>.kiteasset` when flag is set |
| `--scene <path.kitescene>` | Place imported Prefab or entity into target `.kitescene`. Accepts paths relative to `AssetDirectory`, `scenes/`, CWD (if inside `AssetDirectory`), or absolute. | None |
| `--create-scene` | Create the target `.kitescene` file if it does not exist yet. | False (require existing scene) |
| `--replace` | Destroy any existing root entity in the scene matching `--tag` before placing the new instance. | Append new entity |
| `--tag <name>` | Entity tag in target scene. | `<Name>` |
| `--pos <x,y,z>` / `--rot <rx,ry,rz>` / `--scale <s\|sx,sy,sz>` | Transform for the spawned scene entity (Euler rotation in degrees). | `(0,0,0)`, `(0,0,0)`, `(1,1,1)` |
| `--engine-plugins <dir>` | Optional `Plugins` directory forwarded to post-import `AssetLinter`. | Project/engine default discovery |
| `--no-lint` | Skip post-import `AssetLinter::LintProject`. | Lint runs automatically |
| `--dry-run` | Discover model, textures, and target paths without writing files. | False |
| `--format <text\|json>` | Emit human-readable summary or compact RFC 8259 JSON (`schemaVersion: 1`). | `text` |

---

## 4. Automatic PBR Slot & Shader Mapping Rules

`KiteCooker import` scans filenames using case-insensitive separator-split tokens:

1. **Packed ORM** (`orm`, `arm`, `occlusionroughnessmetallic`, `roughnessmetallic`): maps to `MaterialComponent::ORMPath`, sets `TextureMode = PackedORM`, `UseORMMap = true`.
2. **Normal** (`normalgl`, `normaldx`, `normal`, `nrm`, `nor`, `norm`; prefers OpenGL `+Y` when both exist): maps to `NormalPath`, `UseNormalMap = true`.
3. **Albedo / BaseColor** (`basecolor`, `albedo`, `diffuse`, `diff`, `color`, `col`, `bc`): maps to `AlbedoPath`, `UseAlbedoMap = true`, `AlbedoColor = [1, 1, 1, 1]`.
4. **Roughness** (`roughness`, `rough`, `rgh`): maps to `RoughnessPath`, `UseRoughnessMap = true`.
5. **Metallic** (`metallic`, `metalness`, `metal`, `met`): maps to `MetallicPath`, `UseMetallicMap = true`.
6. **Ambient Occlusion** (`ambientocclusion`, `occlusion`, `ao`): maps to `AOPath`, `UseAOMap = true`.
7. **Emissive** (`emissive`, `emission`, `emit`): maps to `EmissivePath`, `UseEmissiveMap = true`, `EmissionColor = [1, 1, 1]`, `EmissionIntensity = 1.0`.
8. **Auxiliary maps** (`bump`, `height`, `displacement`, `cavity`, `fuzz`, `gloss`, `specular`, `curvature`, `thumbnail`, `preview`, `icon`): skipped by default so unused multi-megabyte textures do not clutter `textures/` (override with `--copy-all-textures`).

### Important Engine Shader Conventions

In `Engine/Resources/Shaders/ForwardPBR.hlsl`:
- `Roughness` (`u_Params.z`) and `Metallic` (`u_Params.w`) **multiply** the sampled texture values (`RoughnessMap`, `MetallicMap`, or packed `ORM.g` / `ORM.b`). Leaving `Roughness = 0.5` or `Metallic = 0.0` would halve roughness or zero out metallic maps. `AssetImporter` automatically sets `Roughness = 1.0` and `Metallic = 1.0` when those maps (or PackedORM) are bound, and sets `PatternMode = 0` on `MeshInstance3D` when PBR textures are bound.

---

## 5. Editor Interactive Workflow (Human Alternative)

In `KiteEditor`:
1. Drag external `.fbx`/`.gltf`/`.glb`/`.obj` into the **Content Browser** or use the Model Import modal — KiteEngine saves `<Name>.kiteasset` + `.cache/<Name>.kitebin`.
2. Drag the imported `.kiteasset` mesh into the Viewport/Scene Hierarchy (automatically handles single meshes and multi-part `ModelPackage` hierarchies).
3. Assign PBR maps on `MaterialComponent` in the **Inspector**, then optionally right-click / save the configured entity as a reusable **Prefab `.kiteasset`**.

---

## 6. Post-Import Validation Checklist

- Inspect `KiteCooker import` output (`lintPassed: true`, `0` errors).
- Texture resolution warnings (`LINT_OVERSIZED_TEXTURE_WILL_DOWNSCALE`) mean a texture exceeds the project's `MaxTextureResolution` (default `2048` in `Development`, `4096` in `Shipping`) and will downscale during `KiteCooker pack`.
- If modifying scenes inside the repository, run regression verification:
  ```powershell
  python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release -L cpu -j 8 -R "^(ReflectionAndSerializationTests|KiteCookerLintTests)$" --output-on-failure
  ```
