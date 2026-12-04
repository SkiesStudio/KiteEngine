# Milestone 28 Scene Rendering & Runtime Scorecard

**Status**: Complete (verified on post-edit Release + Debug builds)  
**Test Harness**: `Tests/src/Test_M28AcceptanceAndScorecard.cpp` (`KiteM28AcceptanceAndScorecardTests`)  
**Hardware / Environment**: Windows x64, 16 CPU scheduler threads, NVIDIA GeForce RTX 3070 (8232 MB VRAM; D3D12 Bindless Tier 2 / Mesh Shaders / HWRT Tier 3; Vulkan 1.3/1.4 Bindless Tier 1)  
**Baseline Anchor**: Post-M26 / M32 trunk (`04b893b7`), Release & Debug builds with DXC / SPIR-V shader paths (`KiteM28*` test suite)

---

## 1. Executive Verdict & Acceptance Gates

All Milestone 28 acceptance gates passed across both **Direct3D 12** and **Vulkan** with zero NRI validation errors (`0` `[NRI Error]`) in default Release/Debug CTest (`512x288`, `EnableValidation = true`), isolated `1920x1080` validated sanity runs, and the `1,000`-frame `1920x1080` unvalidated soak (`--soak --frames 1000 --width 1920 --height 1080 --no-validation`, `472.75 s`).

| Acceptance Gate | Threshold / Target | Direct3D 12 Observed | Vulkan Observed | Verdict |
| :--- | :--- | :--- | :--- | :--- |
| `M28_ProbeParityAndOctahedral` PSNR (1080p soak / 512x288 CTest) | `>= 42.0 dB` (acceptance) | `50.9855 dB` (1080p) / `51.7502 dB` (512x288) | `50.9856 dB` (1080p) / `51.7503 dB` (512x288) | **PASS** (Octahedral held via [M28_OCTAHEDRAL_EVALUATION.md](M28_OCTAHEDRAL_EVALUATION.md)) |
| `M28_LayeredDecalsAndMasks` Visibility vs Forward PSNR | `>= 45.0 dB` | `66.1079 dB` (1080p) / `66.0274 dB` (512x288) | `66.1079 dB` (1080p) / `66.0274 dB` (512x288) | **PASS** |
| `M28_LayeredDecalsAndMasks` DecalBufferPass @ `1920x1080` (`TileCull + Project`, Release `--no-validation`) | `<= 0.50 ms` median (`p50`) | **`0.18944 ms`** (`0.057344 + 0.132096`, `p95=0.402739 ms`) | **`0.145408 ms`** (`0.053696 + 0.090864`, `p95=0.626227 ms`) | **PASS** |
| `M28_IntegratedSceneUnification` Visibility vs Forward PSNR | `>= 40.0 dB` | `46.111 dB` (1080p) / `50.0412 dB` (512x288) | `46.111 dB` (1080p) / `50.0412 dB` (512x288) | **PASS** |
| 1000-Frame `1920x1080` Soak GPU Time (`p50` / `p95`) | Stable `< 16.67 ms` p50 | **`7.75782 ms`** / `18.749 ms` | **`6.23155 ms`** / `12.9684 ms` | **PASS** |
| 1000-Frame `1920x1080` Soak Memory Drift | `mem_delta_bytes == 0` | `879,587,328 -> 879,587,328 B` (`0` delta) | `989,291,184 -> 989,291,184 B` (`0` delta) | **PASS** |
| NRI Validation Errors (CTest Release & Debug + Isolated 1080p) | `0` `[NRI Error]` | `0` `[NRI Error]` | `0` `[NRI Error]` | **PASS** |

---

## 2. Verification Matrix (Post-Final-Edit Runs)

| Run Command | Config / Resolution | Validation | Duration | Result |
| :--- | :--- | :--- | :--- | :--- |
| `.\build\Tests\Release\KiteM28AcceptanceAndScorecardTests.exe --soak --frames 1000 --width 1920 --height 1080 --no-validation` | Release `1920x1080`, `1,000` frames (`warmup=64`, D3D12 + Vulkan) | Off (`0`) | `472.75 s` | **PASS** (`0` `[FAIL]`, `0` `[NRI Error]`) |
| `.\build\Tests\Release\KiteM28AcceptanceAndScorecardTests.exe --backend d3d12 --frames 16 --width 1920 --height 1080` | Release `1920x1080`, `16` frames (D3D12 isolated) | On (`1`) | Passed (`exit=0`) | **PASS** (`0` `[NRI Error]`, `DecalBufferPass_p50_ms=0.143872`) |
| `.\build\Tests\Release\KiteM28AcceptanceAndScorecardTests.exe --backend vulkan --frames 16 --width 1920 --height 1080` | Release `1920x1080`, `16` frames (Vulkan isolated) | On (`1`) | `192.72 s` | **PASS** (`0` `[NRI Error]`, `DecalBufferPass_p50_ms=0.746928` under VK validation) |
| `ctest --test-dir build -C Release -R "^KiteM28AcceptanceAndScorecardTests$" --output-on-failure -V -j 1` | Release `512x288`, `6` frames (D3D12 + Vulkan) | On (`1`) | `307.22 s` | **PASS** (`0` `[NRI Error]`) |
| `ctest --test-dir build -C Debug -R "^KiteM28AcceptanceAndScorecardTests$" --output-on-failure -V -j 1` | Debug `512x288`, `6` frames (D3D12 + Vulkan) | On (`1`) | `326.78 s` | **PASS** (`0` `[NRI Error]`) |

