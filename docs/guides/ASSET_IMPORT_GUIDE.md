# KiteEngine External Asset Import Hub

> **Modular Importer Router:** KiteEngine splits headless and Editor asset ingestion into dedicated domain tools so humans and AI agents only load the exact flags and format conventions required for the asset type being imported.

---

## 1. Choose the Right Tool & Guide

| What You Are Importing | CLI Subcommand (`KiteCooker`) | Guide | AI Skill |
| :--- | :--- | :--- | :--- |
| **Static 3D Prop / Multi-Part Model** (`.fbx`, `.glb`, `.gltf`, `.obj`, `.kiteasset` + optional Prefab/Scene placement) | `KiteCooker import-model` *(alias: `import`)* | [**`MODEL_IMPORT_GUIDE.md`**](MODEL_IMPORT_GUIDE.md) | [`kite-model-import`](../../.agents/skills/kite-model-import/SKILL.md) |
| **PBR Surface Material / Texture Pack** (pure texture folder, Fab/Quixel `_B/_N/_ORM` surface pack, `MaterialInstance`) | `KiteCooker import-material` | [**`MATERIAL_IMPORT_GUIDE.md`**](MATERIAL_IMPORT_GUIDE.md) | [`kite-material-import`](../../.agents/skills/kite-material-import/SKILL.md) |
| **Skinned Character or Motion Clips** (`.fbx`, `.gltf`, `.glb` -> `Skeleton`, `SkeletalMesh`, `.skelgeom`, `AnimationClip`) | `KiteCooker import-animation` | [**`ANIMATION_IMPORT_GUIDE.md`**](ANIMATION_IMPORT_GUIDE.md) | [`kite-animation-import`](../../.agents/skills/kite-animation-import/SKILL.md) |
| **Audio, Standalone Textures, HDRIs, IES, LUTs, `.fga` Vector Fields, `PhysicsMaterial` Presets** | `KiteCooker import-media` | [**`MEDIA_IMPORT_GUIDE.md`**](MEDIA_IMPORT_GUIDE.md) | [`kite-media-import`](../../.agents/skills/kite-media-import/SKILL.md) |

> **Never hand-edit `.kitebin`, `.skelgeom`, or `.kitescene` binary/entity caches, and never modify C++ code solely to ingest external assets.** Both `KiteCooker` and `KiteEditor` (Content Browser context menu + file/folder drag-drop) execute the same C++ importers inside `Engine/Cooker`.

---

## 2. Authoritative Extension & Folder Standard

- **Project root**: `*.kiteproj`
- **Scenes**: `*.kitescene`
- **All authored assets**: `*.kiteasset` (`models/`, `materials/`, `prefabs/`, `characters/`, `animations/`, `physics/`, `foliage/`, etc.)
- **Generated / cached binaries** (never hand-edited): `.cache/*.kitebin`, `.skelgeom`, `Intermediate/`, `.kitetex`, `.kitephys`, `.kitehlod`, `.kitenav`, `.kitepak`

---

## 3. C++ Architecture & Source Index

| Component | Path | Responsibility |
| :--- | :--- | :--- |
| **Shared Infrastructure** | [`Engine/Cooker/include/Kite/AssetImportCommon.hpp`](../../Engine/Cooker/include/Kite/AssetImportCommon.hpp) | Project/VFS confinement, JSON escaping, Fab/Standard PBR slot detection, optional RGBA8 PNG downscaling, `AssetLinter` hook |
| **Model Importer** | [`Engine/Cooker/include/Kite/ModelImporter.hpp`](../../Engine/Cooker/include/Kite/ModelImporter.hpp) | Static meshes (`ModelPackage`), wired Prefabs, scene entity placement (`AssetImporter.hpp` delegates here) |
| **Material Importer** | [`Engine/Cooker/include/Kite/MaterialImporter.hpp`](../../Engine/Cooker/include/Kite/MaterialImporter.hpp) | `Material { ... }`, `MaterialInstance`, `TextureDescriptor`, `ForwardPBR` multiplier setup, scene slot assignment |
| **Animation Importer** | [`Engine/Cooker/include/Kite/AnimationImporter.hpp`](../../Engine/Cooker/include/Kite/AnimationImporter.hpp) | Headless wrapper over `Kite::SkeletalMeshImporter` (Character + Meshless Motion modes) |
| **Media Importer** | [`Engine/Cooker/include/Kite/MediaImporter.hpp`](../../Engine/Cooker/include/Kite/MediaImporter.hpp) | Audio container validation, image/HDRI/IES/LUT ingestion, `.fga` validation, `PhysicsMaterial` serialization |
| **Headless CLI** | [`Tools/KiteCooker/src/Main.cpp`](../../Tools/KiteCooker/src/Main.cpp) | `import-model` (`import`), `import-material`, `import-animation`, `import-media`, `lint`, `pack` |
| **Regression Tests** | [`Tests/src/Test_CookerLint_ModularImporters.cpp`](../../Tests/src/Test_CookerLint_ModularImporters.cpp) | End-to-end validation in `KiteCookerLintTests` |

---

## 4. Shared Validation Loop

1. Always dry-run first with `--dry-run --format json` (validates paths, slots, bone counts, and downscale plans before disk writes).
2. Confirm `"status":"pass"` and `"lintErrorCount":0` (`LINT_OVERSIZED_TEXTURE_WILL_DOWNSCALE` warnings are eliminated when `--max-res 2048` matches the default `Development` profile).
3. Wrap every build/CLI/test invocation with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`:
   ```powershell
   python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release -L cpu -j 8 -R "^(ReflectionAndSerializationTests|KiteCookerLintTests)$" --output-on-failure
   ```
