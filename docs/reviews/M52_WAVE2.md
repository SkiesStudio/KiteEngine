# M52 Wave 2 appearance review

**Decision · HOLD (technical checks passed; awaiting independent visual review and `--reference` approval)**. R09 through R12 have implementation commits plus post-R12 cross-backend sampler, clipmap shadow, preview VSM isolation, and capture-automation fixes. See the [measurement extract](M52_WAVE2_EVIDENCE.json), [acceptance contract](../milestones/MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/ARCHITECTURE.md#4-appearance-and-interaction) and [plan](../milestones/MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/PLAN.md). Raw local captures, source copy, masks, depth, manifests and logs are in the sibling directory `../KiteEngine-Evidence/M52/Wave2` (`final-rev-20261213-191440` for the single-revision run) outside the build tree. The evidence extract records file hashes. Licensed textures stay local.

## What to compare

Use the supplied UE sphere to judge the material preview qualitatively. Compare ground with ground under matching conditions. Keep Fab for art direction. A sphere's center is viewed close to normal incidence. Shallow angles reveal occlusion, parallax and changes to the actual mesh boundary. Additional foliage, lighting and contact shadows in a map can change perceived depth. No matched UE project, map capture, camera or light data was available. These measurements compare Kite configurations only.

## Implementation and scope

- R09 adds opt-in physical UV mapping per preview with independent U and V. A 0.85 m tile on the 1 m plane gives 1.17647 repeats. The 1 m radius sphere uses 7.39198 by 3.69599 repeats along the equator and meridian. Noninteger repeats can leave a seam. Fitting the seam changes scale. Pole stretching remains. Graph previews need a UVTiling float2 input. CPU mesh checks cover 24 poses.
- R10 fixes the primary key selection and locks the calibration rig at exposure 1 with sRGB transfer. Synthetic fixtures separate direct, environment, specular and final lighting. The emissive color control checks transfer only.
- R11 restores material AO on both visibility routes, applies cavity attenuation once and combines detail normals using reoriented normal mapping. The packed detail path excludes foliage and sheen. VSM passes retain their declared resources across warmup frames.
- R12 and post-R12 fixes:
  - Isolate VSM state by panel for measured previews (`PreviewShadowView.hpp`), requesting a 16 MB pool and retiring the view on shutdown, and enable VSM for measured physical-scale previews even when tessellation is disabled (`MaterialPreviewEnvironment.cpp`) so POM and tessellated ground captures use the same shadow route.
  - Add `SamplerTrilinearRepeatIndex = 5` (`RHIBindless.hpp`/`.cpp`) and select it in `VisMaterialEvaluate.hlsl` on tessellated materials with explicit height maps, aligning D3D12/Vulkan mip selection on displaced surfaces.
  - Replace coarse `SampleLevel` terrain material sampling with analytic ray-plane `SampleGrad` and remove duplicate POM albedo darkening in `TerrainHeightfieldVis.hlsl`.
  - Fix `CSRenderTerrainVSMShadows` (`TerrainShadowDepth.hlsl`) from Reversed-Z + `InterlockedMax` to forward light depth (`0.0 -> 1.0`) + `InterlockedMin`, restoring terrain clipmap VSM self-shadowing, and isolate VSM residency per origin in `Test_M49TerrainClipmapRendering.cpp` `Test C` (`LWC 0 vs 16000m PSNR = 100 dB`).
  - Extend `EditorLayer.hpp` and `VisualCapture.cpp` (`capture_depth`, `capture_material`, `assert_scene_state`, `studio_from_flat`, `instance_from_flat`, `instance_roundtrip`, `studio_solo_texture`) and add `scripts/m52_field.py` for disposable Daylight Field, Mesh Terrain, Clipmap Terrain, and UI roundtrip verification.

## Observations

Release on RTX 3070 at a single revision (`final-rev-20261213-191440`):
- Scoped CTest suites: **7/7** CPU & architecture checks (`ArchitectureBoundaryChecks`, `KiteM49TerrainClipmapRenderingTests`, and all 5 `KiteM51*Tests`) and **6/6** dual-backend GPU checks (`KiteM49TerrainClipmapRenderingTests_GPU` + all 5 `KiteM51*Tests_GPU`) passed with zero `[NRI Error]`.

| Measurement | Result |
| --- | --- |
| Synthetic gallery, 36 pairs at 1024 square | **Passed** (`Numerical failures []`). Minimum D3D12↔Vulkan PSNR **47.385 dB** (≥ 45), minimum SSIM **0.999893** (≥ 0.99). |
| Linear cards | Maximum gray error **0.00006836**. White exact. Display within **0.854** codes. |
| Indirect AO control | DX12 `[1.000, 0.749, 0.501]`, Vulkan `[1.000, 0.749, 0.501]` against `[1.000, 0.751, 0.502]`. |
| Grass 4K, measured Asset sphere, frame 12 | **Passed**. PSNR **47.531 dB** (≥ 45), SSIM **0.999809** (≥ 0.99), max RGB difference 55 codes, `coverageDelta = 0`, max reversed depth delta `1.768e-6`. Both logs confirm `VisibilityIndexedIndirect` with `184,018` generated triangles. |
| Ground, elevation 85 degrees (POM vs Tess) | **Passed**. `maxFlatErrorMm = 0.000285 mm` (< 0.1). P05 to P95 height `-3.30` to `+4.16 mm` on both backends; `525,697` (DX12) / `525,699` (Vulkan) pixels changed > 1 mm; `maskDelta = 2,224`. |
| Ground, elevation 15 degrees (POM vs Tess) | **Passed**. `maxFlatErrorMm = 0.002705 mm` (< 0.1). P05 to P95 height `-3.10` to `+4.22 mm` on both backends; `161,337` of `237,951` common pixels changed > 1 mm; `maskDelta = 4,085`. |
| Daylight Field (`m52_field.py`), 49 poses | `errors=0`, `failedViews=0` on DX12 (`okViews=238`) and Vulkan (`okViews=238`). Stochastic GTAO/SSR active (`fxaa=off`, `taa=off`); D3D12↔Vulkan min PSNR `33.420 dB`, min SSIM `0.983989`. |
| Terrain Mesh + Clipmap (`m52_field.py`), 76 poses | `errors=0`, `failedViews=0` on DX12 (`okViews=401`) and Vulkan (`okViews=399`). Clipmap shadowed vs unshadowed mean luma delta `+0.005314` (DX12) / `+0.005320` (Vulkan), matching Mesh terrain `+0.005042` / `+0.005041`. (`mesh_walk_03` had a 1-frame `wait 2` worker phase offset between backends.) |
| Editor UI roundtrip (`ui-dx12` / `ui-vulkan`) | **Passed** (`errors=0`, `failedViews=0`, `okViews=120` each): Play/Stop state assertions, Asset sphere/plane switch, Flat→Instance (`VISUAL_INSTANCE_ROUNDTRIP`, `instance` vs `changed` maxCode 187, `MaterialInstanceEditorPanel` DX12↔VK PSNR `54.91 dB`), Flat→Studio graph, plane switch, and Solo Texture node (`studio_plane` vs `node` maxCode 127/113; `studio_plane` vs `restored` maxCode 0). |

Ground results agree to the precision shown on DX12 and Vulkan. A 1 m plane uses a 0.85 m tile, 1.4 m camera distance and 45 degree vertical FOV. Reconstructed height uses the ratio of displaced and flat view distances along a common camera ray. The flat control deviated by less than 0.003 mm. The near edge is straight with POM and visibly uneven with displacement. Synthetic captures use the shared Studio configuration on the main renderer; `AssetPreviewPanel` continues to auto-orbit without a locked camera pose (`ui_sphere` DX12↔VK `23.20 dB`).

## Reproduction

Use a fresh output directory and an isolated copy of the Wave 1 Grass reference project with the material and maps matching the hashes. Run GPU jobs serially. The Python checker requires NumPy and Pillow (`uv run --with numpy --with pillow python ...`). From the repository root, wrap commands with the project watchdog. The gallery directory must not already exist.

```powershell
$root = (Resolve-Path ../KiteEngine-Evidence/M52/Wave2).Path
$out = Join-Path $root ("run-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $out | Out-Null
Copy-Item -LiteralPath "$root/Grass" -Destination "$out/Grass" -Recurse
function Invoke-MaterialCheck {
    param([string[]]$Cmd)
    $exe = $Cmd[0]; $rest = $Cmd[1..($Cmd.Count - 1)]
    python scripts/run_with_watchdog.py --inactivity-timeout 120 -- $exe @rest
    if ($LASTEXITCODE -ne 0) { throw "Check failed with exit code $LASTEXITCODE" }
}
Invoke-MaterialCheck @("build/Tests/Release/KiteM51StudioPreviewTests.exe", "--gallery", "$out/gallery")
Invoke-MaterialCheck @("uv", "run", "--with", "numpy", "--with", "pillow", "python", "scripts/m52_gallery.py", "$out/gallery")
foreach ($api in 'dx12','vulkan') {
    $base = @("--rhi=$api", '--project', "$out/Grass/Reference.kiteproj",
        '--verify-material-preview', "$out/Grass/Content/materials/Grass_Patchy.kiteasset", '--measured-grass')
    $on = @('--tess', '--expect-geometry', 'VisibilityIndexedIndirect')
    $off = @('--no-tess', '--expect-geometry', 'VisibilityTaskMesh')
    Invoke-MaterialCheck (@("build/Editor/Release/KiteEditor.exe") + $base + $on + @("--output", "$out/${api}7.png"))
    foreach ($pose in 'front','low') {
        Invoke-MaterialCheck (@("build/Editor/Release/KiteEditor.exe") + $base + @("--ground-$pose") + $off + @("--output", "$out/$api${pose}off.png"))
        Invoke-MaterialCheck (@("build/Editor/Release/KiteEditor.exe") + $base + @("--ground-$pose") + $on + @("--output", "$out/$api${pose}on.png"))
    }
    Invoke-MaterialCheck @("uv", "run", "--with", "numpy", "--with", "pillow", "python", "scripts/m52_gallery.py", $out, "--ground", $api)
}
Invoke-MaterialCheck @("uv", "run", "--with", "numpy", "--with", "pillow", "python", "scripts/m52_gallery.py", $out, "--asset-pair", "7")
```

## Remaining acceptance work

1. Independent visual review of the candidate gallery, Grass 4K sphere, ground relief, Field, Terrain, and UI captures; supply an approved baseline directory via `--reference` once signed off.
2. Wave 3 (`R13`–`R16` frame budget recovery & quality presets), Wave 4 (`R17`–`R20` authoring, or post-R16 deferral decision), and Wave 5 (`R21`–`R24` open-world integration & release).