> [!NOTE]
> When running **both** backends sequentially inside a **single** process at `1920x1080` with `EnableValidation = true`, the secondary Vulkan initialization hit an out-of-process exit (`4294967295`) during Vulkan shader/validation setup after tearing down D3D12. Both isolated `1920x1080` validation runs (`--backend d3d12` and `--backend vulkan`) and the default `512x288` dual-backend CTest runs (Release & Debug) completed cleanly with `0` `[NRI Error]`.

---

## 3. Fixture 2 & Fixture 3 Full Breakdown (Release, `1920x1080`)

### 3.1 `M28_LayeredDecalsAndMasks` (Release, `1920x1080`, `--no-validation`)
Fixture 2 evaluates 64 active oriented decals across layer-masked surfaces (`LayerMask`) with decoupled DBuffer normal encoding (`t14`, `R16G16_FLOAT` octahedral) and independent roughness + metallic (`t15`, `R8G8_UNORM`) across VisBuffer (`M28-D0.1`/`D0.3a`) and Forward routes:

- **Direct3D 12**: `vis_vs_fwd_psnr = 66.1079 dB`, `DecalBufferPass p50 = 0.18944 ms` (`TileCull = 0.057344 ms`, `Project = 0.132096 ms`), `p95 = 0.402739 ms`.
- **Vulkan**: `vis_vs_fwd_psnr = 66.1079 dB`, `DecalBufferPass p50 = 0.145408 ms` (`TileCull = 0.053696 ms`, `Project = 0.090864 ms`), `p95 = 0.626227 ms`.
- *(With strict API validation enabled at `1920x1080`, D3D12 measured `0.143872 ms` p50 / `0.146432 ms` p95, and Vulkan measured `0.746928 ms` p50 / `0.832512 ms` p95 due to validation/debug-printf instrumentation.)*

### 3.2 `M28_IntegratedSceneUnification` (1,000-Frame Soak @ `1920x1080`, Release `--no-validation`)
Integrated scene combining Reflection Probe parity, `ScreenSpaceReflections` + `PlanarResolve`, layered decals + WPO displaced Nanite receivers (`VisBufferStage1ExtractWPO`), and M28 composite motion vectors (`MotionVectorsVisComposite`):

| Pass / Metric (`1000` samples) | Direct3D 12 (`p50` / `p95`) | Vulkan (`p50` / `p95`) | Notes |
| :--- | :--- | :--- | :--- |
| **Frame Total CPU Time** | `45.2194 ms` / `214.141 ms` | `31.2788 ms` / `37.5076 ms` | Includes host test harness & stats collection |
| **Frame Total GPU Time** | **`7.75782 ms`** / `18.749 ms` | **`6.23155 ms`** / `12.9684 ms` | Full M26 Nanite + M28 Probes/Decals/SSR/Planar/TAA |
| `VisBufferStage1Extract` | `0.109568 ms` / `0.212019 ms` | `0.10752 ms` / `0.182272 ms` | Includes M28 WPO-aware stage-1 receiver extract |
| `PreOpaqueReceiverPrep` | `0.019456 ms` / `0.041984 ms` | `0.012288 ms` / `0.022528 ms` | Pre-opaque depth/normal prep for DecalBuffer |
| `DecalTileCull` | `0.09728 ms` / `0.161792 ms` | `0.080896 ms` / `0.123904 ms` | 16x16 compute tile culling (integrated scene) |
| `DecalProject` | `0.185344 ms` / `0.987955 ms` | `0.142336 ms` / `0.287744 ms` | `TileCull + Project` p50 = `0.282624 ms` (DX12) / `0.223232 ms` (VK) |
| `VisMaterialEvaluate` | `0.41472 ms` / `2.39877 ms` | `0.382656 ms` / `1.40207 ms` | VisBuffer material shading + DBuffer `t14`/`t15` read |
| `VisDeferredLighting` | `0.986112 ms` / `2.92465 ms` | `0.456704 ms` / `0.889907 ms` | Cluster lighting + reflection probe evaluation |
| `MotionVectorsVisComposite` | `0.03584 ms` / `0.367667 ms` | `0.04096 ms` / `0.316621 ms` | Displaced/Nanite VisBuffer motion-vector composite |
| `PlanarResolve` | `0.120832 ms` / `1.37334 ms` | `0.129024 ms` / `0.509184 ms` | Planar reflection resolve |
| `SSRCompute` | `1.52166 ms` / `2.9506 ms` | `1.31277 ms` / `2.26447 ms` | Screen-space reflections trace |
| `SSRApply` | `1.3655 ms` / `3.00969 ms` | `1.42848 ms` / `2.24256 ms` | SSR composite into scene color |
| `TAAResolve` | `0.386048 ms` / `1.44425 ms` | `0.374784 ms` / `0.82647 ms` | Temporal resolve with M28 VisBuffer motion vectors |
| **Process Memory Delta (`1000` frames)** | `0 B` (`879,587,328 -> 879,587,328 B`) | `0 B` (`989,291,184 -> 989,291,184 B`) | Zero leak / runaway allocation |

