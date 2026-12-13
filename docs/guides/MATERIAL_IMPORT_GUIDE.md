# KiteEngine Material & PBR Texture-Set Import Guide

> **Scope:** Authoring reusable standalone `Material` (`.kiteasset`), `MaterialInstance` (`.kiteasset`), and copied PBR texture sets from raw texture folders, Quixel/Fab surface packs, or explicit texture maps via `MaterialImporter` / `KiteCooker import-material`.
> **Router & System Guide:** See [`ASSET_IMPORT_GUIDE.md`](ASSET_IMPORT_GUIDE.md) for other asset domains (`import-model`, `import-animation`, `import-media`), and [`MATERIAL_SYSTEM_GUIDE.md`](MATERIAL_SYSTEM_GUIDE.md) for using Materials, `POM` / Nanite `Displacement`, and Terrain surface layers (plus the proposed **M51** Height-map auto-ingest roadmap).

---

## 1. AI Fast Path

1. **Do NOT use `KiteCooker import-model` for texture-only packs or Fab surface swatches.** Pure texture packs fail model discovery, and Fab surface glTF packs only contain a 4-vertex preview plane. Use `KiteCooker import-material` instead.
2. **Outputs:** By default, `import-material` copies mapped PBR textures into `textures/<Name>/` and writes a canonical `# KiteFileIdentity` `Material { ... }` asset at `materials/<Name>.kiteasset` via `Material::Save()` (not a Prefab or Mesh).
3. **`ForwardPBR.hlsl` multiplier rule:**
   - When `RoughnessMap` or `PackedORM` is bound (`shadingMode 5` / `6`), the shader multiplies `orm.g * Roughness` (or `RoughnessMap * Roughness`). `MaterialImporter` sets `Roughness = 1.0` automatically so maps are not halved.
   - When `PackedORM` (`TextureMode = PackedORM`) is bound, `orm.b * Metallic` scales metalness; `MaterialImporter` sets `Metallic = 1.0` automatically (dielectric surfaces with `orm.b == 0` stay non-metallic). Override with `--metallic-val` / `--roughness-val` when needed.
4. **Preventing 4K Development Lint Warnings:** Default `Development` cook profile caps textures at `MaxTextureResolution = 2048` (`LINT_OVERSIZED_TEXTURE_WILL_DOWNSCALE`). Pass `--max-res 2048` to cleanly box-downscale (gamma-correct sRGB for Albedo/Emissive, vector-renormalized for Normal) oversized maps into lossless RGBA8 `.png` files on import.

---

## 2. Supported PBR Naming Conventions & Slot Detection

`AssetImportCommon::ClassifyTextureSlot` scans separator-split lowercase stem tokens (excluding `previews/` folders, thumbnails, and popup grids):

| Slot | Recognized Full Tokens | Fab/Quixel Short Suffixes (`T_*_<Res>_<Suffix>`) |
| :--- | :--- | :--- |
| **`ORM`** | `orm`, `arm`, `occlusionroughnessmetallic`, `roughnessmetallic` | `..._ORM` |
| **`Albedo`** | `basecolor`, `albedo`, `diffuse`, `diff`, `color`, `col`, `bc` | `..._B` |
| **`Normal`** | `normalgl`, `normaldx`, `normal`, `nrm`, `nor`, `norm` | `..._N` |
| **`Roughness`** | `roughness`, `rough`, `rgh` | `..._R` |
| **`Metallic`** | `metallic`, `metalness`, `metal`, `met` | `..._M` |
| **`AO`** | `ambientocclusion`, `occlusion`, `ao` | — |
| **`Emissive`** | `emissive`, `emission`, `emit` | `..._E` |
| **`Height`** | `height`, `displacement`, `disp`, `bump`, glTF HeightTexture metadata | `..._H`, `..._D` (Fab suffix context) |
| *Auxiliary (skipped by default)* | `cavity`, `fuzz`, `gloss`, `specular`, `curvature`, `opacity`, `alpha`, `mask`, `transmission`, `thumbnail`, `preview` | `..._T`, `..._C`, `..._S`, `..._G` |

