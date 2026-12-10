---
name: kite-animation-import
description: >-
  Headless CLI workflow for importing rigged skeletal characters (Skeleton,
  SkeletalMesh, .skelgeom, LODs, AnimatorController) and meshless AnimationClips
  from .fbx/.gltf/.glb sources via KiteCooker import-animation.
---

# Importing Skeletal Characters & Animation Clips (`KiteCooker import-animation`)

Read [`ANIMATION_IMPORT_GUIDE.md`](../../../docs/guides/ANIMATION_IMPORT_GUIDE.md) for all flags and `AssetLinter` rules. Always wrap CLI calls with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`.

## Quick Runbook

1. **Probe bones/submeshes/clips first (`--dry-run --format json`):**
   ```powershell
   python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-animation `
     --project Samples\AnimationDemo\AnimationDemo.kiteproj --source Samples\AnimationDemo\Source\Soldier_Unified.glb --dry-run --format json
   ```
2. **Import rigged character (`--mode character`, optional `--starter-controller`):**
   ```powershell
   python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-animation `
     --project MyGame\MyGame.kiteproj --source "D:\Characters\Hero.fbx" --name Hero --starter-controller --format json
   ```
3. **Import extra clips onto an existing Skeleton (`--mode motion --skeleton <relPath>`):**
   ```powershell
   python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-animation `
     --project MyGame\MyGame.kiteproj --source "D:\Mocap\Run.fbx" --mode motion --skeleton characters/Hero/Hero_Skeleton.kiteasset --format json
   ```
