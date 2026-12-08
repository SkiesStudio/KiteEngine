---
name: kite-asset-import
description: >-
  Workflow and headless CLI runbook for importing external 3D models (.fbx, .glb,
  .gltf, .obj) and PBR texture packs into a KiteEngine project as .kiteasset
  meshes, reusable Prefabs, and scene entities without modifying C++ source code.
  Activate whenever the user asks to import a model, prop folder, mesh, or
  texture pack into a KiteEngine project or scene.
---

# Importing External 3D Assets into KiteEngine

Use `KiteCooker import` instead of writing temporary C++ converters or hand-editing `.kitescene` YAML.

> [!IMPORTANT]
> Never edit KiteEngine C++ engine code to import an asset pack, and never hand-write `.kitebin` caches. Always use `KiteCooker import` (or the Editor's Content Browser import modal for GUI-only tasks), wrapped with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`.

## Decision Guide: Mesh vs. Prefab vs. Scene Placement

- **Untextured / procedural geometry asset**: import mesh only (`models/<Name>.kiteasset` + `.cache/<Name>.kitebin`).
- **Textured prop / reusable pack** (e.g., rock, furniture, building module with Albedo/Normal/Roughness/Metallic/AO/ORM): pass `--prefab` to generate `prefabs/<Name>.kiteasset` binding `MeshInstance3D` + wired PBR `MaterialComponent` so dragging or spawning it later brings all textures automatically.
- **Direct scene placement**: pass `--scene <relOrAbs.kitescene>` (alongside `--prefab` or standalone) plus `--pos x,y,z`, `--rot rx,ry,rz`, `--scale s|sx,sy,sz`, and optional `--tag <Name>` / `--replace`.

## Step-by-Step Workflow

### 1. Ensure `KiteCooker` Is Built

If `build/Tools/KiteCooker/Release/KiteCooker.exe` does not exist or is stale:

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release --target KiteCooker -j 8
```

### 2. Inspect External Pack First (`--dry-run --format json`)

When importing an unfamiliar external pack directory (Fab, Quixel, PolyHaven, Sketchfab), run `--dry-run --format json` first to inspect discovered candidate models, resolved asset name, mapped PBR slots, skipped auxiliary textures (e.g., `_Bump`, `_Displacement`, `_Cavity`, `thumbnail.*`), and target paths inside the project's `AssetDirectory`:

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import `
  --project Samples\Sandbox\Sandbox.kiteproj `
  --source "D:\ExternalPacks\SomePropPack" `
  --prefab --scene scenes\Test.kitescene `
  --dry-run --format json
```

Review the JSON response:
- If multiple LOD/variant models exist in `candidateModels` and you want a specific one, add `--model <substring_or_path>`.
- If the asset filename includes an ugly extraction hash (e.g., `Rock_pjEr1_High`), pass `--name GraniteRock` to get clean `models/GraniteRock.kiteasset`, `textures/GraniteRock/*`, and `prefabs/GraniteRock.kiteasset`.
- If multi-resolution texture sets exist (`1K`, `2K`, `4K`, `8K`), `KiteCooker import` defaults `--prefer-res 2k` to satisfy the default Development `MaxTextureResolution` (2048); override with `--prefer-res 4k` when needed.
- Override any auto-detected texture slot with `--albedo`, `--normal`, `--roughness`, `--metallic`, `--ao`, `--emissive`, or `--orm`.

### 3. Execute Import (Prefab + Scene + Post-Import Lint)

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import `
  --project Samples\Sandbox\Sandbox.kiteproj `
  --source "D:\ExternalPacks\SomePropPack" `
  --name GraniteRock `
  --prefab --scene scenes\Test.kitescene `
  --pos 2.5,0.74,0 --scale 2 --replace --format json
```

### 4. Verify Before Finishing

1. Confirm JSON output shows `"status":"pass"` and `"lintPassed":true` (`lintErrorCount == 0`).
2. Note that every authored asset created (`models/*.kiteasset`, `prefabs/*.kiteasset`) uses `.kiteasset` (only `.kiteproj` and `.kitescene` keep dedicated extensions; binary `.cache/*.kitebin` stays alongside the mesh and is gitignored via `.cache/`).
3. If targeting `Samples/` or checking scene integrity, run serialization & lint regression tests:

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release -L cpu -j 8 -R "^(ReflectionAndSerializationTests|KiteCookerLintTests)$" --output-on-failure
```

## Full Flag Reference

See [ASSET_IMPORT_GUIDE.md](../../../docs/guides/ASSET_IMPORT_GUIDE.md) for all flags, PBR naming heuristics, `ModelPackage` split-submesh behavior, and material/shader troubleshooting.
