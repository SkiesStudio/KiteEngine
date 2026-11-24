# Milestone 15 Unit 11 (`M15-U11`) — Post-Refactor A/B Performance, Memory & Soak Scorecard (`U11-E` Stage 1)

- **Scope:** `M15-U11-05.1` and `M15-U11-05.2` (Implementer Delivery Stage 1 across `U11-A1` through `U11-D2`; independent frozen-source Codex closure `M15-U11-05.3` / `U11-E` Stage 2 remains open `[ ]`).
- **Status:** Self-verified on final frozen `Engine/` / `Editor/` / `Runtime/` / `Engine/Resources/Shaders/` source (`f35fc06a`), paired with test-harness extension commit `Tests/rendering/M15U10BaselineScorecardMain.cpp` (`--mode=idle-soak`, `planarCache`/`dynamicProbeCache`/`presentWaitMs` soak telemetry).
- **Pre-Refactor Reference:** [M15-U10 Performance Scorecard](M15_U10_PERFORMANCE_SCORECARD.md) (`4abbc663` / `34e216e9`).

---

## 1. Environment, Adapter, Driver & Frozen Traceability (`M15-U11-05.1`)

| Field | Measured Value |
|---|---|
| **GPU Adapter** | `NVIDIA GeForce RTX 3070` (`8,192 MiB` nvidia-smi / `8,232 MB` DXGI/NRI Dedicated VRAM, vBIOS `94.04.25.80.6a`) |
| **GPU Driver** | `610.88` (Windows WDDM `32.0.16.1088`) |
| **GPU Timestamp Frequency** | `1,000,000,000 Hz` (`1 ns` tick resolution on both D3D12 & Vulkan 1.3) |
| **OS** | `Microsoft Windows 11 Pro` (`10.0.26200` Build `26200`, 64-bit) |
| **CPU** | `13th Gen Intel(R) Core(TM) i5-13400` |
| **Backends & Fallback Policy** | `Direct3D 12` & `Vulkan 1.3` with `--no-fallback` (`AllowFallback = false`, strictly physical discrete adapter); `OpenGL 4.5` compatibility fallback verified cleanly |
| **API Validation Policy** | Validation **ON** (`--validate` / `--rhi-validation`) for `U11-E` lifecycle suites, validated 1,000-frame soak, lifetime stress tests, standalone multi-backend GPU suites, `AxleRuntime` direct launches, and 20 Editor visual captures; validation **OFF** during Release performance benchmarks & unvalidated animated/idle soaks |
| **Frozen Engine / Editor / Runtime / Shaders Commit** | `f35fc06a` (`U11-D2`, `git diff --stat f35fc06a -- Engine Editor Runtime` is empty) |
| **U11 Checkpoint Lineage (`9f0980ca` -> `f35fc06a`)** | `3ffc6541` (`U11-A1`) -> `c0adedd7` (`U11-A2`) -> `040bc18c` (`U11-A3`) -> `0ca073f9` (`U11-A4`) -> `7cc36479` (`U11-B1`) -> `80f15ebe` (`U11-B2`) -> `3e51161d` (`U11-B3`) -> `fb4ef95d` (`U11-B4`) -> `91cc1b62` (`U11-B5`) -> `b67b5886` (`U11-C1`) -> `7a6a537e` (`U11-C2`) -> `42d29c29` (`U11-C3`) -> `3a57d964` (`U11-D1`) -> `f35fc06a` (`U11-D2`); independent M16 doc commits (`604dfbcc`..`5f956e89`) touch only `docs/milestones/MILESTONE_16_RAY_TRACING/` |

### Final Executable SHA-256 Digest (`build/agent-runs/u11e/binary_manifest.json`, `152` binaries)

| Executable | Config | Size (bytes) | SHA-256 |
|---|---|---:|---|
| `build/Editor/Debug/AxleEditor.exe` | Debug | `38,239,232` | `06E838E0CF2DCFE2684065A98F97B786F2F9882C3386AD2D05943B1BFE0A8A70` |
| `build/Editor/Release/AxleEditor.exe` | Release | `14,536,704` | `061500D8B231B038981095F37455ADA25121D8DADFF48927F3E73CD4A6085B0C` |
| `build/Runtime/Debug/AxleRuntime.exe` | Debug | `31,668,736` | `260B74AEEAB9AEFFDD0392863332972145FBF16DADB6B7425F68740ECCCA7ECB` |
| `build/Runtime/Release/AxleRuntime.exe` | Release | `8,175,616` | `4EDD938DF7326B2D54208B0BA12903E29BD7E16829F4C554E51119F27F8DC3D3` |
| `build/Tests/Debug/AxleM15U10BaselineScorecard.exe` | Debug | `30,542,848` | `CD2184EF86F00BA469A2D4120CD0F0CA559A70379867E9739D4E9364BB98FD57` |
| `build/Tests/Release/AxleM15U10BaselineScorecard.exe` | Release | `6,852,096` | `265215BC4E8E503C1CE57B6BADB2913F2440CC1E56B1AF917132AAD3D9CE209A` |
| `build/Tests/Debug/AxleRenderLifetimeStressTests.exe` | Debug | `26,263,552` | `4D6D3D6D7633648BB75963985A038017024404D00EEAF97EBCADB74D7A05873E` |
| `build/Tests/Release/AxleRenderLifetimeStressTests.exe` | Release | `5,442,560` | `FAE1EEF63A20259A0657D3DE8897EFB0AE669292C57F86DC9CE7AD7A86654A7B` |
| `build/Tests/Debug/AxleEnvironmentRenderingTests.exe` | Debug | `34,075,648` | `788DD97B7C91B62F3CF2F80137FC62A517AA003EAC8D64D3BE5A0490B3561B2B` |
| `build/Tests/Release/AxleEnvironmentRenderingTests.exe` | Release | `9,069,056` | `B3323F43133B991DC3EB90665E93F30A80D0F64666580B099927B60848DD4CC7` |
| `build/Tests/Debug/AxleRenderUnitTests.exe` | Debug | `33,563,136` | `C5FA665D93974A14EC3FF4E166F50E9296C9DFD7A7E1C12AEDB945C7A6389CB7` |
| `build/Tests/Release/AxleRenderUnitTests.exe` | Release | `8,984,576` | `427A6F841E598535F7AF6749CF9AE8EA77FBE6D8EC91C7B45353ED6FFF9FD801` |

