# Milestone 24 — Derived Octahedral vs Cubemap A/B Evaluation (`M24-B2.2` / `C24-04.2`)

- **Evaluation Harness:** `Tests/rendering/Test_M24OctahedralEvalTests.cpp` (`KiteM24OctahedralEvalTests`, CTest `M24OctahedralEval_dx12` & `M24OctahedralEval_vulkan`)
- **Hardware & Environment:** `NVIDIA GeForce RTX 3070` (`8232 MB` dedicated VRAM, discrete mobile GPU; Timestamp Frequency `1,000,000,000 Hz`), Direct3D 12 (`ID3D12Device14`) and Vulkan 1.3 (`Vulkan v1.4`), Debug & Release configurations on base commit `cbf26016`
- **Verdict:** **`Hold (Cubemap Default)`**

> [!IMPORTANT]
> `Octahedral` meets the **Resident VRAM Saving (`33.33% >= 25%`)**, **Mirrored Mip Border Gutter Parity (`0.0000` error)**, **Replacement/Fallback (`0` validation errors)**, and **Vulkan Release 1080p Sampling (`+0.052 ms` isolated / `+0.087 ms` Forward+ / `-0.004 ms` VisBuffer)** gates, **but fails three frozen promotion criteria** across backends/configurations:
> 1. **Conversion Cost (`<= +15%`):** `+85.17%` to `+120.44%` (`Oct256` runs `PrefilterOctahedralMipCS` + UAV barrier + `FillOctahedralBorderCS` across 5 mips).
> 2. **`1080p` Sampling Delta (`<= +0.10 ms`):** fails on D3D12 Release (`VisBufferResolve +1.686 ms`, `Microbench p95 0.876 ms` vs `0.473 ms`) and Debug microbenchmarks (`+0.245 ms` D3D12, `+0.186 ms` Vulkan).
> 3. **Visual / Seam Gate (`PSNR >= 42.0 dB` & `seam <= 0.015` across `{0.04..1.0}`):** smooth sky gradients achieve `55.93–75.74 dB` (`r >= 0.65` seam `0.0061–0.0104`), but sharp-edged mirror rooms (`ArchRoom r = 0.04`) drop to **`39.99 dB`** and sharp mirror horizon cusps show `0.4106` local edge jitter due to 33% fewer texels (`64.5k` vs `98.3k`) on rotated octahedral grids.
>
> Per the `C24-04.2` promotion rule, **`Cubemap` remains the default** (`SceneRenderSettings::ProbeStorageMode = ReflectionProbeStorageMode::Cubemap`), while `ReflectionProbeStorageMode::Octahedral` remains available opt-in for VRAM-bound configurations.

---

## 1. Frozen Promotion Gate Thresholds (Locked Prior to Execution)

| Gate | Requirement (`PLAN.md` / `ARCHITECTURE.md`) | Frozen Threshold |
| :--- | :--- | :--- |
| **Gate 1 — Visual & Seam Parity** | Chrome sphere across roughness `{0.04, 0.15, 0.35, 0.65, 1.0}` (front `+Z`, rear `-Z` 4 corners, `+Y` pole/equator) + Box/Sphere parallax + 4-probe blend across `CPUForward` & `VisibilityIndexed` | `PSNR >= 42.0 dB`, max seam discontinuity `<= 0.015`, mip border/corner gutter error `<= 1e-3` |
| **Gate 2 — Resident VRAM Saving** | Cached octahedral probe mip chain vs equivalent `TextureCube` mip chain (`Cube N -> Oct 2*N`, `RGBA16_SFLOAT`, coarsest mip `>= 4x4`) | Resident VRAM saving `>= 25.0%` |
| **Gate 3A — Conversion Cost** | Dynamic `Cube 128` -> `Oct 256` prefilter + border fill GPU timestamp time vs `CubemapPrefilter.hlsl` (`15` interleaved pairs after `3` warmup) | Conversion delta `<= +15.0%` |
| **Gate 3B — `1080p` Sampling Delta** | `1920x1080` ABBA fixed-camera scene (`OpaqueAndSky` & `VisBufferResolve`, `32` frames/mode) **plus** isolated `1920x1080` `ProbeSampleMicrobenchCS` (`41` interleaved dispatches after `8` warmup) | Pass & microbenchmark delta `<= +0.10 ms` |
| **Gate 4 — Replacement & Fallback** | Sliced replacement (`ReflectionCaptureMaxFacesPerFrame = 2`), `Octahedral <-> Cubemap` toggles, and forced allocation fault -> clean `Cubemap` fallback | `0` RHI validation errors, `0` dropped frames |

