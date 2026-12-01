# M22-A1.1 fixed-tick CPU baseline

The headless fixture executes the production `Scene::StepSimulation` path at
60 Hz with 512 entities, including 64 dynamic Jolt bodies and 32 native script
slots with full-rate callbacks. It warms up for 16 frames and records 120
frames with one sample per phase per frame. The host used an Intel Core
i5-13400 and two JobSystem threads. The capture ran after the integration
runners exited.

| Phase | Debug p50 / p95 / p99 (µs) | Release p50 / p95 / p99 (µs) |
| --- | ---: | ---: |
| FrameScripts | 319.1 / 429.6 / 583.5 | 2.3 / 3.5 / 4.3 |
| FixedControls | 324.3 / 406.1 / 491.4 | 2.4 / 3.4 / 3.8 |
| Physics | 540.4 / 644.4 / 804.0 | 35.4 / 45.3 / 60.5 |
| PostStepSync | 5745.6 / 6176.1 / 6963.9 | 53.0 / 63.8 / 99.9 |
| AnimationVFX | 6659.8 / 7206.5 / 7483.5 | 56.7 / 73.9 / 140.8 |
| LatePresentation | 10107.9 / 10876.9 / 11472.8 | 85.7 / 108.8 / 132.5 |

Run from the repository root with the MSVC developer environment loaded.

```powershell
foreach ($m22Config in @('Debug', 'Release')) {
    python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config $m22Config --target KiteSharedRuntimePhasesUnitTests
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    python scripts/run_with_watchdog.py --inactivity-timeout 120 -- "build/Tests/$m22Config/KiteSharedRuntimePhasesUnitTests.exe" --m22-baseline
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
```

Local capture logs are `build/m22-a11-Debug-baseline-idle.log` and
`build/m22-a11-Release-baseline-idle.log`. The 11 focused CTest suites and
the full `KiteTests` runner exited zero in both configurations. The focused
gate covered clock admission, Editor Play and Runtime parity, pause and
single-step, restart, external physics, same-tick script context, and stale
root-motion source and animator generation rejection.