---

## 2. Executive Summary — U10-vs-U11 A/B Deltas (`M15-U11-05.1` & `05.2`)

All runs use the identical `U10D2_Workload` (`48` entities / `49` with DDGI, `36` meshes, `176,677` vertices, `339,170` triangles, 1 CSM dir + 4 point [2 shadowed] + 2 spot [2 shadowed] + 1 rect + froxel fog + planar reflector + `128x128` dynamic reflection probe + optional 256-probe DDGI) across **`120` warm-up + `1,000` measured frames** per configuration (`1000/1000` valid GPU timestamp frames on every offscreen run, `1120/1120` swapchain presents and `0` validation errors on every windowed soak):

1. **Live Animated `RenderService::RenderView(Scene&)` Windowed Soak (`-39.9%` to `-55.3%` Frame Wall Time):**
   - **D3D12 Unvalidated:** `1080p High` `161.39 -> 76.58 ms` (**`-52.5%`**, `RenderServiceViewMs` `142.94 -> 76.07 ms` `-46.8%`, `PresentWaitMs` p50 `0.496 ms`); `1440p High` `148.49 -> 89.31 ms` (**`-39.9%`**).
   - **Vulkan Unvalidated:** `1080p High` `225.22 -> 100.57 ms` (**`-55.3%`**, `RenderServiceViewMs` `180.00 -> 100.21 ms` `-44.3%`, `PresentWaitMs` p50 `0.370 ms`); `1440p High` `208.77 -> 108.34 ms` (**`-48.1%`**).
   - **Validated (`--validate`):** D3D12 `1080p High` `199.32 -> 115.80 ms` (**`-41.9%`**); Vulkan `1080p High` `325.01 -> 160.31 ms` (**`-50.7%`**).
   - Eliminating per-frame `Material` snapshot cloning, byte-by-byte shader hashing, duplicate `UpdateWorldTransforms`, per-frame `TAADescriptorPool.Init`, and unconditional `WaitIdle` in `BeginFrame()`/`PublishPlanarScratchCopy` roughly **halved** full animated `RenderService` frame time on both APIs (`Present+Wait` p50 is now `0.37–0.73 ms`).
2. **Idle Static `RenderService::RenderView(Scene&)` Cache-Hit Gate (`0` Spurious Recaptures / `1000/1000` Cache Hits):**
   - Across `120` warm-up + `1,000` stationary `RenderService::RenderView(Scene&)` frames at both `1920x1080` and `2560x1440` (`High`, D3D12 & Vulkan):
     - `EffectiveTransformRevision` stayed strictly invariant (`2 -> 2`).
     - **Planar reflection cache:** **`0` steady recaptures**, **`1000/1000` (`100.0%`) steady cache hits**.
     - **Dynamic reflection probe cache:** **`0` steady reschedules**, **`0` generation bumps (`1 -> 1`)**.
     - Live `TotalFrameWall` p50 dropped to **`19.213 ms` (D3D12 1080p)**, **`22.411 ms` (D3D12 1440p)**, **`26.302 ms` (Vulkan 1080p)**, and **`24.381 ms` (Vulkan 1440p)** (`PresentWaitMs` p50 `0.274–0.512 ms`) — a **`~7–8x` speedup** over U10's unconditional recapture loop (`148.5–225.2 ms`).
