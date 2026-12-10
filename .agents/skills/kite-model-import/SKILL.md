---
name: kite-model-import
description: >-
  Headless CLI workflow for importing static 3D models (.fbx, .glb, .gltf, .obj,
  .kiteasset) into KiteEngine projects as ModelPackage/Mesh .kiteasset assets,
  wired Prefabs, and .kitescene entities via KiteCooker import-model.
---

# Importing Static 3D Models (`KiteCooker import-model`)

Always read [`MODEL_IMPORT_GUIDE.md`](../../../docs/guides/MODEL_IMPORT_GUIDE.md) before scanning importer source code, and wrap every command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`.

## Scope Check

- Use `import-model` (alias `import`) for **static 3D props and multi-part assemblies**.
- Do **not** use `import-model` for pure texture-sets or Fab surface swatches (use [`kite-material-import`](../kite-material-import/SKILL.md) / `KiteCooker import-material`).
- Do **not** use `import-model` for rigged characters or animation takes (use [`kite-animation-import`](../kite-animation-import/SKILL.md) / `KiteCooker import-animation`).

## Quick Runbook

1. **Dry-run discovery first (`--dry-run --format json`):**
   ```powershell
   python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-model `
     --project Samples\Sandbox\Sandbox.kiteproj --source "D:\ExternalPacks\SomeProp" --prefab --dry-run --format json
   ```
2. **Execute conversion (mesh + `.cache/*.kitebin` + optional `--prefab` / `--scene`):**
   ```powershell
   python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-model `
     --project Samples\Sandbox\Sandbox.kiteproj --source "D:\ExternalPacks\SomeProp" --name CleanProp --max-res 2048 --prefab --format json
   ```
3. Confirm `"status":"pass"` and `"lintErrorCount":0`. If physics is needed after import, consult [`PHYSICS_GUIDE.md`](../../../docs/guides/PHYSICS_GUIDE.md).
