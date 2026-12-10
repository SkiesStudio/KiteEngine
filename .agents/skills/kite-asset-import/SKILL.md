---
name: kite-asset-import
description: >-
  Router skill for importing external assets into KiteEngine via KiteCooker CLI
  (import-model, import-material, import-animation, import-media). Activate whenever
  an asset import request spans multiple types or needs routing to the right domain
  skill and documentation guide.
---

# KiteEngine Asset Import Router

Route the task to the matching focused sub-skill and guide instead of loading unrelated conventions:

| Asset Type | Use Command | Read Skill + Guide |
| :--- | :--- | :--- |
| **Static 3D Models / Mesh Packs / Prefabs** (`.fbx`, `.glb`, `.gltf`, `.obj`) | `KiteCooker import-model` *(alias: `import`)* | [`kite-model-import`](../kite-model-import/SKILL.md) · [`MODEL_IMPORT_GUIDE.md`](../../../docs/guides/MODEL_IMPORT_GUIDE.md) |
| **PBR Materials & Texture Packs** (texture-sets, Fab/Quixel `_B/_N/_ORM` swatches, `MaterialInstance`) | `KiteCooker import-material` | [`kite-material-import`](../kite-material-import/SKILL.md) · [`MATERIAL_IMPORT_GUIDE.md`](../../../docs/guides/MATERIAL_IMPORT_GUIDE.md) |
| **Rigged Characters & Animation Clips** (`Skeleton`, `SkeletalMesh`, `.skelgeom`, `AnimationClip`) | `KiteCooker import-animation` | [`kite-animation-import`](../kite-animation-import/SKILL.md) · [`ANIMATION_IMPORT_GUIDE.md`](../../../docs/guides/ANIMATION_IMPORT_GUIDE.md) |
| **Audio, Single Textures, HDRIs, IES, LUTs, `.fga` Vector Fields, `PhysicsMaterial`** | `KiteCooker import-media` | [`kite-media-import`](../kite-media-import/SKILL.md) · [`MEDIA_IMPORT_GUIDE.md`](../../../docs/guides/MEDIA_IMPORT_GUIDE.md) |

## Non-Negotiable Rules

1. Never modify Engine C++ code or hand-edit `.kitescene`/`.kitebin` solely to import assets.
2. Ensure `.\build\Tools\KiteCooker\Release\KiteCooker.exe` is built (`cmake --build build --config Release --target KiteCooker -j 8`).
3. Always wrap CLI & test runs with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` and inspect `--dry-run --format json` before modifying project assets.
4. Full architecture index: [`ASSET_IMPORT_GUIDE.md`](../../../docs/guides/ASSET_IMPORT_GUIDE.md).