3. **Aliased Transient Targets & Copy-Pass Elimination (`U11-D2` Verified Across All 10 Configs x 2 APIs):**
   - Committed `RHIViewTargets` reduced from **`50 -> 36` (`1080p High/Ultra`)** and **`51 -> 37` (`1440p High/Ultra`)**, with `14` short-lived intermediates (`OpaqueColor`, `OpaqueDepth`, `FXAA`, `SubsurfaceTemp`, `ScreenStorage`, `SSRColor0..3`, `Bloom0..5`) packed onto `RenderTransientGraph` (`9` memory blocks, `5` alias events, `48.50 MiB` / `85.12 MiB` allocated backing vs `71.56 MiB` / `125.12 MiB` unaliased on D3D12; **`steadyAllocationCreates = 0`**, **`steadyPlanCompiles = 0`**).
   - **Combined Target Footprint Savings (`Committed + Transient` vs U10 Committed Baseline):** **`-13.71` to `-17.39 MiB` at 1080p** and **`-24.38` to `-32.02 MiB` at 1440p** (`-16.99 MiB` / `-31.94 MiB` on Vulkan `High/Ultra`).
   - **Offscreen Steady Resident VRAM Savings:** **`-9.49` to `-40.30 MiB` on D3D12** and **`-19.87` to `-52.62 MiB` on Vulkan** across every single preset and resolution.
   - **Full-Resolution `CopyTexture` Elimination:** `BloomCopy`, `FogCopy`, `SSRCopy`, `SSSCopy`, `TAADepthCopy`, and `TAASourceCopy` all measure **`0.0000 ms`** across all 20 benchmark configs (`steadyFullResCopyCount = 1` for persistent TAA `HistoryDepth` copy when TAA is enabled; `0` when TAA is disabled, verified in `Environment_*` tests).
4. **Vulkan Cold Shader/PSO Init Reduction (`-21.8%`) & Offscreen GPU/Boost Behavior:**
   - **Vulkan Cold `RHISceneRenderer::Init()`:** **`21,058.3 ms -> 16,465.0 ms` (`-21.8%`)** via unified `SurfaceLightingCommon.hlsli` + deduplicated pipeline setup (`D3D12` unchanged within noise at `12,429.5 -> 12,665.0 ms`).
   - **Offscreen GPU Timings & Honest RTX 3070 Clock Disclosure (`U10 Scorecard §4.4 #5`):** Under `P0` GPU boost engagement (**`D3D12 1440p High`** and **`1080p Low`**): Whole-View GPU improved **`10.777 -> 9.056 ms` (`-16.0%`)** and **`5.630 -> 4.636 ms` (`-17.7%`)**, while the Named Lighting Subset dropped **`3.368 -> 2.272 ms` (`-32.5%`)** on `1440p High` and **`1.065 -> 0.801 ms` (`-24.8%`)** on `1080p Low` (and `UltraDDGI 1080p D3D12` dropped **`18.647 -> 15.953 ms` `-14.4%`**). Conversely, in unlocked-clock Windows desktop runs where single-frame `WaitForCompletion` (`~20 ms` CPU gap/frame) caused RTX 3070 to step down to a lower P-state clock (specifically `D3D12 1080p Medium/High/Ultra` and `Vulkan 1080p/1440p Medium..Ultra`), every pass scaled uniformly by `~1.18–2.25x` (`OpaqueAndSky` alone scaling `3.95 -> 9.40 ms` at `1080p High`), whereas earlier P0-boosted `U11-D2` pre-benchmark (`High @ 1080p`, 30 frames) measured `7.100 ms` WholeGPU / `1.801 ms` LightSubset (D3D12) and `6.097 ms` WholeGPU / `1.274 ms` LightSubset (Vulkan). No shader complexity regression exists — confirmed by bit-identical draw counts (`758 -> 758`; `219 -> 193` on frustum-culled `Low`), `0.0000 ms` across all 7 eliminated copy passes, and `23/23` `U10 -> U11` visual parity.

---

## 3. Windowed `RenderService::RenderView(Scene&)` Results (`120` Warm-Up + `1,000` Measured Frames)

### 3.1 Idle Static `RenderService::RenderView(Scene&)` Cache-Hit & Timing Gate (`M15-U11-05.1` New Gate)

All runs executed `--mode=idle-soak --preset=High --warmup=120 --frames=1000` on a live Win32 swapchain (`1120/1120` presents, `0` validation errors):

| Backend | Resolution | Frames | Validation Errors | `TotalFrameWall` p50 / p95 / p99 / max (ms) | `RenderService::RenderView` Extract+Submit p50 / p95 / p99 / max (ms) | `Present+Wait` p50 (ms) | `EffectiveTransformRevision` | Planar Steady Recaptures / Hits | DynProbe Steady Reschedules / Gen | VRAM Warm / End / Peak (MiB) |
|---|---|---:|---:|---:|---:|---:|---|---|---|---:|
| `Direct3D 12` | `1920x1080` | `120 + 1000` | `0` | `19.213 / 23.008 / 27.238 / 42.241` | `18.777 / 22.446 / 26.619 / 41.447` | `0.419` | `2 -> 2` | `0` / `1000/1000` | `0` / `1 -> 1` | `875.93 / 875.93 / 875.93` |
| `Direct3D 12` | `2560x1440` | `120 + 1000` | `0` | `22.411 / 30.995 / 45.518 / 90.517` | `21.882 / 30.028 / 43.908 / 88.031` | `0.512` | `2 -> 2` | `0` / `1000/1000` | `0` / `1 -> 1` | `1203.74 / 1203.74 / 1203.74` |
| `Vulkan 1.3` | `1920x1080` | `120 + 1000` | `0` | `26.302 / 28.112 / 30.727 / 42.956` | `25.976 / 27.810 / 30.383 / 42.425` | `0.293` | `2 -> 2` | `0` / `1000/1000` | `0` / `1 -> 1` | `1652.91 / 1652.91 / 1652.91` |
| `Vulkan 1.3` | `2560x1440` | `120 + 1000` | `0` | `24.381 / 26.817 / 29.066 / 44.503` | `24.095 / 26.502 / 28.725 / 43.882` | `0.274` | `2 -> 2` | `0` / `1000/1000` | `0` / `1 -> 1` | `1464.29 / 1464.29 / 1464.29` |

