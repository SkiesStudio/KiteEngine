---
name: kite-media-import
description: >-
  Headless CLI workflow for validating and importing Audio (.wav/.mp3/.ogg/.flac),
  standalone Textures/HDRIs/IES/ColorLUTs, VFX Vector Fields (.fga), and generating
  PhysicsMaterial presets via KiteCooker import-media.
---

# Importing Media, VFX Vector Fields & Physics Materials (`KiteCooker import-media`)

Read [`MEDIA_IMPORT_GUIDE.md`](../../../docs/guides/MEDIA_IMPORT_GUIDE.md) for full details. Always wrap CLI calls with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`.

## Quick Runbook

- **Audio / HDRI / IES / LUT / `.fga` VectorField (`--kind auto`):**
  ```powershell
  python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-media `
    --project Samples\Sandbox\Sandbox.kiteproj --source "D:\SFX\Hit.wav" --format json
  ```
- **Standalone texture + `TextureDescriptor` `.kiteasset` + optional downscale:**
  ```powershell
  python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-media `
    --project Samples\Sandbox\Sandbox.kiteproj --source "D:\Textures\Mask.png" --descriptor --tex-type Data --max-res 2048 --format json
  ```
- **Author `PhysicsMaterial` `.kiteasset` preset:**
  ```powershell
  python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-media `
    --project Samples\Sandbox\Sandbox.kiteproj --kind physics-material --name WetMud --friction 0.85 --restitution 0.1 --surface-tag Mud --format json
  ```
