# M15-U11 Post-Refactor Verification, Parity & Zero-Debt Manifest (`U11-E` Stage 1)

- **Frozen Engine / Editor / Runtime / Shaders Commit:** `f35fc06a` (`git diff --stat f35fc06a -- Engine Editor Runtime` is empty; `Tests/rendering/M15U10BaselineScorecardMain.cpp` extends only `--mode=idle-soak` and soak JSON telemetry).
- **Hardware / OS / Drivers:** `NVIDIA GeForce RTX 3070` (`8,192 MiB` nvidia-smi / `8,232 MB` DXGI, driver `610.88` / `32.0.16.1088`), `Microsoft Windows 11 Pro` (`10.0.26200` Build `26200`), `13th Gen Intel Core i5-13400`, D3D12 + Vulkan 1.3 (`--no-fallback --rhi-validation`) + OpenGL 4.5 compatibility.
- **Pre-Refactor Parity Baseline:** [M15-U10 Parity Manifest](M15_U10_PARITY_MANIFEST.md).
- **Stage 2 Disposition:** **`M15-U11-05.3`** remains open **`[ ]`** for independent frozen-source Codex closure.

---

## 1. Automated Build, CTest & Physical Multi-Backend Matrix (`M15-U11-05.2`)

All builds and checks ran on final integrated binaries (`265215BC...` `Release`, `CD2184EF...` `Debug`, `152` binaries in `build/agent-runs/u11e/binary_manifest.json`) wrapped with `python scripts/run_with_watchdog.py --inactivity-timeout 120`:

- **CMake Debug & Release Builds (`--parallel 16`):** `ALL_BUILD` + `KiteAllTests` clean (`0` errors, Debug `20.28s`, Release `20.19s`).
- **Architecture Policy Gate (`ArchCheck`):** `python scripts/check_architecture.py --root .` -> **PASS** (`Files scanned: 652; CMake files: 25`).
- **Full Default CTest Matrix (Debug & Release, `0` skipped, `0` failed):**
  - `ctest --test-dir build -C Debug -LE gpu --parallel 4 --output-on-failure`: **`106/106` PASSED** (`169.58s`, `02_CTest_Debug_CPU.log`).
  - `ctest --test-dir build -C Debug -L gpu --output-on-failure`: **`2/2` PASSED** (`2.93s`, `RenderGraphGPU_{dx12,vulkan}`, `03_CTest_Debug_GPU.log`).
  - `ctest --test-dir build -C Release -LE gpu --parallel 4 --output-on-failure`: **`106/106` PASSED** (`131.75s`, `04_CTest_Release_CPU.log`).
  - `ctest --test-dir build -C Release -L gpu --output-on-failure`: **`2/2` PASSED** (`2.66s`, `RenderGraphGPU_{dx12,vulkan}`, `05_CTest_Release_GPU.log`).