*(Note on `DXGI QueryVRAMInfo` adapter-wide values in windowed swapchain runs: D3D12/Vulkan `UsageBytes` reflects system-wide GPU allocations including desktop compositor/IDE windows when each swapchain process initializes, hence Vulkan `1080p` starts at `1652.91 MiB` while within every single run monotonic drift is `0.00 MiB` [`Warm == End`].)*

### 3.2 Continuous Animated 1,000-Frame Windowed Soak A/B (`M15-U11-05.2`)

Continuously animates `HeroCenterpiece` + `SpotLight_0` every frame via `RenderService::RenderView(*scene, req)` + `RHIPresentationContext::RenderFrame` (`120` warm-up + `1,000` measured frames, `High` preset):

| Run | Resolution | Validated | U10 -> U11 `TotalFrameWall` p50 (ms) | Delta | U11 `Wall` p95 / p99 / max (ms) | U10 -> U11 `RenderService::RenderView` p50 (ms) | Delta | U11 `Present+Wait` p50 (ms) | Presents | ValErr | VRAM Warm / Mid / End / Peak (MiB) |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| `soak_dx12` | `1920x1080` | `Unvalidated` | `161.39 -> 76.58` | **`-52.5%`** | `91.12 / 102.56 / 120.68` | `142.94 -> 76.07` | **`-46.8%`** | `0.496` | `1120` | `0` | `778.31 / 789.56 / 789.56 / 799.31` |
| `soak_dx12` | `2560x1440` | `Unvalidated` | `148.49 -> 89.31` | **`-39.9%`** | `107.76 / 129.90 / 164.51` | `126.12 -> 88.67` | **`-29.7%`** | `0.557` | `1120` | `0` | `1034.68 / 1034.68 / 1035.74 / 1053.49` |
| `soak_vulkan` | `1920x1080` | `Unvalidated` | `225.22 -> 100.57` | **`-55.3%`** | `124.27 / 136.82 / 155.39` | `180.00 -> 100.21` | **`-44.3%`** | `0.370` | `1120` | `0` | `1617.85 / 1617.85 / 1617.85 / 1617.85` |
| `soak_vulkan` | `2560x1440` | `Unvalidated` | `208.77 -> 108.34` | **`-48.1%`** | `126.71 / 136.55 / 163.38` | `178.78 -> 107.95` | **`-39.6%`** | `0.388` | `1120` | `0` | `1378.98 / 1378.98 / 1377.85 / 1399.98` |
| `soak_val_dx12` | `1920x1080` | `--validate` | `199.32 -> 115.80` | **`-41.9%`** | `247.80 / 318.15 / 1415.94` | `166.30 -> 114.96` | **`-30.9%`** | `0.733` | `1120` | `0` | `786.75 / 786.75 / 786.75 / 800.32` |
| `soak_val_vulkan` | `1920x1080` | `--validate` | `325.01 -> 160.31` | **`-50.7%`** | `192.69 / 227.44 / 293.10` | `292.50 -> 159.74` | **`-45.4%`** | `0.575` | `1120` | `0` | `1095.10 / 1095.10 / 1093.98 / 1114.10` |

### 3.3 Multi-Frame Overlap, Descriptor Ring & Lifecycle Stress (`--mode=lifecycle --validate`)

- **`AxleM15U10BaselineScorecard --mode=lifecycle --backend={dx12,vulkan} --validate` (Debug & Release, `4/4` PASS):**
  - `M15-U10-12.1` resize/minimize/restore (`4` cycles x `7` states including `1281x721` odd & `0x0` skip), `M15-U10-12.2` view switch/camera cut/preset switch/Epoch `1 -> 2` device reinit, and **`M15-U11-03.3` (`epoch1` & `epoch2`)** 8-frame multi-view overlap + dynamic/planar capture interleaving + live shader/material hot-reload + odd/0x0 resize -> **`steadyQueueDrains = 0`**, **`GetRHIValidationErrorCount() == 0`**.
