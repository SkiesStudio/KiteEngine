# Milestone 36 Closure Report — Material System 2.0 (`MaterialInstance`, `MaterialFunction`, Expanded Nodes, `Cutout` VisBuffer & Mip Texture Streaming)

**Branch:** `feat/m36-material-2.0` (rebased onto post-M30 `main`)  
**Phase:** `65.0`–`65.3` (`4` Release Waves / `8` Batches / `16` Logical Checkpoints `M36-A0.1`..`M36-D2.2` landed across `10` wave/checkpoint commits + this closure commit)  
**Status:** **Completed & Verified** (`C36-01`..`C36-12`; interactive `KiteEditor` GUI visual inspection explicitly marked `NOT RUN`)  
**Specification:** [`PLAN.md`](../milestones/MILESTONE_36_MATERIAL_SYSTEM_2_0/PLAN.md) · [`ARCHITECTURE.md`](../milestones/MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md)

---

## 1. Commit Summary (`M36-A0.1`..`M36-D2.2`)

| Commit SHA | Scope / Checkpoints | Summary |
|---|---|---|
| `c9e2d5d5` | `M36-A0.1`..`M36-A1.2` (Wave 0) | Expanded `BuiltinMaterialNodes` / `BuiltinMaterialLowerings` (`70+` nodes: Mesh/Scene inputs, Math/Control ops, Texture/Procedural nodes), routed `SceneDepth`/`PixelDepth` through shared `KiteDepthCommon.hlsli`, validated `<= 64`-DWORD Root Signatures, and added `KiteMaterialGraphNodesTests`. |
| `3950b983` | `M36-B1.1`..`M36-B2.2` (Wave 1) | Added `AssetKind::MaterialInstance` multi-level inheritance with DAG cycle detection, compile-time `StaticSwitch` IR folding, zero-recompile `space9` / `(MaterialGen, TextureOverrideKey)` descriptor caching, `MaterialInstance` Inspector + Undo/Redo UI, and `KiteMaterialInstanceTests`. |
| `9aab44f1` | `M36-C1.1` (Wave 2) | Added `AssetKind::MaterialFunction` subgraphs, compile-time IR inlining (`0` runtime call cost, cycle/depth checks), `MaterialLayerBlend`, and built-in `MF_Triplanar`, `MF_DetailNormal`, `MF_WetnessPuddle`, and `MF_WeatherSnow` functions. |
| `da7d7f13` | `M36-C2.1` (Wave 2) | Added built-in Master Graph templates (`M_StandardPBR`, `M_Clearcoat`, `M_Subsurface`, `M_GlassRefraction`) and lossless legacy `Material` -> `MaterialInstance` migration. |
| `8afb1558` | `M36-C1.2` (Wave 2) | Extended `EvaluateBindlessComputeEligibilityFromIR` and `VisMaterialGraphEvaluate.hlsl` to run `Cutout` MaterialGraphs natively in M26 Two-Stage VisBuffer and delivered VSM WPO Shadow Parity across D3D12 & Vulkan `VSMClusterRasterHW.hlsl` / `VSMShadowRaster`. |
| `38a37bd9` | `M36-C2.2` (Wave 2) | Added `KiteMaterialFunctionsAndCutoutVisTests` and updated M26 cutout policy gating for bindless MaterialGraphs. |
| `8e8de6e8` | `M36-D1.1` (Wave 3) | Implemented `CookedTextureStreamHeader`, `FileSystem::ReadFileRange` slice I/O, `RHICommandBuffer::SubmitAsync`, `RHITexture::GetOrCreateMipClampedSRV`, `RHIBindless::UpdateTextureSRV`, `TextureStreamingManager` (`<= 64×64` tail, `enkiTS` reads, `RHICompletionToken`-guarded swaps, LRU eviction), M24 `"TextureStreamingPool"`, and default-off `TextureMipStreaming` debug channel. |
| `a56688be` | `M36-D1.2` (Wave 3) | Added non-blocking opt-in async `MaterialGraph` compilation (`CompileProgramForAsync`/`CommitAsyncProgram`, `SetAsyncMaterialGraphCompilation`, `PollAsyncMaterialGraphCompiles`, `WaitForPendingMaterialGraphCompiles`) with neutral placeholder fallback and prior `ReadyGeneration` retention on live-edit errors. |
| `54f9d2ea` | `M36-D2.1` (Wave 3) | Extended `CookGraphBuilder` with transitive `MaterialInstance`/`MaterialFunction` edges, `ShaderPrewarmer` with `StaticSwitch` permutation prewarming, `ProjectCooker` with uncompressed store-only `.kitetex` `KTPK` v2 entries (`allowCompression = false`), and `AssetLinter` rules `M001`–`M004`. |
| `b5fd33c9` | `M36-D2.2` (Wave 3) | Added `KiteTextureStreamingAndMaterial2Tests`, refined `AssetLinter` case-normalized reachability and `M002` diagnostic mapping, and verified full Debug & Release CPU/GPU suites plus Strict VFS `verify_runtime_export.py`. |

