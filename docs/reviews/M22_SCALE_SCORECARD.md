# Milestone 22 — Dense-Scene Scale Scorecard, Determinism Matrix & M23/M26 Handoff

- **Source Fixture & Harness:** [Test_M22ScaleScorecard.cpp](../../Tests/src/Test_M22ScaleScorecard.cpp) (`KiteM22ScaleScorecardTests` / CTest `M22ScaleScorecardTests`)
- **Hardware & Runtime Configuration:** `13th Gen Intel(R) Core(TM) i5-13400`, Windows, `JobSystem` `WorkerThreads = 4` (`3` dedicated workers + scheduler thread, `HWThreads = 16`), Jolt Physics v5.2.0 (`Concurrency = 4`)
- **Deterministic Run Parameters:** `Seed = 0x4d32325343414c45`, `FixedDt = 1/60s` (`0.0166667s`)
- **Default `SimulationScaleSettings`:**
  - Distance Thresholds: `Full < 20.0 m`, `Near < 100.0 m`, `Far < 250.0 m`, `Dormant >= 250.0 m`
  - Hysteresis & Residence: `EnterHysteresis = 2.0 m`, `ExitHysteresis = 3.0 m`, `MinimumResidenceTicks = 3`
  - Tier Staggered Intervals: `NearIntervalTicks = 2`, `FarIntervalTicks = 30`
- **Verification Status:** Executed in both **Release** and **Debug** on `main` (`M22-E1.1`), printing `M22 SCALE SCORECARD: ALL GATES PASS` (`FallbackAuditScans == 0` across every run).

---

## 1. 4-Scenario Dense-Scene Benchmark Scorecard

All tick timings are reported in microseconds (`µs`) across the post-warmup measured window; `ctrl`, `phys`, `sync`, and `anim` are per-tick phase averages (`SimulationPhase`), `ext` is `ExtractRenderWorld` latency (`µs`, 1 snapshot at end of Scenario A, mean over 6 snapshots every 10 ticks in Scenario B). In Scenario A (`FullRate` and `M22`), every 4th actor has a 24-bone `AnimatorComponent` + `SkeletalMeshComponent` and every 4th actor has a dynamic `RigidBody3D` (`kNearActive = 32`: 16 `Full`, 16 `Near`, remainder far/dormant beyond `420 m`).

### 1.1 Release Results (`Tests/Release/KiteM22ScaleScorecardTests.exe`, `elapsed = 1.84s`)