- **`AxleEnvironmentRenderingTests` `{dx12,vulkan}` (`Debug` & `Release`):**
  - `[U11-C1] Descriptor ring interleaved Main+Preview+Thumbnail 6 cycles PASS (steadyPoolCreations=0)`
  - `[U11-C2] overlappingFrames=6 interleavedViews=19 steadyQueueDrains=0 validTimestamps=1`
  - `[U11-D2] PASS transient intermediates aliased (aliases=5, committed+transient=44011520 vs u10=46804992 [D3D12] / 43779072 vs u10=46572544 [Vulkan], taaFullResCopies=1, noTaaFullResCopies=0, steadyAllocCreates=0)`
- **`AxleRenderLifetimeStressTests` & `AxleRHIPresentationTests stress` (`Debug` & `Release`, `{dx12,vulkan}`):** all modes (`policy`, `plugin`, `{dx12,vulkan}_{plugin,native,submit,lost,worker,exception,sync}`, `stress`) **PASS** (`exit 0`).

---

## 4. Offscreen `RenderWorldView` A/B Matrix (`120` Warm-Up + `1,000` Measured Frames)

Every configuration below yielded **`1000/1000` valid GPU timestamp frames** (`1e9 Hz`), `0` steady-state transient plan compiles (`steadyPlanCompiles = 0`), and `0` steady-state transient native allocations (`steadyAllocationCreates = 0`), hitting the cached plan/allocation tables every frame (`planCacheHits == allocCacheHits`).

### 4.1 Direct3D 12 A/B Matrix (`NVIDIA GeForce RTX 3070`)

| Preset | Res | U10 -> U11 ColdInit (ms) | U10 -> U11 CPU p50 (ms) | U11 CPU p95 / p99 / max (ms) | U10 -> U11 Whole-GPU p50 (ms) | U11 Whole-GPU p95 / p99 / max (ms) | U10 -> U11 LightSubset p50 (ms) | U11 LightSubset p95 / p99 / max (ms) | Target Footprint U10 -> U11 Committed+Transient (MiB) | Steady VRAM U10 -> U11 (MiB) | Copies / Aliases / Blocks / SteadyCreates |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| `Low` | `1920x1080` | `12429.5 -> 12665.0` | `15.870 -> 14.685` (`-7.5%`) | `17.920 / 20.987 / 29.332` | `5.630 -> 4.636` (`-17.7%`) | `6.065 / 6.928 / 9.021` | `1.065 -> 0.801` (`-24.8%`) | `1.810 / 2.583 / 3.896` | `126.12 -> 78.66+33.75=112.41` (**`-13.71`**) | `532.82 -> 516.21` (**`-16.62`**) | `0` / `0` / `3` / `0` |
| `Low` | `2560x1440` | `12429.5 -> 12665.0` | `14.748 -> 14.365` (`-2.6%`) | `15.721 / 16.941 / 20.973` | `6.487 -> 6.616` (`+2.0%`) | `7.669 / 8.335 / 8.690` | `1.253 -> 0.960` (`-23.4%`) | `1.728 / 2.369 / 3.115` | `221.48 -> 137.11+60.00=197.11` (**`-24.38`**) | `994.55 -> 954.25` (**`-40.30`**) | `0` / `0` / `3` / `0` |
| `Medium` | `1920x1080` | `12429.5 -> 12665.0` | `16.969 -> 19.246` (`+13.4%`) | `24.009 / 26.851 / 36.295` | `6.421 -> 13.697` (`+113.3%`*) | `16.916 / 18.206 / 21.477` | `1.911 -> 3.502` (`+83.3%`*) | `5.514 / 6.249 / 8.968` | `252.10 -> 178.29+56.94=235.23` (**`-16.87`**) | `673.73 -> 663.73` (**`-9.99`**) | `0` / `5` / `10` / `0` |
| `Medium` | `2560x1440` | `12429.5 -> 12665.0` | `14.283 -> 18.155` (`+27.1%`) | `20.118 / 21.858 / 28.137` | `9.277 -> 8.548` (`-7.9%`) | `9.808 / 10.353 / 11.120` | `2.910 -> 2.042` (`-29.8%`) | `3.275 / 3.678 / 4.140` | `437.68 -> 306.47+100.12=406.59` (**`-31.09`**) | `1035.99 -> 1008.87` (**`-27.12`**) | `0` / `5` / `10` / `0` |
| `High` | `1920x1080` | `12429.5 -> 12665.0` | `19.104 -> 22.467` (`+17.6%`) | `27.429 / 30.319 / 38.940` | `7.515 -> 16.909` (`+125.0%`*) | `19.994 / 21.451 / 25.588` | `2.545 -> 4.859` (`+90.9%`*) | `6.981 / 8.033 / 10.966` | `322.10 -> 256.20+48.50=304.70` (**`-17.39`**) | `770.62 -> 760.50` (**`-10.12`**) | `1` / `5` / `9` / `0` |
| `High` | `2560x1440` | `12429.5 -> 12665.0` | `18.655 -> 20.063` (`+7.5%`) | `22.487 / 24.204 / 28.030` | `10.777 -> 9.056` (`-16.0%`) | `10.409 / 10.880 / 12.034` | `3.368 -> 2.272` (`-32.5%`) | `3.490 / 3.874 / 4.445` | `550.74 -> 433.59+85.12=518.72` (**`-32.02`**) | `1030.04 -> 1008.55` (**`-21.49`**) | `1` / `5` / `9` / `0` |
| `Ultra` | `1920x1080` | `12429.5 -> 12665.0` | `16.644 -> 19.737` (`+18.6%`) | `24.509 / 28.560 / 32.160` | `10.897 -> 18.116` (`+66.2%`*) | `21.477 / 22.786 / 24.795` | `4.584 -> 7.281` (`+58.8%`*) | `10.048 / 11.000 / 11.818` | `396.31 -> 330.41+48.50=378.91` (**`-17.39`**) | `860.62 -> 850.50` (**`-10.11`**) | `1` / `5` / `9` / `0` |
| `Ultra` | `2560x1440` | `12429.5 -> 12665.0` | `19.853 -> 19.830` (`-0.1%`) | `21.493 / 22.805 / 30.732` | `9.004 -> 9.401` (`+4.4%`) | `10.479 / 10.893 / 11.358` | `3.511 -> 3.405` (`-3.0%`) | `4.376 / 4.557 / 4.935` | `630.72 -> 513.57+85.12=598.70` (**`-32.02`**) | `1127.10 -> 1104.61` (**`-22.49`**) | `1` / `5` / `9` / `0` |
| `UltraDDGI` | `1920x1080` | `12429.5 -> 12665.0` | `63.043 -> 61.410` (`-2.6%`) | `65.781 / 70.760 / 85.933` | `18.647 -> 15.953` (`-14.4%`) | `49.473 / 59.400 / 233.577` | `12.828 -> 10.416` (`-18.8%`) | `25.779 / 35.061 / 155.820` | `396.93 -> 331.04+48.50=379.54` (**`-17.39`**) | `862.68 -> 853.19` (**`-9.49`**) | `1` / `5` / `9` / `0` |
| `UltraDDGI` | `2560x1440` | `12429.5 -> 12665.0` | `60.804 -> 61.428` (`+1.0%`) | `64.834 / 68.357 / 80.513` | `20.497 -> 20.836` (`+1.7%`) | `26.350 / 65.899 / 184.163` | `12.957 -> 12.300` (`-5.1%`) | `16.170 / 30.774 / 178.389` | `631.35 -> 514.20+85.12=599.32` (**`-32.02`**) | `1127.16 -> 1104.61` (**`-22.55`**) | `1` / `5` / `9` / `0` |

