# M52 Wave 1 Â· Import and shading verification

Promotion remains on hold. This report covers Release, RTX 3070, Direct3D 12 and Vulkan. See the [plan](../milestones/MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/PLAN.md) for acceptance and [Wave 0](M52_WAVE0.md) for baseline exclusions.

## R05 and R08 Â· Reference import

The [reference workflow](../guides/MATERIAL_IMPORT_GUIDE.md#rehearse-a-reference-refresh) ran on a copy of Grass_Patchy using the full extracted pcciV0 pack. The glTF supplied H. Synthesis was off. Normal Y was inferred by height correlation. Metadata supplied a 0.85 m square tile, 0.030939 m displacement, 0.0363988 UV amplitude and 0.506807 center.

The dry run and both actual imports agreed on decisions. Each merged material passed Development lint with five reachable assets, zero warnings and zero errors. The output hashes matched across both passes. The workflow preserved UUID 17179294831698247018 and the existing authored settings including 0.03 m and 0.5 center. The candidate uses the new map bindings. The restored SHA-256 was a7b562475c2aa5c846d968dea8107a285116846d8bc50b3fdf15223502535c77. No Sandbox assets were changed. Direct cooker overwrite does not inherit the wrapper's protection. MaterialInstance migration and per-field ownership tracking remain separate work.

## R06 Â· Height routing

The previous terrain test selected the first output signature before finding a displacement pin. Removing synthetic relief exposed the failure on both backends. The fixture now requires successful bindless graph lowering and active displacement before shader audit.

At 1280Ã—720 the two backends produced the same counts below. Interior depth differences exceed 1e-6 in reversed Z with both pixels covered. Coverage measures the symmetric difference between masks. Ramp controls use the same tessellated grid at zero center.

| Input | Reference | Interior depth pixels | Coverage pixels |
|---|---|---:|---:|
| H red ramp, constant alpha | Flat | 71,922 | 12,137 |
| H constant red, alpha ramp | Flat | 0 | 0 |
| ORM alpha ramp | Flat | 71,924 | 12,142 |
| Legacy RGB ORM with opaque alpha | Flat | 0 | 0 |
| Scene | Tessellation off | 65,287 | 1,006 |
| Terrain atlas | Tessellation off | 632,432 | 164 |

The serial scorecard ran 24 frames with validation enabled and zero validation errors. Cross-backend final color PSNR was 72.158 dB, SSIM rounded to 1.000 and max channel delta was 8. This diagnostic run cannot establish editor FPS or performance promotion.

Both VSM runs compared valid depth tiles by virtual page address. Of 1,076,572 shared baseline samples, the red ramp changed 820,967 and the alpha ramp changed zero. The receiver had 20,228 dark pixels with red and 17,160 with alpha, equal to the flat count for alpha. These are standalone map probes. Packed VSM, graph and terrain combinations still need independent opposing-channel coverage.

## R07 Â· Master controls

Appended graph signatures expose explicit Specular, MicroShadowStrength and SpecularAAStrength on StandardPBR, Clearcoat and Subsurface. Foliage enables two-sided transmission by default. Forward AA uses shading normal derivatives. Visibility graph AA currently uses geometric normal derivatives. Clearcoat and sheen occupy the extra G-buffer channel and cannot carry arbitrary per-pixel specular and microshadow overrides through that same channel.

The flat GPU suite passed FlipNormalY, dielectric specular, microshadow, specular AA, foliage backlighting and POM depth offset. On both backends, Forward luminance rose from 166.808 through 175.061 to 181.138 across the specular sweep. Visibility rose from 166.301 through 174.581 to 180.733. Backlit green rose from 16 to 242.516 in Forward and 242.475 in Visibility.

### Same-renderer comparisons

The imported POM instance and flat material measured 120 dB on D3D12 and 73.0872 dB on Vulkan. Changing Specular from 0 to 1 produced different pixels for both paths at each cube orbit angle (0Â°, 55Â°, 78Â°). The following endpoint PSNRs describe response to a parameter change. Higher values indicate less change.

| Backend | Flat, dB | Graph, dB |
|---|---|---|
| D3D12 | 23.6714 / 41.1056 / 39.5643 | 23.6715 / 41.1073 / 39.5160 |
| Vulkan | 23.6697 / 41.1021 / 39.5660 | 23.6715 / 41.1073 / 39.5160 |

### Cross-backend comparisons

The standard instance and layered fixtures both reached the test ceiling of 120 dB across backends. The cube orbit changes visible faces. A fixed-surface grazing sequence, two independent instances on one mesh, graph leaf backlighting, inactive controls and the full min/default/max inheritance matrix remain open. No UE5 visual parity claim follows from backend agreement.

## Evidence

Release CPU tests passed for importer contracts, master materials, fidelity, terrain sync and architecture boundaries. Retained local evidence lives under the sibling KiteEngine-Evidence/M52/Wave1 directory. Use reference3 for the rooted lint run and geometry for readbacks. Earlier rehearsal projects lacked a lint entry root.

Reproduce from the repository root after building the Release test targets. Run GPU commands sequentially.

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- ctest --test-dir build -C Release -j 8 -R "^(KiteM51MaterialContractsAndImporterTests|KiteMasterMaterialsAndFabImportTests|KiteM51TessellationAndTerrainSyncTests|KiteM51UEFidelityTests|ArchitectureBoundaryChecks)$" -V
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- build/Tests/Release/KiteM51MaterialScorecardTests.exe --gpu --serial --frames 24 --geometry-dir build/wave1/geo7
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- ctest --test-dir build -C Release -j 1 -V -R "^(KiteM51NaniteDisplacementSilhouetteTests_GPU|KiteM51UEFidelityTests_GPU|KiteMasterMaterialsAndFabImportTests_GPU)$"
```