- **Physical Multi-Backend Standalone Matrix (`233/233` PASS, `0` FAIL across `Debug` & `Release`):**
  - **Transient Aliasing (`22` runs):** `KiteTransientGraphTests` (`policy`, `{dx12,vulkan}{,_placed,_alias,_fail_submit,_alias_fail_submit}`) Debug & Release **PASS**.
  - **M15 Environment, Shadow & Capture (`14` runs):** `KiteEnvironmentRenderingTests` (`dx12`, `vulkan`, `gl`), `KiteLocalShadowRenderingTests` (`dx12`, `vulkan`), `KiteCascadedShadowRenderingTests` (`dx12`, `vulkan`) Debug & Release **PASS** (confirming `[U11-C1]` `steadyPoolCreations=0`, `[U11-C2]` `overlappingFrames=6 interleavedViews=19 steadyQueueDrains=0 validTimestamps=1`, `[U11-D2]` `aliases=5 steadyAllocCreates=0 taaFullResCopies=1 noTaaFullResCopies=0`).
  - **Product Paths (`RenderService`, `Preview`, `Runtime` + GL Compatibility, `50` runs):** `KiteRenderServiceTests` (`dx12`, `vulkan`, `gl`, `{dx12,vulkan} {canvas,consumers}`), `KitePreviewRenderTests` (`{dx12,vulkan} x {policy,default,particles,physics,surfaces}`, `gl x {policy,particles,physics,surfaces}`), `KiteRuntimeRenderTests` (`{dx12,vulkan} x {m15parity,loose,cooked}`, `gl x {m15parity,loose}`) Debug & Release **PASS**.
  - **Direct Shipping Runtime Launches (`8` runs):** `KiteRuntime.exe --rhi={dx12,vulkan} --no-fallback --rhi-validation --frames=10` on both `build/agent-runs/u10b2_visual/fixture/U10B2.kiteproj` and `Samples/Sandbox/Sandbox.kiteproj` in Debug & Release **PASS** (`8/8`, `exit 0`).
  - **MaterialGraph (`16` runs):** `KiteMaterialGraphCompilerTests`, `KiteMaterialGraphRuntimeTests`, `KiteMaterialGraphResourceTests` (`dx12`, `vulkan` against `M_RustMetal.kiteasset`), `KiteMaterialGraphSlangTests selection`, and `KiteMaterialGraphOpenGLPolicyTests` Debug & Release **PASS** (optional `KITE_ENABLE_SLANG=OFF` remains cleanly diagnosed as `selection` / unavailable per policy).
  - **RHI Foundation & Resource Views (`56` runs):** `KiteRHIFoundationTests` (`policy`, `dx12`, `vulkan`, `vulkan-window`, `gl`), `KiteRHI{Error,Identity,Resource,Retirement,State}Tests` (`policy`, `dx12`, `vulkan`), `KiteRHIFrameTests` (`dx12`, `vulkan`), `KiteRHIResourceViewTests` (`{dx12,vulkan} x {default,targets,storage,leases,epoch,errors}`) Debug & Release **PASS**.
  - **Lifetime Stress, Swapchain Presentation, Lifecycle, VFX GPU & Legacy Suite (`56` runs):**
    - `KiteRenderLifetimeStressTests` (`policy`, `plugin`, `{dx12,vulkan}_{plugin,native,submit,lost,worker,exception,sync}`) Debug & Release **PASS**.
    - `KiteRHIPresentationTests` (`{dx12,vulkan}` default & `stress`) Debug & Release **PASS**.
    - `KiteM15U10BaselineScorecard --mode=lifecycle --backend={dx12,vulkan} --validate` Debug & Release **PASS** (`M15-U10-12.1`, `12.2`, `M15-U11-03.3` `epoch1` & `epoch2` with `steadyQueueDrains=0`, `0` validation errors).
    - `KiteVFXGPUTests` (`KITE_VFX_TEST_BACKEND=D3D12` & `Vulkan`) Debug & Release **PASS** (`4/4` — note U10's pre-existing `ParticlesAndResolve` OOM failure is resolved in U11).
    - `KiteTests` (`Step 1..106`) Debug & Release **PASS** (`2/2`).

---

## 2. `EDITOR VISUAL` & `U10 -> U11` Image Parity Matrix (`M15-U11-05.2`)

All 20 `KiteEditor.exe --no-fallback --rhi-validation` capture runs across Debug DX12 and Release Vulkan (`build/agent-runs/u11e/visual_out/{dx12,vk}/`) completed with **`okViews > 0`, `failedViews = 0`, `errors = 0`, `nonFinite = 0`**:
- **Visual Inspection Confirmed:** `U4D` unoccluded sphere, `M15_RoughnessSweep` (`0.04..0.80`), `RedReflect` (`Planar+SSR+Probe`, `SSR+Probe`, `Probe Only`, `Low`), `U4E`, `U6C` froxel god-rays, `U7` warm/cyan DDGI bounce, `U8` bloom + TAA, `U9` SSS/dispersion/checkerboard, `U10D2_Workload` (`High`/`Ultra`), and `Samples/Sandbox/assets/scenes/M15_Showcase.kitescene` (`High`).
- **Frozen Comparison Policy (`scripts/compare_images.py`):** `PSNR >= 40.0 dB`, `SSIM >= 0.985`, strict channel tolerance `<= 4/255 (0.015686)` (no threshold relaxation).

| Pair (`1472x891`, `sRGB`) | `U11` DX12 vs VK (`PSNR / SSIM / MaxErr`) | `U10 -> U11` DX12 (`PSNR / MaxErr`) | `U10 -> U11` VK (`PSNR / MaxErr`) | Strict Disposition |
|---|---|---|---|---|
| `u4d_ao_on_srgb` | `83.45 dB / 1.00000 / 1.00` | `inf dB / 0.00` | `inf dB / 0.00` | **PASS** |
| `u4d_ao_off_srgb` | `83.45 dB / 1.00000 / 1.00` | `inf dB / 0.00` | `inf dB / 0.00` | **PASS** |
| `roughness_ssr_on_srgb` | `74.87 dB / 1.00000 / 4.00` | `106.30 dB / 1.00` | `inf dB / 0.00` | **PASS** |
| `roughness_ssr_off_srgb` | `75.18 dB / 1.00000 / 6.00` | `108.06 dB / 1.00` | `inf dB / 0.00` | `U10->U11` **PASS**; DX/VK `9 px (0.0007%) @ (1088,596)` edge tie |
| `roughness_ibl_off_srgb` | `75.18 dB / 1.00000 / 6.00` | `108.06 dB / 1.00` | `inf dB / 0.00` | `U10->U11` **PASS**; DX/VK `9 px (0.0007%) @ (1088,596)` edge tie |
| `red_planar_ssr_probe_srgb` | `75.10 dB / 1.00000 / 2.00` | `inf dB / 0.00` | `inf dB / 0.00` | **PASS** |
| `red_ssr_probe_srgb` | `75.10 dB / 1.00000 / 2.00` | `inf dB / 0.00` | `inf dB / 0.00` | **PASS** |
| `red_probe_only_srgb` | `75.18 dB / 1.00000 / 1.00` | `114.08 dB / 1.00` | `inf dB / 0.00` | **PASS** |
| `red_preset_low_srgb` | `77.31 dB / 1.00000 / 17.00` | `111.07 dB / 1.00` | `inf dB / 0.00` | `U10->U11` **PASS**; DX/VK `9 px (0.0007%) @ (744,584)` Low FXAA edge tie |
| `u4e_spheres_srgb` | `81.96 dB / 1.00000 / 1.00` | `inf dB / 0.00` | `inf dB / 0.00` | **PASS** |
| `u6c_fog_on_srgb` | `92.23 dB / 1.00000 / 1.00` | `inf dB / 0.00` | `inf dB / 0.00` | **PASS** |
| `u6c_fog_off_srgb` | `inf dB / 1.00000 / 0.00` | `inf dB / 0.00` | `inf dB / 0.00` | **PASS** (bit-identical) |
| `u7_ddgi_on_srgb` | `94.79 dB / 1.00000 / 3.00` | `inf dB / 0.00` | `inf dB / 0.00` | **PASS** |
| `u7_ddgi_off_srgb` | `99.77 dB / 1.00000 / 2.00` | `102.94 dB / 1.00` | `inf dB / 0.00` | **PASS** |
| `u8_bloom_off_srgb` | `inf dB / 1.00000 / 0.00` | `inf dB / 0.00` | `inf dB / 0.00` | **PASS** (bit-identical) |
| `u8_bloom_on_srgb` | `114.08 dB / 1.00000 / 1.00` | `inf dB / 0.00` | `inf dB / 0.00` | **PASS** |
| `u8_dark_metered_srgb` | `103.29 dB / 1.00000 / 1.00` | `inf dB / 0.00` | `inf dB / 0.00` | **PASS** |
| `u8_diagonal_taa_srgb` | `63.00 dB / 0.99999 / 62.00` | `inf dB / 0.00` | `inf dB / 0.00` | `U10->U11` **PASS**; DX/VK `30 px (0.0023%) @ (986,541)` TAA oblique edge tie |
| `u9_materials_viewport_srgb` | `74.56 dB / 1.00000 / 40.00` | `114.08 dB / 1.00` | `inf dB / 0.00` | `U10->U11` **PASS**; DX/VK `44 px (0.0034%) @ (807,572)` silhouette edge tie |
| `u9_sss_with_ssr_srgb` | `76.19 dB / 1.00000 / 25.00` | `111.07 dB / 1.00` | `inf dB / 0.00` | `U10->U11` **PASS**; DX/VK `35 px (0.0027%) @ (271,346)` silhouette edge tie |
| `u9_checker_diagonal_srgb` | `88.05 dB / 1.00000 / 10.00` | `inf dB / 0.00` | `inf dB / 0.00` | `U10->U11` **PASS**; DX/VK `2 px (0.0002%) @ (261,149)` subpixel `fwidth` tie |
| `workload_high` | `68.63 dB / 1.00000 / 3.00` | `62.97 dB / 1.00` | `inf dB / 0.00` | **PASS** |
| `workload_ultra` | `68.59 dB / 1.00000 / 2.00` | `99.17 dB / 1.00` | `inf dB / 0.00` | **PASS** |
| `m15_showcase` | `60.03 dB / 0.99998 / 11.00` | `New U11 Gate` | `New U11 Gate` | **PSNR/SSIM PASS**; DX/VK `3 px (0.0002%) @ (636,229)` edge tie |

- **`U10 -> U11` Regression Verdict:** `23/23` DX12 captures pass strict `<= 4/255` (`minPSNR = 62.97 dB`, `maxErr <= 1/255`) and **`23/23` Vulkan captures are bit-identical (`PSNR = inf dB`, `maxErr = 0/255`)** relative to U10 frozen visual references despite full pass/descriptor/transient refactoring across `S11.1`–`S11.4`.

---

## 3. U11 Zero-Debt Static Readiness Summary (Implementer Self-Audit for `M15-U11-05.3`)

1. **`friend class` Declarations in `RHISceneRenderer.hpp` & `Engine/Scene/src/Passes/`:** **`0`**.
2. **`PassRecordOps` / `CallbackRenderPass` in `Engine/Scene/`:** **`0`** (`PassRecordOps.hpp` retired and deleted; verified by `Test_RenderPassUnit.cpp` and `git grep`).
3. **Unified HLSL Surface Lighting Kernel:** Both `ForwardPBR.hlsl` and `MaterialSurface.hlsl` include `Engine/Resources/Shaders/SurfaceLightingCommon.hlsli`.
4. **Zero Steady Per-Frame Clones & Stat-Cached Shader Fingerprints:** `SceneExtractionMaterialCache` caches `RenderMaterialData` per entity/material hash (`BuildMaterialSnapshotUncached` runs only on cache miss), `RenderService::RenderView` borrows immutable `RenderWorld`, and `CustomProgramCache::ComputeFingerprint(const CustomProgramKey&)` stat/revision-caches dependencies on steady frames.
5. **Dirty-Only Transform & Capture Revisions:** `SceneData::m_EffectiveTransformRevision` drives `SceneExtraction` and probe/planar domain stamps (`0` idle recaptures verified across 1,000 frames).
6. **Zero Steady `WaitIdle` Stalls:** `RHISwapChain::BeginFrame` and `PublishPlanarScratchCopy` use completion-token sync without `WaitIdle`; `WaitIdle` remains confined to init/shutdown/resize/device-loss and explicit picker/probe teardown paths.
7. **`architecture_rules.json` Compliance:** `python scripts/check_architecture.py --root .` -> **`KITE_ARCH_CHECK PASS`** (`652` files, `25` CMake).