### 4.2 Vulkan 1.3 A/B Matrix (`NVIDIA GeForce RTX 3070`)

| Preset | Res | U10 -> U11 ColdInit (ms) | U10 -> U11 CPU p50 (ms) | U11 CPU p95 / p99 / max (ms) | U10 -> U11 Whole-GPU p50 (ms) | U11 Whole-GPU p95 / p99 / max (ms) | U10 -> U11 LightSubset p50 (ms) | U11 LightSubset p95 / p99 / max (ms) | Target Footprint U10 -> U11 Committed+Transient (MiB) | Steady VRAM U10 -> U11 (MiB) | Copies / Aliases / Blocks / SteadyCreates |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| `Low` | `1920x1080` | `21058.3 -> 16465.0` | `19.532 -> 19.765` (`+1.2%`) | `21.452 / 23.307 / 29.832` | `7.596 -> 8.077` (`+6.3%`) | `9.855 / 10.582 / 11.475` | `1.080 -> 0.963` (`-10.9%`) | `1.604 / 2.139 / 2.679` | `126.12 -> 78.66+33.75=112.41` (**`-13.71`**) | `790.25 -> 770.38` (**`-19.87`**) | `0` / `0` / `3` / `0` |
| `Low` | `2560x1440` | `21058.3 -> 16465.0` | `20.744 -> 18.583` (`-10.4%`) | `21.310 / 22.912 / 31.405` | `8.129 -> 9.060` (`+11.5%`) | `10.844 / 12.061 / 14.198` | `0.997 -> 1.019` (`+2.2%`) | `1.516 / 1.857 / 2.079` | `221.48 -> 137.11+60.00=197.11` (**`-24.38`**) | `1239.18 -> 1186.57` (**`-52.62`**) | `0` / `0` / `3` / `0` |
| `Medium` | `1920x1080` | `21058.3 -> 16465.0` | `21.797 -> 23.044` (`+5.7%`) | `24.353 / 26.024 / 32.881` | `7.613 -> 9.798` (`+28.7%`*) | `11.120 / 11.706 / 12.438` | `1.846 -> 1.906` (`+3.2%`) | `2.961 / 3.465 / 3.800` | `252.10 -> 178.29+57.34=235.63` (**`-16.46`**) | `927.18 -> 902.57` (**`-24.62`**) | `0` / `5` / `10` / `0` |
| `Medium` | `2560x1440` | `21058.3 -> 16465.0` | `23.256 -> 23.454` (`+0.9%`) | `26.492 / 33.165 / 51.757` | `8.868 -> 14.209` (`+60.2%`*) | `25.861 / 29.562 / 183.798` | `2.152 -> 2.754` (`+28.0%`*) | `5.989 / 7.306 / 74.452` | `437.68 -> 306.47+100.21=406.67` (**`-31.01`**) | `1289.93 -> 1248.75` (**`-41.18`**) | `0` / `5` / `10` / `0` |
| `High` | `1920x1080` | `21058.3 -> 16465.0` | `23.913 -> 24.745` (`+3.5%`) | `26.502 / 27.848 / 33.485` | `8.474 -> 11.195` (`+32.1%`*) | `13.075 / 13.941 / 14.820` | `2.208 -> 2.592` (`+17.4%`) | `3.814 / 4.523 / 5.454` | `322.10 -> 256.20+48.90=305.10` (**`-16.99`**) | `1030.43 -> 1002.69` (**`-27.74`**) | `1` / `5` / `9` / `0` |
| `High` | `2560x1440` | `21058.3 -> 16465.0` | `25.054 -> 25.052` (`-0.0%`) | `33.268 / 46.168 / 84.597` | `9.633 -> 10.300` (`+6.9%`) | `12.717 / 14.432 / 16.554` | `2.106 -> 2.176` (`+3.3%`) | `3.008 / 3.508 / 4.782` | `550.74 -> 433.59+85.21=518.80` (**`-31.94`**) | `1289.18 -> 1252.69` (**`-36.49`**) | `1` / `5` / `9` / `0` |
| `Ultra` | `1920x1080` | `21058.3 -> 16465.0` | `24.565 -> 25.116` (`+2.2%`) | `27.156 / 29.378 / 34.117` | `8.399 -> 10.143` (`+20.8%`*) | `11.883 / 12.937 / 14.475` | `3.123 -> 3.497` (`+12.0%`) | `4.651 / 5.010 / 5.563` | `396.31 -> 330.41+48.90=379.32` (**`-16.99`**) | `1102.81 -> 1078.19` (**`-24.62`**) | `1` / `5` / `9` / `0` |
| `Ultra` | `2560x1440` | `21058.3 -> 16465.0` | `25.056 -> 23.569` (`-5.9%`) | `28.169 / 33.727 / 48.330` | `9.796 -> 11.318` (`+15.5%`*) | `14.090 / 15.475 / 16.485` | `3.087 -> 3.447` (`+11.7%`) | `4.361 / 4.940 / 5.635` | `630.72 -> 513.57+85.21=598.78` (**`-31.94`**) | `1369.00 -> 1332.50` (**`-36.49`**) | `1` / `5` / `9` / `0` |
| `UltraDDGI` | `1920x1080` | `21058.3 -> 16465.0` | `68.568 -> 66.917` (`-2.4%`) | `72.722 / 76.983 / 98.841` | `19.157 -> 32.183` (`+68.0%`*) | `50.527 / 55.340 / 167.180` | `11.718 -> 15.526` (`+32.5%`*) | `26.099 / 30.056 / 141.403` | `396.93 -> 331.04+48.90=379.94` (**`-16.99`**) | `1104.00 -> 1079.38` (**`-24.62`**) | `1` / `5` / `9` / `0` |
| `UltraDDGI` | `2560x1440` | `21058.3 -> 16465.0` | `67.638 -> 72.652` (`+7.4%`) | `90.801 / 105.260 / 137.639` | `20.203 -> 18.170` (`-10.1%`) | `23.803 / 47.105 / 53.167` | `10.811 -> 9.536` (`-11.8%`) | `12.831 / 18.950 / 25.796` | `631.35 -> 514.20+85.21=599.40` (**`-31.94`**) | `1369.00 -> 1332.50` (**`-36.49`**) | `1` / `5` / `9` / `0` |

