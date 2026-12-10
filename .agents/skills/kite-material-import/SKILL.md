---
name: kite-material-import
description: >-
  Headless CLI workflow for importing PBR texture packs, Fab/Quixel surface
  materials (_B/_N/_ORM/_BaseColor), MaterialInstance variants, and scene
  material assignments via KiteCooker import-material.
---

# Importing PBR Materials & Texture Sets (`KiteCooker import-material`)

Always check [`MATERIAL_IMPORT_GUIDE.md`](../../../docs/guides/MATERIAL_IMPORT_GUIDE.md) for PBR slot rules and `ForwardPBR` conventions. Wrap all CLI calls with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`.

## Key Rules

- Handles both **pure texture-sets** (no `.gltf`/`.fbx`) and **Fab/Quixel surface folders** (`.gltf` swatch + `Textures/T_*_B.png`, `_N.png`, `_ORM.png`).
- Produces `materials/<Name>.kiteasset` (`# KiteFileIdentity` + `Material { ... }`, or `MaterialInstance` when `--parent` is supplied) and `textures/<Name>/*`.
- Pass `--max-res 2048` to cleanly downscale `4K`/`8K` maps into `<= 2048` RGBA8 `.png` files matching the default `Development` cook profile without `LINT_OVERSIZED_TEXTURE_WILL_DOWNSCALE` warnings.

## Quick Runbook

1. **Dry-run preview (`--dry-run --format json`):**
   ```powershell
   python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-material `
     --project Samples\Sandbox\Sandbox.kiteproj --source "D:\Textures\SurfacePack" --name MySurface --max-res 2048 --dry-run --format json
   ```
2. **Execute material creation (plus optional `--uv-tiling`, `--surface`, `--scene`, `--entity`):**
   ```powershell
   python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-material `
     --project Samples\Sandbox\Sandbox.kiteproj --source "D:\Textures\SurfacePack" --name MySurface --max-res 2048 --format json
   ```
3. Verify `"status":"pass"`, `"textureMode"` (`PackedORM` or `SeparateMaps`), and `"lintErrorCount":0`.