---

## 2. Aggregate Gate Matrix (Physical D3D12 & Vulkan, Debug & Release)

Timing runs execute in un-instrumented Phase B (`EnableValidation = false`, interleaved/ABBA counterbalanced) to avoid validation-layer shader instrumentation skew, while Phase A (`EnableValidation = true`) verifies all image, VRAM, fallback, and RHI validation invariants (`delta == 0`).

| Metric | D3D12 Debug | D3D12 Release | Vulkan Debug | Vulkan Release | Gate | Result |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **SmoothSky Min Fg LDR PSNR (`dB`)** | `55.9253` | `55.9253` | `55.9268` | `55.9268` | `>= 42.0` | PASS (Smooth) |
| **ArchRoom Min Fg LDR PSNR (`r=0.04`, `dB`)** | `39.9867` | `39.9867` | `39.9868` | `39.9868` | `>= 42.0` | **FAIL** |
| **Min Fg HDR Peak PSNR (`dB`)** | `41.1981` | `41.1981` | `41.1981` | `41.1981` | `>= 42.0` | **FAIL** (`ArchRoom r=1.0`) |
| **4-Probe + Parallax Fg LDR PSNR (`dB`)** | `56.4248` | `56.4248` | `56.4248` | `56.4248` | `>= 42.0` | PASS |
| **Max Mip 0..4 Border Gutter Error** | `0.000000` | `0.000000` | `0.000000` | `0.000000` | `<= 0.001` | PASS |
| **SmoothSky `r>=0.65` Max Seam Rel** | `0.0104` | `0.0104` | `0.0104` | `0.0104` | `<= 0.015` | PASS (`r>=0.65`) |
| **SmoothSky `r=0.04` Horizon Cusp Rel** | `0.4106` | `0.4106` | `0.4106` | `0.4106` | `<= 0.015` | **FAIL** (`y=0` sky cusp) |
| **Dyn Cube `128` -> Oct `256` VRAM Saving** | `33.33%` | `33.33%` | `33.33%` | `33.33%` | `>= 25.0%` | **PASS** |
| **Static Cube `64` -> Oct `128` VRAM Saving** | `33.33%` | `33.33%` | `33.33%` | `33.33%` | `>= 25.0%` | **PASS** |
| **Conversion Median (`Cube128` / `Oct256` ms)** | `0.466` / `1.027` | `0.231` / `0.503` | `0.508` / `0.964` | `0.067` / `0.124` | `<= +15%` | — |
| **Conversion Cost Delta (`%`)** | **`+120.44%`** | **`+117.26%`** | **`+89.72%`** | **`+85.17%`** | `<= +15%` | **FAIL** |
| **`1080p` Fwd `OpaqueAndSky` Delta (`ms`)** | `-3.405` | `-1.953` | **`+1.160`** | `+0.087` | `<= +0.10` | Partial |
| **`1080p` Vis `VisBufferResolve` Delta (`ms`)** | **`+11.138`** | **`+1.686`** | `-6.293` | `-0.004` | `<= +0.10` | Partial (**D3D12 FAIL**) |
| **`1080p` Isolated Microbench (`Cube`/`Oct` ms)** | `1.279` / `1.524` | `0.472` / `0.568` | `0.944` / `1.131` | `0.259` / `0.311` | — | — |
| **`1080p` Isolated Microbench Delta (`ms`)** | **`+0.245`** | `+0.096` | **`+0.186`** | `+0.052` | `<= +0.10` | **Debug FAIL / Rel PASS** |
| **Replacement + Forced Fallback + ValErr=0** | PASS (`0`) | PASS (`0`) | PASS (`0`) | PASS (`0`) | `0` err | **PASS** |
| **Gate Verdict** | **`HOLD`** | **`HOLD`** | **`HOLD`** | **`HOLD`** | All Pass | **`Hold (Cubemap Default)`** |

---

## 3. Detailed Visual & Seam Breakdown (`512x512`, CPUForward & VisibilityIndexed)