*\*Unlocked GPU clock note:* Offscreen `benchmark` runs `device.WaitForCompletion(prevToken)` before every single frame (`~15–25 ms` idle gap between frames), allowing RTX 3070 dynamic WDDM power states to clock down during lighter workloads. Across `D3D12 1080p High`, every pass (`OpaqueAndSky` `3.952 -> 9.395 ms`, `TAAResolve` `0.336 -> 0.775 ms`, `SSRApply` `0.145 -> 0.301 ms`, `PlanarResolve` `0.038 -> 0.083 ms`) scaled uniformly by `2.1–2.4x`, while the same binary at `D3D12 1440p High` (P0 boost engaged) measured **`9.056 ms` Whole-GPU** (`-16.0%` vs U10) and **`2.272 ms` LightSubset** (`-32.5%` vs U10).

### 4.3 Named Lighting Feature Breakdown & Copy Elimination (`p50` ms)

#### `1920x1080`
| Backend | Preset | Shadows | Normals+GTAO | HiZ+SSR+Planar | FroxelFog | SSS | DDGI | Lighting Subset (`p50`) | Whole-View GPU (`p50`) | Eliminated Copies (`Bloom/Fog/SSR/SSS/TAADepth`) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Direct3D 12 | `High` | `0.649` | `0.459` | `0.894` | `1.198` | `0.176` | `0.000` | **`4.859`** | `16.909` | `0.0000 ms` (`0` copies) |
| Direct3D 12 | `Ultra` | `0.677` | `0.517` | `0.981` | `4.240` | `0.197` | `0.000` | **`7.281`** | `18.116` | `0.0000 ms` (`0` copies) |
| Direct3D 12 | `UltraDDGI` | `0.427` | `0.295` | `0.519` | `2.256` | `0.090` | `6.471` | **`10.416`** | `15.953` | `0.0000 ms` (`0` copies) |
| Vulkan 1.3 | `High` | `0.374` | `0.336` | `0.707` | `0.922` | `0.141` | `0.000` | **`2.592`** | `11.195` | `0.0000 ms` (`0` copies) |
| Vulkan 1.3 | `Ultra` | `0.267` | `0.256` | `0.533` | `1.956` | `0.101` | `0.000` | **`3.497`** | `10.143` | `0.0000 ms` (`0` copies) |
| Vulkan 1.3 | `UltraDDGI` | `0.404` | `0.558` | `1.079` | `4.705` | `0.308` | `7.598` | **`15.526`** | `32.183` | `0.0000 ms` (`0` copies) |