| Scenario | Mode | `N` | Tick `p50 / p95 / p99` (`µs`) | Phases (`ctrl / phys / sync / anim / ext`, `µs`) | `due` Dispatches | `pose` Eval (`skip`) | `physSync` (`sleep`) | `cand` / `hist` / `audit` | `StateHash` / `DispatchHash` |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | :---: | :--- |
| `ScenarioA_Sparse` | `FullRate` | `500` | `239.10 / 367.40 / 396.30` | `66.92 / 24.81 / 27.95 / 155.76 / 1375.70` | `20,000` | `5,000 (0)` | `2,125 (125)` | `33 / 0 / 0` | `0xf6f0b933fef29f7` / `0x5306a83d50f876c5` |
| `ScenarioA_Sparse` | `M22` | `500` | `46.40 / 153.20 / 183.50` | `17.23 / 22.10 / 3.98 / 23.14 / 950.30` | `960` | `240 (4,760)` | `136 (8)` | `33 / 0 / 0` | `0xf6f0b933fef29f7` / `0x660bb0cf2b8f3a75` |
| `ScenarioA_Sparse` | `FullRate` | `5,000` | `3711.50 / 5372.60 / 5437.90` | `1180.19 / 98.00 / 274.78 / 2092.74 / 14429.40` | `200,000` | `50,000 (0)` | `21,250 (1,250)` | `33 / 0 / 0` | `0x14288a0505daca61` / `0x2d086148b7783685` |
| `ScenarioA_Sparse` | `M22` | `5,000` | `75.60 / 144.00 / 145.90` | `22.93 / 19.36 / 3.85 / 45.55 / 9439.40` | `960` | `240 (49,760)` | `136 (8)` | `33 / 0 / 0` | `0x14288a0505daca61` / `0x660bb0cf2b8f3a75` |
| `ScenarioA_Sparse` | `FullRate` | `10,000` | `7658.90 / 9758.30 / 9916.70` | `2812.21 / 181.57 / 559.09 / 4492.43 / 26731.70` | `400,000` | `100,000 (0)` | `42,500 (2,500)` | `33 / 0 / 0` | `0x1c87ec7e4e1ba166` / `0xf51d996e5ffc1145` |
| `ScenarioA_Sparse` | `M22` | `10,000` | `130.30 / 156.40 / 178.00` | `30.30 / 17.58 / 3.71 / 72.89 / 19736.60` | `960` | `240 (99,760)` | `136 (8)` | `33 / 0 / 0` | `0x1c87ec7e4e1ba166` / `0x660bb0cf2b8f3a75` |
| `ScenarioB_MovingSweep` | `FullRate` | `2,000` | `576.90 / 843.40 / 1011.30` | `326.63 / 0.03 / 0.98 / 277.64 / 1912.55` | `60,000` | `12,000 (0)` | `0 (0)` | `600 / 1 / 0` | `0x6a8329f562559ff0` / `0x80b54ed7250520b5` |
| `ScenarioB_MovingSweep` | `M22` | `2,000` | `348.20 / 447.40 / 549.40` | `260.59 / 0.04 / 0.77 / 69.76 / 1106.67` | `15,254` | `1,683 (10,317)` | `0 (0)` | `600 / 1 / 0` | `0x6a8329f562559ff0` / `0xdc4c2ea13b71a5f0` |
| `ScenarioC_AllNear` | `FullRate` | `500` | `151.90 / 215.40 / 235.40` | `86.53 / 0.02 / 0.47 / 76.62 / 0.00` | `10,000` | `2,000 (0)` | `0 (0)` | `501 / 0 / 0` | `0xb809a5a7747100f9` / `0x5b88966719e35281` |
| `ScenarioC_AllNear` | `M22` | `500` | `154.30 / 216.60 / 276.90` | `90.98 / 0.02 / 0.49 / 73.06 / 0.00` | `10,000` | `2,000 (0)` | `0 (0)` | `501 / 0 / 0` | `0xb809a5a7747100f9` / `0x5b88966719e35281` |

- **`ScenarioD_MassWake` (Release, `N = 1,000`, `400` simultaneous wakes in 1 tick):**
  - `dormantBodies = 400`, `woken1Tick = 400`, `failed = 0`, `audit = 0`
  - `steadyDormant = 507.04 µs/tick`, `spikeWakeTick = 1665.30 µs`, `postWakeSteady = 709.88 µs/tick`
- **Key Release Scaling Ratios (`ScenarioA_Sparse`, `N = 10,000`):**
  - Median fixed-tick CPU drops **58.8x** (`7658.90 µs` -> `130.30 µs`); `FixedControls` drops **92.8x** (`2812.21 µs` -> `30.30 µs`); `AnimationVFX` drops **61.6x** (`4492.43 µs` -> `72.89 µs`); `PostStepSync` drops **150.7x** (`559.09 µs` -> `3.71 µs`).
  - Constant-active work counters remain **invariant across 20x total scene growth (`500 -> 10,000`)**: `due = 960`, `pose = 240`, `physSync = 136`, `sleep = 8`, `cand = 33`, `DispatchHash = 0x660bb0cf2b8f3a75`.

### 1.2 Debug Results (`Tests/Debug/KiteM22ScaleScorecardTests.exe`, `elapsed = 59.22s`)

