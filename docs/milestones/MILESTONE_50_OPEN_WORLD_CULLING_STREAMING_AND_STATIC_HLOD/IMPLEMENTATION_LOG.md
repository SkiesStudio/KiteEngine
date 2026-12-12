# M50 implementation log

## 2026-12-12 · Debug CPU · A0.1

The isolated `codex/m50-open-world` worktree starts at `58f99013`, including M51 through F0. The plan is `af957f1a`. The local build uses Windows x64, MSVC 19.44.35228.0, CMake 3.31.5, Ninja Multi-Config, `KITE_BUILD_SHARED_ENGINE=ON`, the Debug configuration and eight build jobs. Hardware includes an i5-13400, 16 GiB RAM and RTX 3070 with Windows driver 32.0.16.1088. These tests exercise CPU paths without a GPU backend. No image comparison, Release performance, device validation or live Editor walkthrough was performed.

### Baseline and corrective change

Follow [Existing baseline commands](PLAN.md#existing-baseline-commands). Raw logs below are relative to the worktree’s ignored `build/` directory. Git blob IDs identify the exact fixture sources.

| Revision | Command or fixture | Observation | Local artifacts |
|---|---|---|---|
| `af957f1a` on `58f99013` | Baseline configure, build and five CPU checks | Clean build passed. Architecture, M43 grid, Cooker lint, M44 and M49 passed. | `m50_baseline_build.log`, `m50_baseline_tests.log` |
| `af957f1a` | `M43InfiniteOpenWorldCPUTests`, fixture `038be72984ada885b455f5bb127ca7ea02243b0d` | Timed out at 120.06 s after M43-D1.3 loaded the lint project. D1.4 did not run. | `m50_baseline_open.log` |
| `855c3178` on `af957f1a` | Same M43 test, timed fixture `ca45fc58391c2855ffc87f534f94e94f1b638cef`, plus Cooker lint and M49 | D1.3 took 342 ms. D1.4 executed the ±50 km integration case. M43 passed in 1.41 s under the original timeout. Both companion tests passed. | `m50_lint_0.log`, `m50_lint_1.log`, `m50_lint_2.log` |

Six Cooker checks used a scene reader that could instantiate runtime extensions while inspecting passive plugin payloads. They now call `SetPassiveOnlyDocument(true)` before deserializing. This keeps the 2049 × 2049 terrain fixture passive and leaves all original assertions enabled. The fix is a prerequisite outside the 32 planned commits. During integration preserve the passive read in `AssetLinter_M51.cpp` alongside subsequent M51 changes.

### Suite A

Use the [per-commit commands](PLAN.md#per-commit-verification) with [the test generator](../../../Tests/src/Test_M50CullingContractsAndBroadphase.cpp). The suite exercises the same `Scene::Copy` entry point as [Editor Play](../../../Editor/src/Services/PlayModeController.cpp). For tracked CRLF files, run Git whitespace checks with `core.whitespace=cr-at-eol` scoped to the command session.

| Change | Dependency | Fixture blob | Command | Result and local artifacts |
|---|---|---|---|---|
| M50-COMMIT-01 · `a9d3ff91` | `855c3178` | `bf049392b059d3b20ed65d8311f2f8e71c2ce84e` | `Invoke-KiteM50Step 1` | Architecture and build passed. CPU test passed in 0.16 s. See `m50_step1.log` and `m50_step1_test.log`. |
| M50-COMMIT-02 · `e3cdfc19` | `a9d3ff91` | `847704ce7a6a5139459bdcb3ff46d040e2043416` | `Invoke-KiteM50Step 2` | Architecture and build passed. Cumulative CPU test passed in 0.33 s. See `m50_step2.log` and `m50_step2_test.log`. |

- **01** exercised the optional world header, a 64-bit UUID, full precision distances, reserved and project layers, disabled defaults, two cells and a parent spanning the boundary. Unknown component data survived the passive round trip. Duplicate or out-of-range layer IDs, invalid radii, malformed fields and unsafe paths failed before the existing destination was cleared.
- **02** exercised the legacy mesh alias, group policy, source settings, negative screen override, generated proxy key and bounds, passive and runtime serialization, Play copy and extraction into `RenderWorld`. Invalid values failed on read or save. Project switches survived save, reload and preset changes. Repeated streamer lifetimes exposed one logical cell gauge and one static proxy cache domain.

### Regression run on e3cdfc19

The following commands use the [baseline helper](PLAN.md#existing-baseline-commands). The test process used a worktree-local temporary directory. All eight CPU cases passed in 45.88 s. M43-D1.3 took 1,103 ms under parallel load, and D1.4 ran again. The build and test logs are `m50_reg_0.log` and `m50_reg_1.log`.

```powershell
Invoke-KiteM50Checked cmake --build build --config Debug -j 8 --target KiteEngine KiteReflectionAndSerializationTests KiteM30QualityPresetTests KiteM51MaterialContractsAndImporterTests KiteM43WorldPartitionAndGridTests KiteM43InfiniteOpenWorldCPUTests KiteCookerLintTests KiteM44LiveVPAGAndLWCTests KiteM49TerrainContractsAndStagingTests
Invoke-KiteM50Checked ctest --test-dir build -C Debug -L cpu -j 8 --no-tests=error --output-on-failure -V -R '^(M43WorldPartitionAndGridTests|M43InfiniteOpenWorldCPUTests|KiteCookerLintTests|KiteM44LiveVPAGAndLWCTests|KiteM49TerrainContractsAndStagingTests|ReflectionAndSerializationTests|KiteM30QualityPresetTests|KiteM51MaterialContractsAndImporterTests)$'
```

**Decision.** Accept A0.1. C50-01 still requires A1.2. The next change is M50-COMMIT-03 for multi-view candidate queries and full-scan fallback. Neither the release gates nor integration with M51 revisions after `58f99013` have been evaluated.