### 3.1 Roughness Sweep Across `+Z` Fold, `-Z` 4-Corner Split, and `+Y` Pole/Equator

Representative Vulkan & D3D12 parity metrics (`512x512` `RGBA16_FLOAT`; Forward and Visibility Buffer match within `<= 0.004 dB`):

| Environment & Roughness | Worst-View Fg LDR PSNR (`dB`) | Worst-View Fg HDR Peak PSNR (`dB`) | Worst-View Adj. Jump Rel (`Front / -Z / +Y Pole`) | Notes |
| :--- | :---: | :---: | :---: | :--- |
| `SmoothSky r = 0.04` | `55.93` | `50.83` | `0.3911 / 0.3921 / 0.4106` | `AtmosphericSkybox.hlsl` uses `pow(dir.y, 1.1)` above `y=0` and `pow(-dir.y, 0.5)` below `y=0`, creating an infinite-slope `y=0` horizon cusp sampled on rotated octahedral diagonals vs axis-aligned cubemap texels. |
| `SmoothSky r = 0.15` | `65.58` | `56.56` | `0.1702 / 0.1681 / 0.1829` | Prefiltering smooths the `y=0` cusp; PSNR rises by `+9.6 dB`. |
| `SmoothSky r = 0.35` | `73.31` | `66.74` | `0.0225 / 0.0220 / 0.0352` | Strong cross-route agreement (`> 73 dB`). |
| `SmoothSky r = 0.65` | `70.36` | `59.08` | `0.0067 / 0.0065 / 0.0104` | All views below `0.015` threshold (`<= 0.0104`). |
| `SmoothSky r = 1.00` | `60.73` | `45.04` | `0.0063 / 0.0065 / 0.0078` | All views below `0.015` (`16x16` coarsest oct mip vs `8x8x6` cube mip). |
| `ArchRoom r = 0.04` | **`39.99`** | `42.39` | `0.5955 / 0.7156 / 0.6711` | Razor-sharp emissive box edges at mip 0: `254x254` inner oct (`64.5k` diamond texels) vs `128x128x6` cube (`98.3k` square texels) differs along sharp silhouette transitions (`< 42.0 dB` gate). |
| `ArchRoom r = 0.15` | `51.35` | `48.44` | `0.2852 / 0.3364 / 0.3188` | Clear PASS on PSNR. |
| `ArchRoom r = 0.35` | `65.64` | `64.59` | `0.0269 / 0.0249 / 0.0381` | Peak cross-format agreement (`> 65 dB`). |
| `ArchRoom r = 0.65` | `63.21` | `55.99` | `0.0161 / 0.0151 / 0.0366` | Smooth broad reflections match well. |
| `ArchRoom r = 1.00` | `51.11` | `41.20` | `0.0402 / 0.0487 / 0.0933` | HDR peak PSNR dips slightly on coarsest mip (`14x14` inner vs `8x8x6`). |
| `4-Probe + Parallax (Box+Sphere)` | `56.42` | `> 48.0` | `0.1982` (`ArchRoom` edges) | Identical multi-probe blend & Box/Sphere parallax behavior across Forward & VisBuffer. |

---

## 4. Resident VRAM & Bandwidth Breakdown

Using verified `ReflectionCaptureContract` formulas (`RGBA16_SFLOAT`, `5` mips):
- **Dynamic Capture (`Cube 128 -> Oct 256`, coarsest mip `16x16 >= 4x4`):**
  - `Cubemap` (`128 -> 8`, 6 faces): **`1,047,552 B` (`1.00 MiB`)** per prefiltered probe texture
  - `Octahedral` (`256 -> 16`, single 2D chain with 1-texel border gutters): **`698,368 B` (`0.67 MiB`)** per probe texture (plus `CaptureCoordinator` drops `RawCubemap` immediately upon octahedral publication)
  - **Net Resident Texture Saving:** **`349,184 B` (`33.33%`)** per probe (`1,396,736 B` saved across 4 active probes)
- **Static Prefiltered (`Cube 64 -> Oct 128`, coarsest mip `8x8 >= 4x4`):**
  - `Cubemap`: **`261,888 B`** -> `Octahedral`: **`174,592 B`** (**`87,296 B` / `33.33%`** saved)

---

## 5. Timing & Performance Analysis

### 5.1 Conversion Cost (`Cube 128 -> Cube 128` vs `Cube 128 -> Oct 256`)