| Scenario | Mode | `N` | Tick `p50 / p95 / p99` (`µs`) | Phases (`ctrl / phys / sync / anim / ext`, `µs`) | `due` Dispatches | `pose` Eval (`skip`) | `physSync` (`sleep`) | `cand` / `hist` / `audit` | `StateHash` / `DispatchHash` |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | :---: | :--- |
| `ScenarioA_Sparse` | `FullRate` | `500` | `12470.00 / 18885.30 / 21719.00` | `5110.00 / 267.87 / 2302.79 / 7082.85 / 39768.10` | `20,000` | `5,000 (0)` | `2,125 (125)` | `33 / 0 / 0` | `0xf6f0b933fef29f7` / `0x5306a83d50f876c5` |
| `ScenarioA_Sparse` | `M22` | `500` | `2289.30 / 2784.00 / 2921.00` | `880.16 / 85.83 / 177.82 / 1163.95 / 23767.30` | `960` | `240 (4,760)` | `136 (8)` | `33 / 0 / 0` | `0xf6f0b933fef29f7` / `0x660bb0cf2b8f3a75` |
| `ScenarioA_Sparse` | `FullRate` | `5,000` | `120569.50 / 176506.80 / 177140.80` | `48374.95 / 1844.54 / 22155.07 / 69452.28 / 387094.20` | `200,000` | `50,000 (0)` | `21,250 (1,250)` | `33 / 0 / 0` | `0x14288a0505daca61` / `0x2d086148b7783685` |
| `ScenarioA_Sparse` | `M22` | `5,000` | `10893.00 / 11804.40 / 11928.90` | `2764.10 / 112.31 / 205.87 / 7884.53 / 239665.60` | `960` | `240 (49,760)` | `136 (8)` | `33 / 0 / 0` | `0x14288a0505daca61` / `0x660bb0cf2b8f3a75` |
| `ScenarioA_Sparse` | `FullRate` | `10,000` | `248969.70 / 350660.20 / 353934.90` | `98858.27 / 3622.68 / 43929.58 / 139992.11 / 802723.80` | `400,000` | `100,000 (0)` | `42,500 (2,500)` | `33 / 0 / 0` | `0x1c87ec7e4e1ba166` / `0xf51d996e5ffc1145` |
| `ScenarioA_Sparse` | `M22` | `10,000` | `20290.20 / 21914.60 / 22019.90` | `4799.39 / 121.22 / 233.68 / 15258.01 / 478314.60` | `960` | `240 (99,760)` | `136 (8)` | `33 / 0 / 0` | `0x1c87ec7e4e1ba166` / `0x660bb0cf2b8f3a75` |
| `ScenarioB_MovingSweep` | `FullRate` | `2,000` | `33207.80 / 36584.50 / 37499.10` | `20832.66 / 0.14 / 33.71 / 11603.42 / 64782.37` | `60,000` | `12,000 (0)` | `0 (0)` | `600 / 1 / 0` | `0x6a8329f562559ff0` / `0x80b54ed7250520b5` |
| `ScenarioB_MovingSweep` | `M22` | `2,000` | `20060.60 / 23433.90 / 23671.70` | `15571.33 / 0.15 / 28.16 / 3665.70 / 36888.97` | `15,254` | `1,683 (10,317)` | `0 (0)` | `600 / 1 / 0` | `0x6a8329f562559ff0` / `0xdc4c2ea13b71a5f0` |
| `ScenarioC_AllNear` | `FullRate` | `500` | `10496.50 / 11844.30 / 12260.60` | `7326.94 / 0.14 / 30.12 / 3156.97 / 0.00` | `10,000` | `2,000 (0)` | `0 (0)` | `501 / 0 / 0` | `0xb809a5a7747100f9` / `0x5b88966719e35281` |
| `ScenarioC_AllNear` | `M22` | `500` | `10503.40 / 11243.20 / 11517.90` | `7301.30 / 0.13 / 22.14 / 3191.19 / 0.00` | `10,000` | `2,000 (0)` | `0 (0)` | `501 / 0 / 0` | `0xb809a5a7747100f9` / `0x5b88966719e35281` |

- **`ScenarioD_MassWake` (Debug, `N = 1,000`, `400` simultaneous wakes in 1 tick):**
  - `dormantBodies = 400`, `woken1Tick = 400`, `failed = 0`, `audit = 0`
  - `steadyDormant = 32088.22 µs/tick`, `spikeWakeTick = 102833.80 µs`, `postWakeSteady = 48650.96 µs/tick`
- **Cross-Configuration Determinism:** Every `StateHash`, `DispatchHash`, `due`, `pose`, `skip`, `physSync`, `cand`, and `hist` value is bit-identical between **Debug** and **Release**.

---

## 2. Determinism, Frame-Grouping & M21 Integration Matrix

Tested across `40` dynamic rigid bodies (`10` Full, `30` Near with staggered queued linear impulses + `4` skinned animators) executing `60` fixed ticks at `1/60s`:

| Run / Grouping Mode | Admitted Ticks | `StateHash` | `DispatchHash` | Result |
| :--- | :---: | :--- | :--- | :---: |
| `1-tick/frame` (`60 × 16.67 ms`) | `60` | `0xfe2bb34897828b7` | `0x10f7cce66757ce07` | **PASS** |
| `1-tick/frame` repeat | `60` | `0xfe2bb34897828b7` | `0x10f7cce66757ce07` | **PASS** |
| `2-tick/frame` (`30 × 33.33 ms`) | `60` | `0xfe2bb34897828b7` | `0x10f7cce66757ce07` | **PASS** |
| `Jittery dt` (`20 × {8.33, 41.67} ms`) | `60` | `0xfe2bb34897828b7` | `0x10f7cce66757ce07` | **PASS** |
| `OnUpdateRuntime` (external physics step) | `60` | `0xc4b918636196c681` | `0x10f7cce66757ce07` | **PASS** |

- **Additional Determinism & Persistence Checks (Release & Debug PASS):**
  - `SimulationClock` overload clamp (`rawDt = 0.5s` with `MaxAccumulator = 0.25s`) admits exact `MaxTicksPerFrame = 8`, commits `LastCommittedTickId = 8`, and increments `OverloadDrops >= 1`.
  - `SetFixedTimestep(1/30s)` increments `DiscontinuityEpoch` by exactly `1` while keeping `LastCommittedTickId == 9` strictly monotonic.
  - `PrefabSerializer::Serialize` / `Deserialize` preserves `SimulationPolicyComponent` fields (`InterestPoint`, `OptIn`, `PinnedFullRate`) across disk round-trip.

---

## 3. Focused CTest Gates (`M22-E1.1`)

- `python scripts/check_architecture.py` -> `KITE_ARCH_CHECK PASS` (`Files scanned: 804; CMake files: 29`).
- **Release (`3.09s`):** `AnimationCoreTests` (`0.09s`), `AnimationUnitTests` (`1.07s`), `SharedRuntimePhasesUnitTests` (`0.14s`), `M22ScaleScorecardTests` (`1.78s`) — **4/4 PASSED**.
- **Debug (`73.33s`):** `AnimationCoreTests` (`0.64s`), `AnimationUnitTests` (`9.86s`), `SharedRuntimePhasesUnitTests` (`2.91s`), `M22ScaleScorecardTests` (`59.91s`) — **4/4 PASSED**.

---

## 4. M23 & M26 Handoff Contract & Reproduction Commands

### 4.1 Ownership Boundaries for Downstream Milestones
- **What M22 Delivers (`Scene` / `SceneData` / `Physics` / `Animation` / `PluginSDK`):**
  - `O(moving + relevant + due)` fixed-tick CPU scaling with `0` steady-state fallback transform audit scans, `O(Delta)` dormancy transitions, `IsBodyAlive` vs `IsBodyInSimulation` Jolt fast-path sync/wake, sparse `SceneTransformHistory`, shared `SceneAnimationSystem::GetOrSamplePresentationPose` URO pose/palette cache, ancestor-closed `BoneLODPlan` with full-palette fallback, and read-only `SDK::SimulationScaleService`.
- **Handoff to M23 (Geometry, Visibility & Clustered Forward+):**
  - M23 begins with `M23-A0 / C23-00` (`Engine/SceneRendering` extraction from `Engine/Scene`); M22 simulation files under `Engine/Scene` and `Engine/SceneData` contain zero `SceneRendering` / GPU-pass includes.
  - Note in `ScenarioA_Sparse` at `N = 10,000`: while fixed-tick simulation dropped `58.8x` to `130.30 µs`, unculled `ExtractRenderWorld` took `19,736.60 µs` because M22 does not perform render-side frustum/HiZ culling (owned by M23). M23 can also activate compact prefix Bone LOD palette truncation (`ActiveBoneCount`) on explicitly remapped skeletal mesh LODs.
- **Handoff to M26 (Performance Rollout & Master Benchmarks):**
  - Reuse `M22ScaleScorecardTests` (`--output-on-failure`) and `KiteM22ScaleScorecardTests.exe` alongside M23–M25 telemetry under watchdog execution.

---

## 5. `M22-E2` Hardening Gates (Heap Allocations, Contact Divergence & Zero-Scan Dormant Scripts)

Executed post-`M22-E2.2` in both **Release** and **Debug** on `main`:

### 5.1 Steady-State Heap Allocation Scaling (`ScenarioA_Sparse` & `ScenarioB_MovingSweep`)

| Config | Scenario (`Mode`, `N`) | Allocs / Tick | Allocated Bytes / Tick | Invariance vs `FullRate` |
| :--- | :--- | ---: | ---: | :--- |
| **Release** | `ScenarioA_Sparse` (`FullRate`, `N=10,000`) | `125.60` | `4,674,225.58 B` (`4.46 MiB`) | Baseline |
| **Release** | `ScenarioA_Sparse` (`M22`, `N=500 / 5,000 / 10,000`) | `89.60 / 89.60 / 89.60` | `14,587.20 B` | Constant `O(1)` (`~320x` fewer bytes at `10k`) |
| **Debug** | `ScenarioA_Sparse` (`FullRate`, `N=10,000`) | `63,410.55` | `6,058,366.58 B` (`5.78 MiB`) | Baseline |
| **Debug** | `ScenarioA_Sparse` (`M22`, `N=500 / 5,000 / 10,000`) | `265.60 / 265.62 / 265.60` | `18,283.20 B` (`500`/`10k`) | Constant `O(1)` (`~331x` fewer bytes at `10k`) |

### 5.2 Contact Parity & Dormant Script Zero-Scan Gates (Release & Debug PASS)

- **`RunContactDivergenceGate()`:**
  - Active pair parity (`FullRate` vs `M22`): **`ActiveDivergence = 0`** across `OnCollisionEnter`, `OnCollisionStay`, and `OnCollisionExit`.
  - Dormant detachment & wake cycle: **`DormantDetachExit = 1`**, **`WakeReEnter = 2`** (synthetic `OnCollisionExit` delivered on active floor upon dynamic box dormancy/detachment, fresh `OnCollisionEnter` upon wake re-attachment).
- **`RunDormantScriptStackZeroScanCheck()` (`500` dormant scripts + `4` near active scripts):**
  - Full `ScriptStackComponent` registry scans across `40` steady-state ticks: **`scans = 0`** (`Release` & `Debug`).
  - `SceneScriptBridge::OnFixedUpdate` steady-state heap allocations: **`bridgeAllocs = 0`** (`40` dispatches, `only 4 active scripts`).
  - Whole-tick `ExecuteFixedTick` allocations: **`14.00/tick (760.00 B)`** in Release, **`24.00/tick (920.00 B)`** in Debug.
- **`M22-E2.2` Targeted CTest Matrix (`10/10` PASS in both configs):**
  - **Release (`3.96s`):** `AnimationUnitTests`, `PrefabUnitTests`, `SceneDataUnitTests`, `SceneCodecUnitTests`, `SharedRuntimePhasesUnitTests`, `SimulationClockUnitTests`, `M22ScaleScorecardTests`, `ScriptLifecycleReviewTests`, `ScriptPersistenceAndReflectionUnitTests`, `CameraDirectorUnitTests` — **`10/10` PASS**.
  - **Debug (`77.76s`):** same `10/10` suites — **`10/10` PASS**.
  - **`KiteSkinnedRenderingTests.exe` (Release):** `dx12` PASS, `vulkan` PASS, `gl` PASS.

### 4.2 Reproduction Commands (Windows PowerShell 5.1)

```powershell
python scripts/check_architecture.py
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

foreach ($cfg in @('Debug', 'Release')) {
    python scripts/run_with_watchdog.py --inactivity-timeout 120 --name "m22-scorecard-build-$cfg" -- cmake --build build --config $cfg --target KiteM22ScaleScorecardTests KiteSharedRuntimePhasesUnitTests KiteAnimationUnitTests KiteAnimationCoreTests
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    python scripts/run_with_watchdog.py --inactivity-timeout 120 --name "m22-scorecard-run-$cfg" -- ".\build\Tests\$cfg\KiteM22ScaleScorecardTests.exe"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    python scripts/run_with_watchdog.py --inactivity-timeout 120 --name "m22-scorecard-ctest-$cfg" -- ctest --test-dir build -C $cfg --output-on-failure -R "^(M22ScaleScorecardTests|SharedRuntimePhasesUnitTests|AnimationUnitTests|AnimationCoreTests)$"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
```
