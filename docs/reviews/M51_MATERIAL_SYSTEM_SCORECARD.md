# Milestone 51 — Material System 3.0 Scorecard

- **Date:** 2026-12-11
- **Milestone:** `M51` — **Material System 3.0: Unified Surface Depth, Nanite Displacement & Terrain Material Synchronization** (`Phases 80.0`–`80.3`)
- **Hardware / Driver Under Test:** `NVIDIA GeForce RTX 3070` (`8232 MB` dedicated VRAM; Direct3D 12 `ID3D12Device14` + Vulkan `1.3`; SM `6.6+`, Tier-3 Hardware Ray Tracing `RayQuery=YES`, Tier-2 Bindless, Hardware Mesh Shaders; `16` CPU threads via `JobSystemEnkiTS`)
- **Scorecard Binary:** [`Tests/src/Test_M51MaterialScorecard.cpp`](../../Tests/src/Test_M51MaterialScorecard.cpp) (`839` lines)
- **Workload Profile:** Mixed 3D render world exercising **Parallax Occlusion Mapping + Directional Self-Shadowing** (`ParallaxOcclusion`), **Nanite Adaptive GPU Tessellation + Displacement** (`NaniteTessellation`), **Live Synced `TerrainVirtualSplatBlend` Material Surface** (periodic revision/albedo toggling inside soak, settled before final parity capture), and **Inline `RayQuery` Shadows** (`EnableRayTracing=true`, `EnableRTShadows=true`) at `1280×720` (`VisibilityIndexed` + Bindless `space9`).

---

## 1. Release 1,000-Frame GPU Performance, Cross-Backend Parity & Leak Soak

Command executed (`--no-validation`, RTX 3070):
```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- build/Tests/Release/KiteM51MaterialScorecardTests.exe --gpu --frames 1000 --soak --no-validation
```

| Backend | Resolution | Soak Frames | CPU p50 / p95 | GPU p50 / p95 | Tessellated Instances | `RayQuery` Active | `deltaTexB` / `deltaBufB` / `deltaPSO` | Validation Errors | `D3D12 <-> Vulkan` PSNR / SSIM |
|---|---|---|---|---|---|---|---|---|---|
| **Direct3D 12** | `1280×720` | `1000` | `20.210 ms` / `22.439 ms` | `20.056 ms` / `20.280 ms` | `2` | Yes (`1`) | `0` / `0` / `0` | `0` | **`57.157 dB`** / **`1.000`** (`P999Delta = 1`) |
| **Vulkan 1.3** | `1280×720` | `1000` | `19.301 ms` / `21.141 ms` | `19.134 ms` / `19.361 ms` | `2` | Yes (`1`) | `0` / `0` / `0` | `0` | **`57.157 dB`** / **`1.000`** (`P999Delta = 1`) |

### Validated Debug & Release CTest Scorecard (`KiteM51MaterialScorecardTests_GPU`, Validation ON, `24` Frames)

| Configuration | Direct3D 12 GPU p50 / p95 | Vulkan 1.3 GPU p50 / p95 | `D3D12 <-> Vulkan` PSNR / SSIM | `deltaTexB` / `deltaBufB` / `deltaPSO` | Validation Errors | Result |
|---|---|---|---|---|---|---|
| **Release** (`Validation ON`) | `20.205 ms` / `20.423 ms` | `19.939 ms` / `21.918 ms` | `57.157 dB` / `1.000` | `0` / `0` / `0` | `0` | **PASS** (`8.12s`) |
| **Debug** (`Validation ON`) | `20.600 ms` / `22.715 ms` | `19.828 ms` / `22.034 ms` | `57.157 dB` / `1.000` | `0` / `0` / `0` | `0` | **PASS** (`14.11s`) |

---

## 2. ABI Invariants, Root Signatures & Prewarm Audit

