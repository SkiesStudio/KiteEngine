# KiteEngine 3D Model Import Guide

> **Scope:** Static 3D models (`.fbx`, `.glb`, `.gltf`, `.obj`, `.kiteasset`), `ModelPackage` multi-submesh decomposition, wired Prefab generation (`MeshInstance3D` + `MaterialComponent`), and direct `.kitescene` placement via `ModelImporter` / `KiteCooker import-model` (alias `KiteCooker import`).
> **Router:** See [`ASSET_IMPORT_GUIDE.md`](ASSET_IMPORT_GUIDE.md) for other asset domains (`import-material`, `import-animation`, `import-media`).

---

## 1. AI Fast Path

1. **Always dry-run unfamiliar packs first** (`--dry-run --format json`) to inspect `candidateModels`, `selectedModel`, and resolved PBR texture slots.
2. **Pass `--prefab` for textured props** so `prefabs/<Name>.kiteasset` binds `MeshInstance3D` + `MaterialComponent` automatically (dragging the raw `models/<Name>.kiteasset` mesh alone does **not** attach materials or physics).
3. **3D models import without physics.** To add physics after importing, see [`PHYSICS_GUIDE.md`](PHYSICS_GUIDE.md).
4. **Packaged surface materials are not 3D models.** Packs like Quixel/Fab surfaces whose `.gltf` is only a flat preview plane should use [`MATERIAL_IMPORT_GUIDE.md`](MATERIAL_IMPORT_GUIDE.md) (`KiteCooker import-material`).

---

## 2. Quick CLI Workflows (`KiteCooker import-model`)

`KiteCooker import` remains an exact backwards-compatible alias of `KiteCooker import-model`.

### Preview Discovery (`--dry-run --format json`)
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-model `
  --project Samples\Sandbox\Sandbox.kiteproj `
  --source "D:\ExternalPacks\Granite_Rock-e8411af2" `
  --prefab --scene scenes\Test.kitescene `
  --dry-run --format json
```

### Convert Mesh + Textures + Reusable Prefab
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-model `
  --project Samples\Sandbox\Sandbox.kiteproj `
  --source "D:\ExternalPacks\Granite_Rock-e8411af2" `
  --name Granite_Rock --max-res 2048 --prefab
```
Outputs inside `<AssetDirectory>`:
- `models/Granite_Rock.kiteasset` + `.cache/Granite_Rock.kitebin` (`ModelPackage` multi-part directory when submeshes split)
- `textures/Granite_Rock/*`
- `prefabs/Granite_Rock.kiteasset` (`MeshInstance3D` + wired `MaterialComponent`)

### Place Directly in a `.kitescene`
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-model `
  --project Samples\Sandbox\Sandbox.kiteproj `
  --source "D:\ExternalPacks\Granite_Rock-e8411af2" `
  --name Granite_Rock --prefab --scene scenes\Test.kitescene `
  --pos 2.5,0.74,0 --rot 0,0,0 --scale 2 --replace --format json
```

---

## 3. CLI Options Reference (`import-model`)

| Option | Purpose | Default |
| :--- | :--- | :--- |
| `--project <path.kiteproj>` | Target project file (**required**) | — |
| `--source <file_or_dir>` | `.fbx`/`.glb`/`.gltf`/`.obj`/`.kiteasset` file or pack folder (**required**) | — |
| `--model <filter>` | Substring selector when pack folder has multiple models | Highest-scoring non-collider `lod0`/`high` |
| `--name <identifier>` | Clean base name for mesh, textures, prefab, default entity tag | Sanitized selected model stem |
| `--prefer-res <token>` | Resolution token priority (`1k`, `2k`, `4k`, `8k`) | `2k` |
| `--max-res <px>` | Downscales oversized PBR maps to lossless RGBA8 PNG (`<= px`) | `0` (copy unmodified) |
| `--mesh <relPath>` | Custom mesh path relative to `AssetDirectory` | `models/<Name>.kiteasset` |
| `--texture-dir <relDir>` | Custom texture folder relative to `AssetDirectory` | `textures/<Name>` |
| `--albedo`, `--normal`, `--roughness`, `--metallic`, `--ao`, `--emissive`, `--orm` | Explicit PBR texture overrides | Auto-discovered |
| `--no-textures` | Skip texture discovery/copy | Disabled (discover textures) |
| `--copy-all-textures` | Also copy auxiliary maps (`_Bump`, `_Displacement`, `_Cavity`, etc.; previews/thumbnails always excluded) | Disabled |
| `--no-split-submeshes` | Merge multi-submesh models into one Mesh `.kiteasset` | Split enabled (`ModelPackage`) |
| `--skip-existing` | Reuse existing destination mesh/textures | Overwrite |
| `--prefab [relPath]` / `--create-prefab` | Author Prefab `.kiteasset` | `prefabs/<Name>.kiteasset` when set |
| `--scene <path.kitescene>` | Instantiate entity into target scene | None |
| `--create-scene` | Create target `.kitescene` if missing | Disabled |
| `--replace` | Destroy existing root entity matching `--tag` before placing | Append |
| `--tag <name>` | Scene entity tag | `<Name>` |
| `--pos <x,y,z>` / `--rot <rx,ry,rz>` / `--scale <s\|sx,sy,sz>` | World transform (Euler degrees) | `(0,0,0)`, `(0,0,0)`, `(1,1,1)` |
| `--engine-plugins <dir>` / `--no-lint` | `AssetLinter` plugin root or bypass | Lint enabled |
| `--dry-run` / `--format <text\|json>` | Validation preview (`schemaVersion: 1`, `importer: "model"`) | Execute + `text` |

---

## 4. KiteEditor Interactive Parity

1. Right-click empty space in **Content Browser** -> **Import External Asset -> 3D Model (.fbx / .glb / .gltf / .obj)...**, or drag-drop a 3D file onto the Editor.
2. In the **Modular Asset Ingestion Pipeline** modal, select **Static 3D Mesh (.kiteasset)**, choose submesh splitting and fallback procedural surface colors, then click **Convert & Import**.
