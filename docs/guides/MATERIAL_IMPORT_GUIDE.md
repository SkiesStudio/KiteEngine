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

### Assign Directly to a Scene Entity (e.g. Floor `Plane`)
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- .\build\Tools\KiteCooker\Release\KiteCooker.exe import-material `
  --project Samples\Sandbox\Sandbox.kiteproj `
  --source "D:\WorkSpace\SkiesStudio\Grass-b955074d" `
  --name Grass_Patchy --max-res 2048 `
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

## 5. KiteEditor Interactive Parity

1. Right-click empty space in **Content Browser** -> **Import External Asset -> PBR Material Pack (Folder)...**, or drag-drop a material/texture folder directly onto the Editor window.
2. Adjust Material Name, **Downscale Oversized Textures (<= 2048px PNG)**, **UV Tiling**, and **Surface Type**, inspect the live detected `TextureMode` & slot preview, then click **Convert & Import**.
3. Drag the resulting `materials/<Name>.kiteasset` onto any entity in the Viewport or onto the Material slot in the Inspector.