| Check | Measured / Enforced Result | Source / Test |
|---|---|---|
| `GPUBindlessMaterialRecord` (`t0, space9`) | Byte-locked **`128 B`** (`static_assert`) | [`RHIBindless.hpp`](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp#L54-L64) |
| `GPUMaterialReliefRecord` (`t2, space9`) | Parallel **`32 B`** (`static_assert`) | [`RHIBindless.hpp`](../../Engine/RHI/include/Kite/RHI/RHIBindless.hpp#L67-L71) |
| `RHIMaterialConstants` (`b3, space0`) & `GPUInstanceData` | Byte-locked **`256 B`** (`static_assert`) | [`RHIMaterialConstants.hpp`](../../Engine/RHI/include/Kite/RHI/RHIMaterialConstants.hpp#L170-L185), [`GPUInstanceData.hpp`](../../Engine/Renderer/include/Kite/GPUInstanceData.hpp#L41-L63) |
| `ShaderPrewarmer::AuditM51MaterialShaders` | DXIL + SPIR-V + `RayQuery` SM `6_6` + lowered POM/Displacement graph `<= 64` DWORDs (`0` audit issues) | [`ShaderPrewarmer_M51.cpp`](../../Engine/Cooker/src/ShaderPrewarmer_M51.cpp), `KiteCookerLintTests` |
| `AssetLinter` `M005`–`M008` + `CookGraphBuilder` | Transitive `Terrain -> MaterialPath -> HeightMap` (`M51L`), bounds/color-space/sync/shader gates verified | [`AssetLinter_M51.cpp`](../../Engine/Cooker/src/AssetLinter_M51.cpp), [`Test_CookerLint_M51.cpp`](../../Tests/src/Test_CookerLint_M51.cpp) |

---

## 3. Automated Verification Matrix Summary

| Suite / Command | Config | Scope | Result |
|---|---|---|---|
| `python scripts/check_architecture.py --root .` | Static | `1,323` source files, `37` CMake files | **PASS** (`KITE_ARCH_CHECK PASS`, `0` violations) |
| `ctest -C Release -L cpu -j 8` *(filtered 15 suites)* | Release | M51 CPU (4/4), CookerLint (`M005`–`M008` + M26–M49), M41 Panel (`SelectAsset`), Terrain, M43, M36 GraphNodes, M44, M49 | **PASS** (`15/15`, `5.42s`) |
| `ctest -C Release -L gpu -j 1` *(filtered 12 suites, Val ON)* | Release | `KiteM51MaterialParallaxParityTests_GPU`, `KiteM51TessellationAndTerrainSyncTests_GPU`, `KiteM51MaterialScorecardTests_GPU`, `KiteM26ResolveAndMaterialsTests`, `TerrainGPUParityTests`, M36 Material2 (`3/3`), M44 (`2/2`), M49 (`2/2`) | **PASS** (`12/12`, `354.26s`) |
| `ctest -C Debug -L cpu -j 8` *(filtered 13 suites)* | Debug | M51 CPU (4/4), CookerLint, M41 Panel, Terrain, M36 GraphNodes, M44, M49 | **PASS** (`13/13`, `23.15s`) |
| `ctest -C Debug -L gpu -j 1` *(filtered M51 GPU, Val ON)* | Debug | `KiteM51MaterialParallaxParityTests_GPU`, `KiteM51TessellationAndTerrainSyncTests_GPU`, `KiteM51MaterialScorecardTests_GPU` | **PASS** (`3/3`, `61.69s`) |
| `build/Editor/Release/KiteEditor.exe --empty-project --verify-empty-startup` | Release | Editor initialization, RHI D3D12 startup, plugin load & clean teardown | **PASS** (`exit 0`) |
| `python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m51_export_verify --configuration Release` | Release | All 5 Shipping static runtime cases (`empty`, `vehicle`, `spline`, `terrain`, `project`), preflight, D3D12 & Vulkan boot, `ExportReceipt.json` | **PASS** (`5/5`, `930.02s`) |

### Observed Pre-Existing Unrelated Notes Outside M51 Scope
- Unfiltered `cmake --build build --config Release` compiled `379/381` targets cleanly before halting at pre-existing broken target `KiteM49TerrainScorecardTests` (`Test_M49TerrainScorecard_CPU.cpp` absent from `HEAD`'s `Tests/CMakeLists.txt`). All M51, Engine, Editor, Cooker, Runtime, Terrain, and verification test targets built with zero errors.
- `KiteM26ContractAndPolicyTests` failed once during batch GPU execution due to pre-existing D3D12 `AsyncCompute` `FogInject` `0x887A0005` (`DXGI_ERROR_DEVICE_REMOVED`) when `Test_M26ContractAndPolicy.cpp` constructs default `SceneRenderSettings{}` (`VolumetricFog` without skybox) and passed (`3.76s`) in isolated re-run.

---

## 4. Explicitly `NOT RUN` Ledger

- **Manual interactive desktop UI interactions in `KiteEditor`** (mouse drag-and-drop into Inspector **Height, POM & Displacement** slot, clicking *Generate Height from Normal*, interactive Material Studio `Subdivided Plane` / `Tess` viewport orbit, and manual clicks on Terrain *Open Material Asset* / *Sync Now* / *Override Locally*): **`NOT RUN`** (covered programmatically via `KiteM41PluginPanelContractTests` `SelectAsset` contract and `--verify-empty-startup`).
- **Non-NVIDIA GPU vendors (AMD RDNA / Intel Arc):** **`NOT RUN`** (all hardware tests ran on NVIDIA GeForce RTX 3070).
- **Unfiltered Debug GPU sweep across non-M51 legacy suites and full-repo 160+ CTest sweep:** **`NOT RUN`** (scoped verification suites listed above passed 100%).