Even though `Oct 256` shades ~`33.3%` fewer GGX texels than `Cube 128` (`64,516` vs `98,304` base texels), `PrefilterCubemapToOctahedral` runs **two dispatches per mip plus 5 Compute->Compute UAV barriers** (`PrefilterOctahedralMipCS` -> `UAV barrier` -> `FillOctahedralBorderCS`), causing `+85%` to `+120%` higher GPU execution time on both backends:

- **D3D12 Release:** `0.2314 ms` median (`0.3626 ms` p95) -> `0.5028 ms` median (`0.7366 ms` p95) = **`+117.26%`**
- **Vulkan Release:** `0.0669 ms` median (`2.0105 ms` p95) -> `0.1239 ms` median (`2.3572 ms` p95) = **`+85.17%`**
- **D3D12 Debug:** `0.4659 ms` median -> `1.0271 ms` median = **`+120.44%`**
- **Vulkan Debug:** `0.5079 ms` median -> `0.9636 ms` median = **`+89.72%`**

### 5.2 `1920x1080` Fixed-Camera Scene & Isolated Probe-Sampling Microbenchmark

- **Isolated `1920x1080` `ProbeSampleMicrobenchCS` (4 active probes, `EvaluateMultiProbeBlendHLSL`, 41 interleaved dispatches):**
  - **Vulkan Release:** `Cube = 0.2591 ms` (`p95 = 0.2601`), `Oct = 0.3113 ms` (`p95 = 0.3123`), delta = **`+0.0522 ms`** (`+20.2%`, passes `<= +0.10 ms` in Release)
  - **D3D12 Release:** `Cube = 0.4721 ms` (`p95 = 0.4731`), `Oct = 0.5683 ms` (`p95 = 0.8755`), delta = **`+0.0963 ms`** (`+20.4%`, borderline passes median `<= +0.10 ms`, `p95` spike `+0.402 ms`)
  - **Debug (un-instrumented Phase B):** D3D12 **`+0.2447 ms`**, Vulkan **`+0.1864 ms`** (`> +0.10 ms`)
  - Hardware `TextureCube` evaluates trilinear mip + seamless edge filtering in one native texture op (`SampleLevel`), whereas software `Octahedral` executes `OctahedralEncodeDir` + two per-mip UV remaps + two `Texture2D` fetches + `lerp`, increasing instruction count and texture taps by ~2x (~20% slower on RTX 3070 in Release).
- **Fixed-Camera `1920x1080` Scene (`16` PBR spheres, 4 dynamic probes, ABBA counterbalanced):**
  - **Vulkan Release:** `OpaqueAndSky` `2.181 -> 2.268 ms` (`+0.0865 ms`), `VisBufferResolve` `1.016 -> 1.012 ms` (`-0.0043 ms`)
  - **D3D12 Release:** `VisBufferResolve` `8.137 -> 9.823 ms` (**`+1.6860 ms`** — fails `<= +0.10 ms` due to dual-tap `switch(slot)` live register pressure in the monolithic Visibility resolve shader)

---

## 6. Verification & Artifacts

- **Commands & Artifacts:**
  - Debug: `ctest --test-dir build -C Debug -R "^M24OctahedralEval_" -V --output-on-failure` -> **`2/2 PASS`** (`450.46 s`; JSON reports under `build/Tests/M24OctahedralEval/Debug/{dx12,vulkan}/`)
  - Release: `ctest --test-dir build -C Release -R "^M24OctahedralEval_" -V --output-on-failure` -> **`2/2 PASS`** (`297.15 s`; JSON reports under `build/Tests/M24OctahedralEval/Release/{dx12,vulkan}/`)
- **Policy Outcome (`Hold (Cubemap Default)`):**
  - `SceneRenderSettings::ProbeStorageMode` and `ResolveEffectiveViewRoute()` continue defaulting to **`Cubemap`**.
  - Users or quality presets requiring reduced reflection VRAM (`33.33%` savings) can opt in via `SceneRenderSettings::ProbeStorageMode = ReflectionProbeStorageMode::Octahedral` or per-probe `ReflectionProbeComponent::StorageMode = ReflectionProbeStorageMode::Octahedral`, with automatic runtime fallback to `Cubemap` if allocation or prefiltering fails.