---

## 2. Canonical Requirement Traceability (`C36-01`..`C36-12`)

| Req ID | Verification Evidence | Result |
|---|---|---|
| `C36-01` | `KiteMaterialGraphNodesTests` + `KiteM26ResolveAndMaterialsTests` (Mesh/Scene inputs, `KiteDepthCommon.hlsli`, Math & Control ops across DXIL/SPIR-V) | **PASS** |
| `C36-02` | `KiteMaterialGraphNodesTests` (`TextureParameter2D`, `TriplanarSample`, clamped `POM`, `SimplexNoise`/`VoronoiNoise`/`FBM`, `RotateUV`/`Panner`/`Swizzle`, `<= 64` DWORDs) | **PASS** |
| `C36-03` | `KiteMaterialInstanceTests` (multi-level inheritance, DAG cycle detection & magenta fallback, `StaticSwitch` IR permutation folding) | **PASS** |
| `C36-04` | `KiteMaterialInstanceTests` (`compiles=1` across `50` varied instances, D3D12 & Vulkan Forward+/VisBuffer `PSNR=56.982 dB`) | **PASS** |
| `C36-05` | `KiteMaterialInstanceTests` + `KiteEditor` build (Inspector UI API & Undo/Redo compiled and unit-tested; interactive GUI click-through `NOT RUN`) | **PASS** (Interactive Editor GUI: `NOT RUN`) |
| `C36-06` | `KiteMaterialFunctionsAndCutoutVisTests` (`AssetKind::MaterialFunction`, nested IR inlining with zero runtime `MaterialFunctionCall`, `MF_*` library, `MaterialLayerBlend`) | **PASS** |
| `C36-07` | `KiteMaterialFunctionsAndCutoutVisTests` + `KiteTextureStreamingAndMaterial2Tests` (transitive `MaterialInstance` -> parent -> master -> `MaterialFunction` `CookGraphBuilder` reachability) | **PASS** |
| `C36-08` | `KiteMaterialFunctionsAndCutoutVisTests` (Cutout VisBuffer vs Forward+ `PSNR=55.9857 dB` D3D12 / `55.9858 dB` Vulkan, `eligible=2, fallback=0`, VSM WPO shadow parity) | **PASS** |
| `C36-09` | `KiteMaterialFunctionsAndCutoutVisTests` (`M_StandardPBR`, `M_Clearcoat`, `M_Subsurface`, `M_GlassRefraction`, lossless legacy `Material` migration) | **PASS** |
| `C36-10` | `KiteTextureStreamingAndMaterial2Tests` (store-only `KTPK` v2 `ReadFileRange` under Strict VFS, default-off `TextureMipStreaming`, D3D12 & Vulkan `Uploads=4`, `Evictions=4`, `Resident=43688B / Budget=47784B`, M24 `"TextureStreamingPool"`) | **PASS** |
| `C36-11` | `KiteTextureStreamingAndMaterial2Tests` (D3D12 & Vulkan async `CustomProgramCache`: `Queued=2, Completed=1, Failed=1, Placeholders=1`, prior `ReadyGeneration` retained on invalid edit) | **PASS** |
| `C36-12` | `KiteTextureStreamingAndMaterial2Tests` + `ArchitectureBoundaryChecks` + `verify_runtime_export.py` (`ShaderPrewarmer` `blobs=68`, `AssetLinter` `M001`–`M004`, `5/5` Strict VFS exports) | **PASS** |

---

## 3. Observed Verification Runs (After Final Code & Test Edits)

