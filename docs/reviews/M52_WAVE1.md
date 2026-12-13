# M52 Wave 1 · Import and shading verification

R05 through R08 passed the Wave 1 plan checks on the tested fixtures. M52 promotion remains on hold. The final renderer revision is `0b37a556`. This report covers Release, RTX 3070, Direct3D 12 and Vulkan. See the [plan](../milestones/MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/PLAN.md) for acceptance and [Wave 0](M52_WAVE0.md) for baseline exclusions.

## R05 and R08 · Reference import

The [reference workflow](../guides/MATERIAL_IMPORT_GUIDE.md#rehearse-a-reference-refresh) ran on a copy of Grass_Patchy using the full extracted pcciV0 pack. The glTF supplied H. Synthesis was off. Normal Y was inferred by height correlation. Metadata supplied a 0.85 m square tile, 0.030939 m displacement, 0.0363988 UV amplitude and 0.506807 center.

The dry run and both actual imports agreed on decisions. Each merged material passed Development lint with five reachable assets, zero warnings and zero errors. The output hashes matched across both passes. The workflow preserved UUID 17179294831698247018 and the existing authored settings including 0.03 m and 0.5 center. The candidate uses the new map bindings. The restored SHA-256 was a7b562475c2aa5c846d968dea8107a285116846d8bc50b3fdf15223502535c77. No Sandbox assets were changed. Direct cooker overwrite does not inherit the wrapper's protection. MaterialInstance migration and per-field ownership tracking remain separate work.

## R06 · Height routing

The previous terrain test selected the first output signature before finding a displacement pin. Removing synthetic relief exposed the failure on both backends. The fixture now requires successful bindless graph lowering and active displacement before shader audit.

At 1280×720 the two backends produced the same counts below. Interior depth differences exceed 1e-6 in reversed Z with both pixels covered. Coverage measures the symmetric difference between masks. Ramp controls use the same tessellated grid at zero center.

| Input | Reference | Interior depth pixels | Coverage pixels |
|---|---|---:|---:|
| H red ramp, constant alpha | Flat | 71,922 | 12,146 |
| H constant red, alpha ramp | Flat | 0 | 0 |
| Graph H red ramp | Flat | 71,922 | 12,146 |
| Graph H alpha ramp | Flat | 0 | 0 |
| Single-layer terrain red ramp | Flat atlas | 634,510 | 1,975 |
| Single-layer terrain alpha ramp | Flat atlas | 0 | 0 |
| ORM alpha ramp | Flat | 71,924 | 12,153 |
| Legacy RGB ORM with opaque alpha | Flat | 0 | 0 |
| Scene | Tessellation off | 65,287 | 1,006 |
| Terrain atlas | Tessellation off | 632,432 | 164 |

The [readback manifest](M52_WAVE1_GEOMETRY.json) includes SHA-256 for each input and reference. With matched UV transforms and two-sided culling, graph and standalone depth buffers agree byte for byte per backend. The initial culling mismatch affected nine boundary pixels.

The serial scorecard ran 24 frames with validation enabled and zero validation errors. Cross-backend final color PSNR was 72.158 dB, SSIM rounded to 1.000 and max channel delta was 8. This diagnostic run cannot establish editor FPS or performance promotion.

Both VSM runs compared valid depth tiles by virtual page address. Of 1,076,572 shared baseline samples, the red ramp changed 820,967 and the alpha ramp changed zero. The receiver had 20,228 dark pixels with red and 17,160 with alpha, equal to the flat count for alpha. The same 820,967 samples changed with packed ORM, graph height and the terrain test atlas. Opaque RGB ORM and the complementary graph and terrain alpha ramps each changed zero. The atlas shadow test uses one active layer on a sphere caster. The camera-depth test uses the terrain graph on a plane.

The initial packed shadow control changed zero samples on both backends. The RHI supplies a roughness fallback for an unbound height slot. VSM now checks actual bindings first. Graph displacement can be the only consumer of a map, so raster material binding also resolves HeightMap overrides independently of fragment reflection. The dicer and VSM use the same [terrain sampler](../../Engine/Resources/Shaders/TerrainDisplacementCommon.hlsli).

## R07 · Master controls

Appended graph signatures expose explicit Specular, MicroShadowStrength and SpecularAAStrength on StandardPBR, Clearcoat and Subsurface. Foliage enables two-sided transmission by default. Forward AA uses shading normal derivatives. Visibility graph AA estimates variance with neighboring gradient samples from the primary normal map. Clearcoat and sheen occupy the extra G-buffer channel and cannot carry arbitrary per-pixel specular and microshadow overrides through that same channel.

The flat GPU suite passed FlipNormalY, dielectric specular, microshadow, specular AA, foliage backlighting and POM depth offset. On both backends, Forward luminance rose from 166.808 through 175.061 to 181.138 across the specular sweep. Visibility rose from 166.301 through 174.581 to 180.733. Backlit green rose from 16 to 242.516 in Forward and 242.475 in Visibility.

CPU inheritance checks covered six masters with 101 parameter declarations, 33 static switches and 24 texture slots. They checked defaults, inherited values and child overrides across two levels, using bounds where available and representative values otherwise. GPU checks cover selected active and inactive combinations. They do not exhaust every permutation.

### Same-renderer comparisons

On each backend the graph leaf backlight raised green from 150.093 to 233.357 in both paths. The shared mesh swap changed left luminance from 137.117 to 248.088 in Forward and from 136.329 to 248.082 in Visibility. The right side moved the other way. Normal Y produced a 230.765 difference. Under low AO the microshadow sweep reduced Forward luminance from 208.191 through 169.030 to 12.932 and Visibility from 208.189 through 169.018 to 12.932. AA endpoint PSNR measured 38.2172 dB on D3D12 Forward, 38.205 on Vulkan Forward and 37.7932 in both Visibility runs.

Graph pixel depth offset exposed the rear red surface as scale went from 0 to 2. Red minus green rose from zero to 187.54 in Forward and 187.617 in the Visibility scene on each backend. The latter routes this draw through forward rasterization. The test exercises reversed-Z surface ownership with a closely spaced rear surface.

The imported POM instance and flat material measured 120 dB on D3D12 and 73.0872 dB on Vulkan. Changing Specular from 0 to 1 produced different pixels for both paths at each cube orbit angle (0°, 55°, 78°). The following endpoint PSNRs describe response to a parameter change. Higher values indicate less change.

| Backend | Flat, dB | Graph, dB |
|---|---|---|
| D3D12 | 23.6714 / 41.1056 / 39.5643 | 23.6715 / 41.1067 / 39.5149 |
| Vulkan | 23.6697 / 41.1021 / 39.5660 | 23.6715 / 41.1067 / 39.5149 |

### Cross-backend comparisons

The standard instance and layered fixtures both reached the test ceiling of 120 dB across backends. A separate test holds the plane fixed and sweeps 10°, 45°, 65°, 75° and 82° from the normal. It mirrors the sun direction with the camera to keep the specular response in the center. The test requires increasing center luminance for Specular 0, 0.5 and 1 at every pose. A second capture changes HeightScale, NormalStrength, DetailNormalStrength and POMSelfShadowStrength with those features disabled and requires identical RGBA bytes. Two draws share one mesh and swap overrides. The left and right regions must respond in opposite directions. Graph foliage uses a backlit vertical plane with wind disabled. No UE5 visual parity claim follows from backend agreement.

## Evidence

Release CPU tests passed for importer contracts, master materials, fidelity, terrain sync and architecture boundaries. Retained local evidence lives under the sibling KiteEngine-Evidence/M52/Wave1 directory. Use reference3 for the rooted lint run and acceptance/geometry for the final readbacks. The acceptance directory contains logs and SHA256SUMS. The final Release run passed five CPU checks, the GPU fidelity test and four serial regressions including M26 resolve. Earlier CPU and GPU runs hit 180 s and 360 s timeouts respectively. Reruns with warm caches passed at unchanged limits. Cold startup remains unverified. See acceptance/attempts for diagnostic failures. Earlier rehearsal projects lacked a lint entry root.

Reproduce from the repository root after building the Release test targets. Run GPU commands sequentially.

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- ctest --test-dir build -C Release -j 8 -R "^(KiteM51MaterialContractsAndImporterTests|KiteMasterMaterialsAndFabImportTests|KiteM51TessellationAndTerrainSyncTests|KiteM51UEFidelityTests|KiteM51NaniteDisplacementSilhouetteTests|KiteM51MaterialParallaxParityTests|ArchitectureBoundaryChecks)$" -V
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- build/Tests/Release/KiteM51MaterialScorecardTests.exe --gpu --serial --frames 24 --geometry-dir build/wave1/geo15
python scripts/m52_wave1_geometry.py build/wave1/geo15
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- ctest --test-dir build -C Release -j 1 -V -R "^(KiteM26ResolveAndMaterialsTests|KiteM51MaterialParallaxParityTests_GPU|KiteM51NaniteDisplacementSilhouetteTests_GPU|KiteM51UEFidelityTests_GPU|KiteMasterMaterialsAndFabImportTests_GPU)$"
```
