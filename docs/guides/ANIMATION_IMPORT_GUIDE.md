# KiteEngine Skeletal & Animation Import Guide

> **Scope:** Importing skinned characters (`Skeleton`, `SkeletalMesh`, `.skelgeom`, LODs, starter `AnimatorController`) and meshless motion takes (`AnimationClip`, target `Skeleton` binding) from `.fbx`, `.gltf`, and `.glb` sources via `AnimationImporter` / `KiteCooker import-animation`.
> **Router:** See [`ASSET_IMPORT_GUIDE.md`](ASSET_IMPORT_GUIDE.md) for static 3D models (`import-model`), PBR materials (`import-material`), and media (`import-media`).

---

## 1. AI Fast Path

1. **Dry-run first to inspect rig metadata** (`--dry-run --format json`): `SkeletalMeshImporter::ProbeSource` reports `boneCount`, `submeshCount`, `clipCount`, and resolved mode (`character` vs. `motion`) without writing files.
2. **Single-skin constraint on `.gltf`/`.glb`:** `GltfSkeletalImporter` requires a single unified skin per file (`"Multi-skin glTF requires an explicit selection"` if multiple separate skins exist — use unified exports such as `Soldier_Unified.glb`).
3. **Never convert rigged characters with `import-model`.** Static mesh import strips skinning weights and bones; always use `import-animation`.
4. **Adding additional motion takes later:** Pass `--mode motion --skeleton characters/<Char>/<Char>_Skeleton.kiteasset` so new animation clips validate against and bind directly to your existing rig without duplicating Skeleton assets.

---

## 2. Quick CLI Workflows (`KiteCooker import-animation`)

### Probe Character or Animation Source (`--dry-run --format json`)
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-animation `
  --project Samples\AnimationDemo\AnimationDemo.kiteproj `
  --source Samples\AnimationDemo\Source\Soldier_Unified.glb `
  --dry-run --format json
```

### Import Skinned Character + Starter Controller
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-animation `
  --project MyGame\MyGame.kiteproj `
  --source "D:\Characters\Hero.fbx" `
  --name Hero --starter-controller --format json
```
Outputs under `characters/Hero/`:
- `Hero_Skeleton.kiteasset` (`AssetKind::Skeleton`)
- `Hero.skelgeom` (cooked skeletal vertex/bone geometry)
- `Hero_Mesh.kiteasset` (`AssetKind::SkeletalMesh`)
- `<TakeName>.kiteasset` (`AssetKind::AnimationClip` takes unless `--no-clips`)
- `Hero_Controller.kiteasset` (`AssetKind::AnimatorController` when `--starter-controller` set)

### Import Meshless Animation Clips Bound to an Existing Skeleton
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-animation `
  --project MyGame\MyGame.kiteproj `
  --source "D:\Mocap\Sprint.fbx" `
  --mode motion --name Hero_Sprint `
  --skeleton characters/Hero/Hero_Skeleton.kiteasset
```

---

## 3. CLI Options Reference (`import-animation`)

| Option | Purpose | Default |
| :--- | :--- | :--- |
| `--project <path.kiteproj>` | Target project file (**required**) | — |
| `--source <file_or_dir>` | `.fbx`/`.gltf`/`.glb` file or folder (**required**) | — |
| `--selector <filter>` / `--model <filter>` | Filename/path substring filter when `--source` is a folder | Best-scoring `.fbx`/`.glb`/`.gltf` |
| `--name <identifier>` | Base name for Skeleton, Mesh, and folder | Sanitized source stem |
| `--mode <auto\|character\|motion>` | `auto` picks `character` when skinned mesh exists, else `motion` | `auto` |
| `--output-dir <relDir>` | Output directory relative to `AssetDirectory` | `characters/<Name>` or `animations/<Name>` |
| `--skeleton <skel.kiteasset>` | Existing target `Skeleton` `.kiteasset` inside `AssetDirectory` (motion mode) | Export source `Skeleton` for retargeting |
| `--no-clips` | Skip clip extraction in character mode | Import clips |
| `--starter-controller` | Generate starter `AnimatorController` `.kiteasset` | Disabled |
| `--no-lods` | Skip skeletal LOD generation | Generate LODs |
| `--engine-plugins <dir>` / `--no-lint` | Post-import `AssetLinter` (`A001`–`A004`) settings | Lint enabled |
| `--dry-run` / `--format <text\|json>` | Probe & preview JSON (`schemaVersion: 1`, `importer: "animation"`) | Execute + `text` |

---

## 4. KiteEditor Interactive Parity

1. Right-click in **Content Browser** -> **Import External Asset -> Character / Animation (.fbx / .glb / .gltf)...**, or drag-drop `.fbx`/`.gltf`/`.glb` onto KiteEditor.
2. Choose **Skinned Character (.kiteasset + .skelgeom)** or **Meshless Motion (.kiteasset Clips)** (optionally attach to an existing Skeleton via dropdown or drag-drop).
3. Both Editor modal and CLI route through `Kite::SkeletalMeshImporter`.