Every multi-second build, CTest, architecture audit, and runtime export check was wrapped with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`.

1. **Architecture Boundary Audit (`check_architecture.py`):**
   - Command: `python scripts/check_architecture.py --root .`
   - Result: **`KITE_ARCH_CHECK PASS`** (`Files scanned: 1072; CMake files: 36` in `4.17s`).
2. **Debug CPU CTest (`-L cpu -j 8`):**
   - Command: `ctest --test-dir build -C Debug -L cpu -j 8 --output-on-failure -R "^(KiteMaterialGraphNodesTests|KiteMaterialInstanceTests|KiteMaterialFunctionsAndCutoutVisTests|KiteTextureStreamingAndMaterial2Tests|KiteM29ContractAndPolicyTests|ArchitectureBoundaryChecks)$"`
   - Result: **`3/3` PASSED (`100%`)** in `4.53s` real:
     - `KiteM29ContractAndPolicyTests`: Passed (`0.22s`)
     - `KiteMaterialGraphNodesTests`: Passed (`4.35s`)
     - `ArchitectureBoundaryChecks`: Passed (`4.52s`)
3. **Debug GPU CTest (`-L gpu -j 1 -V`):**
   - Command: `ctest --test-dir build -C Debug -L gpu -j 1 --output-on-failure -V -R "^(KiteMaterialGraphNodesTests|KiteMaterialInstanceTests|KiteMaterialFunctionsAndCutoutVisTests|KiteTextureStreamingAndMaterial2Tests|KiteM29VSMTests|KiteM26ResolveAndMaterialsTests)$"`
   - Result: **`5/5` PASSED (`100%`)** in `94.64s` real on NVIDIA GeForce RTX 3070 (`0` validation/device errors):
     - `KiteM26ResolveAndMaterialsTests`: Passed (`18.36s`; Two-Stage `VisIndexed`/`VisMeshShader` `PSNR=71.2486 dB`, `Cutout` `PSNR=69.6086 dB`)
     - `KiteM29VSMTests`: Passed (`22.89s`)
     - `KiteMaterialInstanceTests`: Passed (`17.02s`; `50-Inst: compiles=1, PSNR=56.982 dB` on D3D12 & Vulkan)
     - `KiteMaterialFunctionsAndCutoutVisTests`: Passed (`22.06s`; Cutout VisBuffer `PSNR=55.9857 dB` D3D12 / `55.9858 dB` Vulkan)
     - `KiteTextureStreamingAndMaterial2Tests`: Passed (`14.29s`; `blobs=68`, D3D12 `Swaps=7/Uploads=4/Evictions=4`, Vulkan `Swaps=7/Uploads=4/Evictions=4`, Async `Queued=2/Completed=1/Failed=1/Placeholders=1`)
4. **Release Build (`-j 8`):**
   - Command: `cmake --build build --config Release -j 8 --target KiteEditor KiteMaterialGraphNodesTests KiteMaterialInstanceTests KiteMaterialFunctionsAndCutoutVisTests KiteTextureStreamingAndMaterial2Tests`
   - Result: **PASS** (`768` steps, `548.58s`).
5. **Release CPU CTest (`-L cpu -j 8`):**
   - Command: `ctest --test-dir build -C Release -L cpu -j 8 --output-on-failure -R "^(KiteMaterialGraphNodesTests|KiteMaterialInstanceTests|KiteMaterialFunctionsAndCutoutVisTests|KiteTextureStreamingAndMaterial2Tests|ArchitectureBoundaryChecks)$"`
   - Result: **`2/2` PASSED (`100%`)** in `4.57s` real:
     - `KiteMaterialGraphNodesTests`: Passed (`0.95s`)
     - `ArchitectureBoundaryChecks`: Passed (`4.55s`)
6. **Release GPU CTest (`-L gpu -j 1 -V`):**
   - Command: `ctest --test-dir build -C Release -L gpu -j 1 --output-on-failure -V -R "^(KiteMaterialGraphNodesTests|KiteMaterialInstanceTests|KiteMaterialFunctionsAndCutoutVisTests|KiteTextureStreamingAndMaterial2Tests)$"`
   - Result: **`3/3` PASSED (`100%`)** in `25.63s` real on NVIDIA GeForce RTX 3070:
     - `KiteMaterialInstanceTests`: Passed (`8.84s`; `compiles=1, PSNR=56.982 dB` on D3D12 & Vulkan)
     - `KiteMaterialFunctionsAndCutoutVisTests`: Passed (`9.25s`; `PSNR=55.9857 dB` D3D12 / `55.9858 dB` Vulkan)
     - `KiteTextureStreamingAndMaterial2Tests`: Passed (`7.52s`; D3D12 & Vulkan `Resident=43688B / Budget=47784B`, `Uploads=4`, `Swaps=6`, `Evictions=4`, Async `Queued=2/Completed=1/Failed=1/Placeholders=1`)
7. **Release Strict VFS Runtime Export (`verify_runtime_export.py`):**
   - Command: `python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m36-export-verify --configuration Release`
   - Result: **PASS** (`609.70s` — `empty`, `vehicle`, `spline`, `terrain`, and `project` static exports, DX12 & Vulkan detached preflight/startup, import audit, and `missing-package` negative checks all passed: `Selected static Runtime exports and detached native startup: PASS`).
8. **Interactive Editor GUI Visual Verification:** **`NOT RUN`** (headless automated build, CTest, and Strict VFS export verification environment).