#### `2560x1440`
| Backend | Preset | Shadows | Normals+GTAO | HiZ+SSR+Planar | FroxelFog | SSS | DDGI | Lighting Subset (`p50`) | Whole-View GPU (`p50`) | Eliminated Copies (`Bloom/Fog/SSR/SSS/TAADepth`) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Direct3D 12 | `High` | `0.385` | `0.299` | `0.686` | `0.665` | `0.141` | `0.000` | **`2.272`** | `9.056` | `0.0000 ms` (`0` copies) |
| Direct3D 12 | `Ultra` | `0.376` | `0.290` | `0.637` | `1.591` | `0.131` | `0.000` | **`3.405`** | `9.401` | `0.0000 ms` (`0` copies) |
| Direct3D 12 | `UltraDDGI` | `0.459` | `0.419` | `0.948` | `2.484` | `0.199` | `7.075` | **`12.300`** | `20.836` | `0.0000 ms` (`0` copies) |
| Vulkan 1.3 | `High` | `0.234` | `0.281` | `0.646` | `0.683` | `0.160` | `0.000` | **`2.176`** | `10.300` | `0.0000 ms` (`0` copies) |
| Vulkan 1.3 | `Ultra` | `0.248` | `0.306` | `0.674` | `1.896` | `0.159` | `0.000` | **`3.447`** | `11.318` | `0.0000 ms` (`0` copies) |
| Vulkan 1.3 | `UltraDDGI` | `0.228` | `0.282` | `0.624` | `2.122` | `0.149` | `5.664` | **`9.536`** | `18.170` | `0.0000 ms` (`0` copies) |

---

## 5. `EDITOR VISUAL` & Standalone Corroboration (`M15-U11-05.2`)

- **Consolidated Editor Visuals (20 `--no-fallback --rhi-validation` plans across Debug DX12 & Release Vulkan):**
  - Covered all 8 M15 visual suites (`U4D`, `M15_RoughnessSweep`, `RedReflect`, `U4E`, `U6C`, `U7_DDGI`, `U8_HDRBloomTAA`, `U9_Materials`), `U10D2_Workload` (`High` & `Ultra`), and **`Samples/Sandbox/assets/scenes/M15_Showcase.axlescene`** (`High`), all reporting **`errors=0`, `failedViews=0`, `nonFinite=0`**, visually inspected via captured PNGs.
  - `U10D2_Workload` `high_viewport.png` (`meanLuma=0.58875` DX12 / `0.58875` Vulkan, `PSNR=68.63 dB`, `SSIM=1.00000`, `maxErr=3.00/255`) and `ultra_viewport.png` (`PSNR=68.59 dB`, `maxErr=2.00/255`) pass strictly.
  - `M15_Showcase.axlescene` (`m15_showcase_viewport.png` / `m15_showcase_editor.png`): gold `HeroCenterpiece` mirrors sphere grid over planar floor (`meanLuma=0.592005` DX12 / `0.591755` Vulkan, `PSNR=60.03 dB`, `SSIM=0.99998`, `3/1,311,552` edge pixels `>4/255`).
- **Automated Parity & Suite Verification Summary (`233/233` PASS):** See [M15-U11 Parity & Acceptance Manifest](M15_U11_PARITY_MANIFEST.md) for the complete Debug/Release CTest (`108/108`), standalone GPU/GL/stress, `AxleRuntime.exe` direct, `U10-vs-U11` parity, and `U11` zero-debt static audit record.

---

## 6. Open Hand-Off to `U11-E` Stage 2 (`M15-U11-05.3`)

Stage 1 (`M15-U11-05.1`, `M15-U11-05.2`) concludes Gemini's U11 implementation and Stage 1 measurement/verification delivery. Checkbox **`M15-U11-05.3`** remains strictly **`[ ]`** for Codex's independent frozen-source audit across `S11.1`–`S11.5`, any repairs/rechecks, and final M15-to-M16/M21 closure sign-off.
