# M52 Wave 2 appearance review

**Decision · HOLD**. R09 through R12 have implementation commits. R12 is open. See the [measurement extract](M52_WAVE2_EVIDENCE.json), [acceptance contract](../milestones/MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/ARCHITECTURE.md#4-appearance-and-interaction) and [plan](../milestones/MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/PLAN.md). Raw local captures, source copy, masks, depth, manifests, logs and index.html are in the sibling directory `../KiteEngine-Evidence/M52/Wave2` outside the build tree. The evidence extract records file hashes. Licensed textures stay local.

## What to compare

Use the supplied UE sphere to judge the material preview qualitatively. Compare ground with ground under matching conditions. Keep Fab for art direction. A sphere's center is viewed close to normal incidence. Shallow angles reveal occlusion, parallax and changes to the actual mesh boundary. Additional foliage, lighting and contact shadows in a map can change perceived depth. No matched UE project, map capture, camera or light data was available. These measurements compare Kite configurations only.

## Implementation and scope

- R09 adds opt-in physical UV mapping per preview with independent U and V. A 0.85 m tile on the 1 m plane gives 1.17647 repeats. The 1 m radius sphere uses 7.39198 by 3.69599 repeats along the equator and meridian. Noninteger repeats can leave a seam. Fitting the seam changes scale. Pole stretching remains. Graph previews need a UVTiling float2 input. CPU mesh checks cover 24 poses.
- R10 fixes the primary key selection and locks the calibration rig at exposure 1 with sRGB transfer. Synthetic fixtures separate direct, environment, specular and final lighting. The emissive color control checks transfer only. A sampled texture test and visual review of bright metal and dark soil remain separate.
- R11 restores material AO on both visibility routes, applies cavity attenuation once and combines detail normals using reoriented normal mapping. The packed detail path excludes foliage and sheen. VSM passes retain their declared resources across warmup frames.
- R12 isolates VSM state by panel for measured tessellated previews, requesting a 16 MB pool and retiring the view on shutdown. Unkeyed previews retain cascades. An explicit tessellation opt-out now overrides scene defaults. Earlier off captures failed the analytical plane check and were excluded.

## Observations

Release on RTX 3070. The targeted CTest runs passed 5/5 CPU and architecture checks and 5/5 GPU checks. The final opt-out change was followed by a 2/2 rerun of the Studio CPU and GPU tests and new off captures on both backends. The earlier gallery and sphere runs are retained, not a full rerun of every fixture at the final revision.

| Measurement | Result |
| --- | --- |
| Synthetic gallery g10, 36 pairs at 1024 square | Minimum PSNR 46.9885 dB and minimum global RGB SSIM 0.999882 on common foreground. No numerical failures. |
| Linear cards | Maximum gray error 0.00006836. White exact. Display within one code. |
| Indirect AO control | Ratios 1.000, 0.749, 0.501 against 1.000, 0.751, 0.502. |
| Grass 4K, measured Asset sphere, frame 12 | **Failed** PSNR 34.658 dB against 45. SSIM 0.996374. Max RGB difference 86 codes, identical coverage and maximum reversed depth delta 0.000001768. Both logs confirm indexed visibility and VSM. Color divergence remains unexplained. |
| Ground, elevation 85 degrees | P05 to P95 height from -3.30 to +4.16 mm. Coverage changed at 2,224 pixels. |
| Ground, elevation 15 degrees | P05 to P95 height from -3.10 to +4.22 mm. 161,337 of 237,951 common pixels changed height by more than 1 mm. Coverage changed at 4,085 pixels. |

Ground results agree to the precision shown on DX12 and Vulkan. A 1 m plane uses a 0.85 m tile, 1.4 m camera distance and 45 degree vertical FOV. Reconstructed height uses the ratio of displaced and flat view distances along a common camera ray. The flat control deviated by less than 0.003 mm. The near edge is straight with POM and visibly uneven with displacement. Shadow routes also differ between these captures, so brightness changes cannot be attributed to geometry alone. Coverage change between modes is a diagnostic, not an error against an approved reference.

## Reproduction

Use a fresh output directory and an isolated copy of the Wave 1 Grass reference project with the material and maps matching the hashes. Run GPU jobs serially. The Python checker requires NumPy and Pillow. From the repository root, wrap commands with the project watchdog. The gallery directory must not already exist.

```powershell
$root = (Resolve-Path ../KiteEngine-Evidence/M52/Wave2).Path
$out = Join-Path $root ("run-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $out
Copy-Item -LiteralPath "$root/Grass" -Destination "$out/Grass" -Recurse
function Invoke-MaterialCheck {
    python scripts/run_with_watchdog.py --inactivity-timeout 120 -- @args
    if ($LASTEXITCODE -ne 0) { throw "Check failed with exit code $LASTEXITCODE" }
}
Invoke-MaterialCheck build/Tests/Release/KiteM51StudioPreviewTests.exe --gallery "$out/gallery"
Invoke-MaterialCheck python scripts/m52_gallery.py "$out/gallery"
foreach ($api in 'dx12','vulkan') {
    $base = @("--rhi=$api", '--project', "$out/Grass/Reference.kiteproj",
        '--verify-material-preview', "$out/Grass/Content/materials/Grass_Patchy.kiteasset", '--measured-grass')
    $on = @('--tess', '--expect-geometry', 'VisibilityIndexedIndirect')
    $off = @('--no-tess', '--expect-geometry', 'VisibilityTaskMesh')
    Invoke-MaterialCheck build/Editor/Release/KiteEditor.exe @base @on --output "$out/${api}7.png"
    foreach ($pose in 'front','low') {
        Invoke-MaterialCheck build/Editor/Release/KiteEditor.exe @base "--ground-$pose" @off --output "$out/$api${pose}off.png"
        Invoke-MaterialCheck build/Editor/Release/KiteEditor.exe @base "--ground-$pose" @on --output "$out/$api${pose}on.png"
    }
    Invoke-MaterialCheck python scripts/m52_gallery.py $out --ground $api
}
Invoke-MaterialCheck python scripts/m52_gallery.py $out --asset-pair 7
```

The last command returns nonzero for the recorded Grass result. Confirm frame 12 shadow and geometry routes in the logs. Ground and sphere camera constants in the checker assume the verification presets. Synthetic captures use the shared Studio configuration on the main renderer. They do not prove parity between editor surfaces.

## Remaining acceptance work

1. Isolate the Grass RGB delta with matched direct, indirect and sampled channel captures. Repeat the sphere and ground comparisons at one revision.
2. Complete the Studio, Asset, Instance, Scene and both supported Terrain paths. Include rock and foliage, grazing movement, distance transitions, seam and pole inspection, difference plots and interaction checks.
3. Review the candidate images and clips independently. Supply a separate approved directory via `--reference` for regression checks. No candidate was promoted. No performance or UE equivalence claim is implied.