Use the extracted pack root containing JSON, glTF and textures for calibrated displacement. Check the resolved Height source and `synthesizedHeightFromNormal` in the JSON report. A generated height has different provenance from a supplied displacement map. Read [slot discovery](../../Engine/Cooker/src/AssetImportCommon.cpp#L285) and [height generation](../../Engine/Cooker/src/MaterialImporter.cpp#L511) for details.

> If a folder contains both `ORM` and individual `Roughness`/`Metallic`/`AO` maps, separate maps take precedence unless `--orm` is passed explicitly.

---

## 3. Quick CLI Workflows (`KiteCooker import-material`)

### Fab/Quixel Surface Pack -> `materials/*.kiteasset`
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-material `
  --project Samples\Sandbox\Sandbox.kiteproj `
  --source "D:\WorkSpace\SkiesStudio\Mossy_Ground-00f12ffe" `
  --name Mossy_Ground --uv-tiling 4,4 --max-res 2048 --format json
```

### Pure Texture-Set Pack -> `SeparateMaps` Material
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-material `
  --project Samples\Sandbox\Sandbox.kiteproj `
  --source "D:\WorkSpace\SkiesStudio\Grass-2f4c8d27" `
  --name Grass_Wild --max-res 2048 --format json
```

### Rehearse a reference refresh

Use the extracted folder with the glTF, metadata and textures. For pcciV0, look for Height from glTF, synthesis off, a 0.85 m square tile, 0.030939 m displacement, 0.036399 UV amplitude and 0.506807 center. Standalone height is linear R. Only declared packed ORM uses alpha codes 0–250. Codes 251–254 are reserved and 255 indicates absent height. Review `unitWarning` when metadata units are ambiguous.

Run this from the repository root with a fresh output directory outside build. This command only writes a disposable project and evidence. The original material is read-only.

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- python scripts/m52_reference_import.py --source ../Assets/Grass-b955074d/gltf/high/grass_pcciv0_4k_ue_high_extracted --name Grass_Patchy --original Samples/Sandbox/Content/materials/Grass_Patchy.kiteasset --out ../KiteEngine-Evidence/M52/Wave1/reference-new
```

The tool compares dry-run decisions with two real imports, lints each generated and merged result, compares output hashes and restores the staged material byte for byte. Inspect verified.json, candidate.bin and the raw import logs. Raw cooker UUIDs belong to the generated files. The candidate keeps the original UUID, UV transforms, relief calibration and all non-map settings. Review map bindings and texture mode as importer-owned fields. Accepting new calibration or replacing an authored map requires a separate review. Only canonical standalone assets are supported here. This command never publishes the candidate.

### Assign directly to a disposable scene after reviewing the dry run
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-material `
  --project Samples\Sandbox\Sandbox.kiteproj `
  --source "D:\WorkSpace\SkiesStudio\Assets\Grass-b955074d\gltf\high\grass_pcciv0_4k_ue_high_extracted" `
  --name Grass_Reference --max-res 2048 --auto-relief --dry-run --format json `
  --scene scenes\Test.kitescene --entity Plane
```

### Create a `MaterialInstance` Inheriting a Master Material Graph
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-material `
  --project MyGame\MyGame.kiteproj `
  --source "D:\Textures\BarkPack" `
  --name OakBark_Inst --parent builtin://materials/M_StandardPBR
```

---

## 4. CLI Options Reference (`import-material`)

| Option | Purpose | Default |
| :--- | :--- | :--- |
| `--project <path.kiteproj>` | Target project file (**required**) | — |
| `--source <dir_or_file>` | Texture folder or file (optional when explicit map flags are passed) | — |
| `--name <identifier>` | Output material name | Sanitized folder/file stem |
| `--prefer-res <token>` | Preferred resolution token (`1k`, `2k`, `4k`, `8k`) | `2k` |
| `--max-res <px>` | Downscale maps exceeding `<px>` to RGBA8 PNG (`2048` matches Dev lint) | `0` (preserve source size) |
| `--material <relPath>` | Output `.kiteasset` relative to `AssetDirectory` | `materials/<Name>.kiteasset` |
| `--texture-dir <relDir>` | Destination texture folder relative to `AssetDirectory` | `textures/<Name>` |
| `--albedo`, `--normal`, `--roughness`, `--metallic`, `--ao`, `--emissive`, `--orm`, `--height` | Explicit slot overrides | Auto-discovered |
| `--height-from-normal` / `--auto-relief` | Synthesize from a normal if H is absent. Auto relief also selects relief defaults. | Off |
| `--height-scale` / `--disp-mag` / `--disp-center` | Override UV parallax amplitude, displacement in meters and neutral height. | Pack metadata or material defaults |
| `--pack-orm-height-alpha` | Store height in ORM alpha. | Off |
| `--normal-convention auto` / `--flip-normal-y` | Detect the normal convention or request a Y flip. | Inspect the resolved value |
| `--parent <mat.kiteasset>` | Inherit Master Graph / MaterialInstance (emits `AssetKind::MaterialInstance`) | Standalone `ForwardPBR` `Material` |
| `--uv-tiling <u,v>` / `--uv-offset <u,v>` | UV scale & offset | `(1,1)` / `(0,0)` |
| `--surface <Opaque\|Cutout\|Transparent\|Additive>` | Surface blend mode | `Opaque` |
| `--cull <Back\|Front\|None>` | Face culling (`None` = Two-Sided) | `Back` |
| `--alpha-cutoff <0..1>` | Alpha-test threshold for `Cutout` | `0.5` |
| `--normal-strength <f>` / `--albedo-color <r,g,b,a>` | Scalar material controls | `1.0` / `1,1,1,1` |
| `--roughness-val <f>` / `--metallic-val <f>` | Override auto shader multipliers | Auto (`1.0` when mapped) |
| `--descriptors` | Also emit `TextureDescriptor` `.kiteasset` files next to textures | Disabled |
| `--scene <path.kitescene> --entity <Tag>` | Assign material to a matching entity in target scene | Disabled |
| `--copy-all-textures` / `--skip-existing` | Copy auxiliary maps / reuse existing files | Disabled / Overwrite |
| `--engine-plugins <dir>` / `--no-lint` / `--dry-run` / `--format <text\|json>` | Validation & output formatting | Lint enabled, `text` |

---

### Graph parallax and depth

For StandardPBR, Clearcoat and Subsurface, enable POM and supply a height source before using the static switch `EnablePOMPixelDepthOffset`. It defaults to off. `PixelDepthOffsetScale` defaults to 1. A depth-writing graph uses forward rasterization in Visibility scenes and skips the regular depth prepass. This can affect render cost. Use geometry displacement for an actual change in silhouette.

## 5. KiteEditor Interactive Parity

1. Right-click empty space in **Content Browser** -> **Import External Asset -> PBR Material Pack (Folder)...**, or drag-drop a material/texture folder directly onto the Editor window.
2. Adjust Material Name, **Downscale Oversized Textures (<= 2048px PNG)**, **UV Tiling**, and **Surface Type**, inspect the live detected `TextureMode` & slot preview, then click **Convert & Import**.
3. Drag the resulting `materials/<Name>.kiteasset` onto any entity in the Viewport or onto the Material slot in the Inspector.