---

## 4. `RenderTransientGraph` Aliasing & Probe Storage Decisions

### 4.1 `RenderTransientGraph` Policy & Placed-Heap Handoff (`M29B`)
- **M28 Graph Policy Complete (`C28-07.0b`)**: All 5 M28 transient targets in `RHISceneRendererPasses.cpp` declare `allowAlias = true` (asserted in `KiteM28ContractAndPolicyTests`).
- **Why Runtime Telemetry Reports `transient_uses_aliasing=0`**:
  - `Engine/RHI/src/RHIDevice.cpp` explicitly keeps `SupportsTransientResourceAliasing = false` (`PROBE REQUIRED` on D3D12 and Vulkan) until **M29B** qualifies placed-heap / barrier aliasing across drivers.
  - Because `SupportsTransientResourceAliasing == false`, `RenderTransientFrame.cpp` compiles an unaliased allocation plan at `1920x1080`:
    - Direct3D 12: `transient_unaliased_bytes = 192,282,624` (`~183.38 MiB`), `transient_allocated_bytes = 192,282,624`, `transient_alias_events = 0`.
    - Vulkan: `transient_unaliased_bytes = 192,798,720` (`~183.87 MiB`), `transient_allocated_bytes = 192,798,720`, `transient_alias_events = 0`.
  - When M29B qualifies placed-heap aliasing, M28's `allowAlias = true` flags require no M28 graph rewrite.

### 4.2 Promoted Storage & Format Decisions
1. **Reflection Probe Storage (`M28-D0.4`)**: **Hold (`Cubemap` Default)** — archived in [M28_OCTAHEDRAL_EVALUATION.md](M28_OCTAHEDRAL_EVALUATION.md). Octahedral probes measured `50.9855 dB` (`1080p`) / `51.7502 dB` (`512x288`) PSNR against Cubemap across both backends (below the `55 dB` lossless threshold, zero meaningful bandwidth win while forcing shader seam overhead).
2. **Decal Buffer Layout (`M28-D0.1`)**: Promoted **Oct-encoded Normal (`t14`, `R16G16_FLOAT`) + Independent Roughness/Metallic (`t15`, `R8G8_UNORM`)**, replacing packed SNORM8 roughness/metalness quantization artifacts while keeping full `0..1` range across D3D12 & Vulkan.
3. **Sub-Capture History & `RetireView` (`M28-D0.2` / `M28-D1.2`)**: `CaptureViewStateGuard` isolates main-view exposure/decal/TAA/SSR history from Editor/Preview sub-captures (`m_SubCaptureDecalHash`, `PSNR = 100.0 dB` pre/post sub-capture), and `RetireView(viewKey)` releases per-view resources cleanly across dynamic multi-view lifecycles and resize sweeps (`mem_delta_bytes = 0`).

---

## 5. Known Downstream Handoffs (`M29` / `M29B` / `M30`)

- **M29B (`Transient VRAM & Placed Aliasing`)**: Qualify `SupportsTransientResourceAliasing = true` and verify placed-heap aliasing savings over the `~183 MiB` `1920x1080` unaliased transient peak observed here (`allowAlias = true` already armed on all 5 M28 transient targets).
- **M29 (`DX12/VK Stability & Validation`)**: Investigate in-process dual-backend `1920x1080` strict-validation memory headroom when initializing Vulkan immediately after D3D12 teardown in the same process.
- **M16 RT Integration (`DEFERRED`)**: Live `RT-08D` hardware ray-traced reflection/GI probe integration stays flagged `DEFERRED (pending M16 RT)`, while `Tests/src/Test_M28ContractAndPolicy.cpp` enforces `UseHybridRayTracing` / `EffectiveReflectionRoute` fallback parity cleanly.
