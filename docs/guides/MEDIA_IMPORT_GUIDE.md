# KiteEngine Media & Utility Asset Import Guide

> **Scope:** Validated ingestion of Audio (`.wav`, `.mp3`, `.ogg`, `.flac`), standalone Textures (`.png`, `.jpg`, `.tga`, `.bmp`, `.webp`), HDRI/EXR skies (`.hdr`, `.exr`), `.ies` photometric light profiles, `.cube` 3D Color LUTs, VFX Vector Fields (`.fga`), and Physics Surface Materials (`PhysicsMaterial` `.kiteasset`) via `MediaImporter` / `KiteCooker import-media`.
> **Router:** See [`ASSET_IMPORT_GUIDE.md`](ASSET_IMPORT_GUIDE.md) for 3D models (`import-model`), PBR surface materials (`import-material`), and skeletal/animation (`import-animation`).

---

## 1. AI Fast Path

1. **Always validate raw media with `import-media`** instead of blind file copies:
   - **Audio:** validates container signatures (`RIFF/WAVE`, `OggS`, `fLaC`, `ID3`/MPEG sync) and reads WAV sample rate/channels before copying into `audio/`.
   - **VectorField (`.fga`):** parses voxel grid dimensions (`SizeX × SizeY × SizeZ`) via `ParticleVectorFieldData::LoadFromFile` before placing in `vfx/`.
   - **Images / HDRI:** probes image headers (`ProbeImageInfo`), optionally downscales oversized 8-bit textures (`--max-res`), and optionally generates `TextureDescriptor` `.kiteasset` companions (`--descriptor`).
2. **Use `--kind physics-material`** to author headless Jolt surface presets (`Friction`, `Restitution`, `Density`, `SurfaceTag`) without manual text editing (`PhysicsMaterial::Save`).

---

## 2. Default Output Mapping (`--kind auto`)

| Detected / Forced Kind | Source Extensions | Default Destination | Validation / Extra Output |
| :--- | :--- | :--- | :--- |
| `audio` | `.wav`, `.mp3`, `.ogg`, `.flac` | `audio/<Name><ext>` | Container signature check + WAV `Hz`/`ch` telemetry |
| `texture` | `.png`, `.jpg`, `.jpeg`, `.tga`, `.bmp`, `.webp` | `textures/<Name><ext>` | `ProbeImageInfo`, optional `--max-res` downscale, optional `.kiteasset` `TextureDescriptor` |
| `hdri` | `.hdr`, `.exr` | `lighting/<Name><ext>` | `ProbeImageInfo` + optional `CubemapHDR` `TextureDescriptor` |
| `ies` | `.ies` | `lighting/<Name>.ies` | Photometric light profile placement |
| `lut` | `.cube` | `lighting/<Name>.cube` | Color grading 3D LUT placement |
| `vectorfield` | `.fga` | `vfx/<Name>.fga` | `ParticleVectorFieldData::LoadFromFile` grid parse |
| `physics-material` | *(no `--source` needed)* | `physics/<Name>.kiteasset` | Serializes `PhysicsMaterial` with `# KiteFileIdentity` |

---

## 3. Quick CLI Examples (`KiteCooker import-media`)

### Audio Import
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-media `
  --project Samples\Sandbox\Sandbox.kiteproj `
  --source "D:\SFX\Impact_Wood.wav" --format json
```

### Standalone Normal Texture + Descriptor + 2K Cap
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-media `
  --project Samples\Sandbox\Sandbox.kiteproj `
  --source "D:\Textures\Brick_Normal.png" `
  --descriptor --tex-type NormalMap --max-res 2048 --format json
```

### VFX Vector Field (`.fga`)
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-media `
  --project Samples\VFXDemo\VFXDemo.kiteproj `
  --source "D:\VFX\SwirlWind.fga" --format json
```

### Generate a Physics Surface Material Preset
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-media `
  --project Samples\Sandbox\Sandbox.kiteproj `
  --kind physics-material --name WetMud `
  --friction 0.85 --restitution 0.10 --density 1650 --surface-tag Mud --format json
```

---

## 4. CLI Options Reference (`import-media`)

| Option | Purpose | Default |
| :--- | :--- | :--- |
| `--project <path.kiteproj>` | Target project file (**required**) | — |
| `--source <file>` | Source media file (required except for `--kind physics-material`) | — |
| `--kind <auto\|audio\|texture\|hdri\|ies\|lut\|vectorfield\|physics-material>` | Explicit media pipeline or extension auto-detection | `auto` |
| `--name <identifier>` | Output asset base name | Source file stem |
| `--output <relPath>` | Exact output path relative to `AssetDirectory` | Canonical folder (`audio/`, `textures/`, `lighting/`, `vfx/`, `physics/`) |
| `--descriptor` | Generate companion `TextureDescriptor` `.kiteasset` (`texture`/`hdri`) | Disabled |
| `--tex-type <Color\|NormalMap\|Data\|CubemapHDR>` | Override `TextureDescriptor::Type` | Auto |
| `--max-res <px>` | Cap max texture dimension (downscales 8-bit images to PNG) | `0` (preserve original) |
| `--friction` / `--restitution` / `--density` / `--surface-tag` | Properties for `--kind physics-material` | `0.5`, `0.0`, `1000.0`, `"Default"` |
| `--skip-existing` / `--engine-plugins <dir>` / `--no-lint` / `--dry-run` / `--format <text\|json>` | Idempotency, linting, JSON (`schemaVersion: 1`, `importer: "media"`) | Overwrite, Lint enabled, `text` |

---

## 5. KiteEditor Interactive Parity

1. Right-click in **Content Browser** -> **Import External Asset -> Media (Audio / Texture / HDRI / IES / LUT / .fga)...** or drag any supported file onto KiteEditor.
2. Editor delegates directly to `Kite::MediaImporter::Import(...)` to validate headers, place into the hovered Content Browser directory (or default domain subfolder), and refresh thumbnails.
