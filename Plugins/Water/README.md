# Kite Physical Water Ecosystem (`Plugins/Water`, `kite.water`)

`Plugins/Water` is a hot-loadable SDK-native environment plugin providing unified LWC ocean clipmaps, closed-basin lakes (with `Plugins/Terrain` basin carving), multi-pontoon rigid-body buoyancy, wake/ripple emission, and hardware-accelerated optical water rendering across Direct3D 12 and Vulkan 1.3.

## Modules & Plugin Manifest

- **Manifest:** [`Water.kiteplugin`](Water.kiteplugin) (`id: kite.water`, `version: 1.0.0`, `category: Environment`, `engineApiVersion: 1`)
- **`WaterRuntime` (`Runtime/`):**
  - Registers 5 SDK components:
    - `kite.water/Ocean` (`NativeOceanWater`) — Infinite LWC concentric clipmap ocean (`ClipmapRingCount`, `ClipmapRadiusMeters`, `ClipmapBaseCellMeters`), Gerstner swell + AsyncCompute cascaded FFT waves, and shared `WaterOpticalSettings`.
    - `kite.water/Lake` (`NativeLakeWater`) — Closed polygon basin (`BoundaryPoints`), mesh triangulation with shoreline slope distance, optional terrain basin carving (`CarveTerrainBasin`, `BasinCarveDepth`, `BasinCarveBlendWidth`), and navigation water tagging (`ExportNavWater`).
    - `kite.water/WaterVolume` (`NativeWaterVolume`) — Local fluid override box (`HalfExtents`, `FlowVelocity`, `FluidDensity`, linear/angular drag, `TurbidityOverride`, `UnderwaterReverbPreset`, `AffectsBuoyancy`, `AffectsCameraUnderwater`).
    - `kite.water/Buoyancy` (`NativeBuoyancyComponent`) — Multi-pontoon Archimedes + drag/keel solver applying `AddForceAtPosition` across `BuoyancyPontoon[]` with optional `TargetWaterEntityUUID` override or automatic spatial lookup (`River > Lake > Ocean`).
    - `kite.water/WakeEmitter` (`NativeWakeEmitterComponent`) — Speed-gated ripple and turbidity stamp emitter (`RadiusMeters`, `ImpulseStrength`, `KelvinWakeFactor`, `TurbidityDeposit`, `MinSpeedMetersPerSec`) coupled into `RenderWorld::WaterWakeStamps` and GPU `512x512` `RG16_FLOAT` shallow-water ping-pong wave propagation.
  - Registers the runtime water spatial provider (`QueryWaterSurfaceD` / `BatchQueryWaterSurfaceD`) with `SDK::WorldQueryService` (`kWorldQueryServiceV4Size`) and publishes `kWaterSurfaceInterfaceV1` on `SDK::PluginBusService` (`River > Lake > Ocean` arbitration).
  - Exports C-ABI entry points (`Runtime/include/KiteWater/WaterEditorCAPI.hpp`) for zero-copy Editor tooling and automated verification tests.
- **`WaterEditor` (`Editor/`):**
  - Registers the **Water** Activity Rail drawer (`EditorPanelServiceId = 12`) with optical presets (`Calm Lake`, `Open Ocean`, `Rapid River`, `Swamp`), custom property inspectors for all 5 components with Undo/Redo transactions, and interactive Lake boundary vertex / Wake brush viewport tools (`EditorViewportToolServiceId = 8`).

## Verification & Quality Gates

- Unit, physics buoyancy, spatial priority, GPU optical/reflection, GPU SWE dynamics/underwater, cooker lint (`W007`–`W010`), and 1,000-frame dual-backend D3D12/Vulkan scorecards live under [`Tests/src/Test_M48*.cpp`](../../Tests/src/Test_M48WaterScorecard.cpp) and [`Tests/src/Test_CookerLint_Water.cpp`](../../Tests/src/Test_CookerLint_Water.cpp).
- Latest milestone metrics and closure traceability are recorded in [`M48_PHYSICAL_WATER_SCORECARD.md`](../../docs/reviews/M48_PHYSICAL_WATER_SCORECARD.md) and [`M48_CLOSURE_REPORT.md`](../../docs/reviews/M48_CLOSURE_REPORT.md).
